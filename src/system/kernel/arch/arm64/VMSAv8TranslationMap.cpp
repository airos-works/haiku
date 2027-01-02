/*
 * Copyright 2022-2026 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#include "VMSAv8TranslationMap.h"

#include "arch_int_arm64.h"

#include <algorithm>
#include <safemode.h>
#include <slab/Slab.h>
#include <util/AutoLock.h>
#include <util/ThreadAutoLock.h>
#include <vm/VMAddressSpace.h>
#include <vm/VMCache.h>
#include <vm/vm_page.h>
#include <vm/vm_priv.h>


//#define DO_TRACE
#ifdef DO_TRACE
#	define TRACE(x...) dprintf(x)
#else
#	define TRACE(x...) ;
#endif


uint32_t VMSAv8TranslationMap::fHwFeature;
uint64_t VMSAv8TranslationMap::fMair;

// Device memory that takes posted writes, see arm64_add_posted_mmio_range().
// Filled during the boot, before anything maps such memory; only read later.
static const int32 kMaxPostedRanges = 8;
static struct {
	phys_addr_t	base;
	phys_addr_t	end;
} sPostedRanges[kMaxPostedRanges];
static int32 sPostedRangeCount = 0;

// ASID Management
// Every CPU has at least 8 bits for them. Most have 16; of these we use as many
// as there may be processes on a well used machine, so that none has to give up
// its ASID, and with it what the TLBs hold of it, for another one.
static constexpr size_t kMinAsids = 256;
static constexpr size_t kMaxAsids = 1024;
static size_t sNumAsids = kMinAsids;
static spinlock sAsidLock = B_SPINLOCK_INITIALIZER;
// ASID zero belongs to the empty TTBR0 table and must never identify a user map.
static uint64 sAsidBitMap[kMaxAsids / 64] = {1};
// A mapping from ASID to translation map.
static VMSAv8TranslationMap* sAsidMapping[kMaxAsids] = {};


static void
free_asid(size_t asid)
{
	if (asid == 0)
		panic("Cannot free the reserved empty-table ASID!");

	for (size_t i = 0; i < B_COUNT_OF(sAsidBitMap); ++i) {
		if (asid < 64) {
			sAsidBitMap[i] &= ~(uint64_t{1} << asid);
			return;
		}
		asid -= 64;
	}

	panic("Could not free ASID!");
}


/*!	Arm SDEN-859338 v16, erratum 2441007. A store on another CPU
	can outlive the DSB completing an invalidation during break-before-make.
	One further broadcast TLBI and DSB covers the entire preceding batch.
	The extra invalidation need not name the original page or ASID.
*/
static inline void
complete_broadcast_tlbi()
{
	arm64_dsb(ish);
	if (gArm64Erratum2441007) {
		asm volatile("tlbi vale1is, xzr" ::: "memory");
		arm64_dsb(ish);
	}
	arm64_isb();
}


static void
flush_tlb_whole_asid(uint64_t asid)
{
	arm64_dsb(ishst);
	asm("tlbi aside1is, %0" ::"r"(asid << 48));
	complete_broadcast_tlbi();
}


static size_t
alloc_first_free_asid(void)
{
	int asid = 0;
	for (size_t i = 0; i < sNumAsids / 64; ++i) {
		int avail = __builtin_ffsll(~sAsidBitMap[i]);
		if (avail != 0) {
			sAsidBitMap[i] |= (uint64_t{1} << (avail-1));
			asid += (avail - 1);
			return asid;
		}
		asid += 64;
	}

	return sNumAsids;
}


/*!	Called when all CPUs have been set up to tell 16 bit ASIDs apart, before
	there is the first user address space.
*/
void
arm64_use_16_bit_asids()
{
	sNumAsids = kMaxAsids;
}


static bool
is_pte_dirty(uint64_t pte)
{
	if ((pte & kAttrSWDIRTY) != 0)
		return true;

	return (pte & kAttrAPReadOnly) == 0;
}


static uint64_t
set_pte_dirty(uint64_t pte)
{
	if ((pte & kAttrSWDBM) != 0)
		return pte & ~kAttrAPReadOnly;

	return pte | kAttrSWDIRTY;
}


static uint64_t
set_pte_clean(uint64_t pte)
{
	pte &= ~kAttrSWDIRTY;
	return pte | kAttrAPReadOnly;
}


static bool
is_pte_accessed(uint64_t pte)
{
	return (pte & kPteValidMask) != 0 && (pte & kAttrAF) != 0;
}


VMSAv8TranslationMap::VMSAv8TranslationMap(
	bool kernel, phys_addr_t pageTable, int pageBits, int vaBits, int minBlockLevel)
	:
	fIsKernel(kernel),
	fPageTable(pageTable),
	fPageBits(pageBits),
	fVaBits(vaBits),
	fMinBlockLevel(minBlockLevel),
	fASID(kernel ? 0 : -1),
	fRefcount(0),
	fLargePageCount(0),
	fPendingInvalidations(fASID)
{
	fSplitReservation.count = 0;
	TRACE("+VMSAv8TranslationMap(%p, %d, 0x%" B_PRIxADDR ", %d, %d, %d)\n", this,
		kernel, pageTable, pageBits, vaBits, minBlockLevel);

	fInitialLevel = CalcStartLevel(fVaBits, fPageBits);
}


VMSAv8TranslationMap::~VMSAv8TranslationMap()
{
	TRACE("-VMSAv8TranslationMap(%p)\n", this);
	TRACE("  fIsKernel: %d, fPageTable: 0x%" B_PRIxADDR ", fASID: %d, fRefcount: %d\n",
		fIsKernel, fPageTable, fASID, fRefcount);

	ASSERT(!fIsKernel);
	ASSERT(fRefcount == 0);

	vm_page_unreserve_pages(&fSplitReservation);

	{
		ThreadCPUPinner pinner(thread_get_current_thread());
		InterruptsSpinLocker locker(sAsidLock);

		if (fASID != -1) {
			sAsidMapping[fASID] = NULL;
			free_asid(fASID);
			fASID = -1;
		}
	}

	// A user map gets its top-level table on the first Map() call, so one
	// destroyed before anything was mapped -- fork_team() failing for lack
	// of memory -- has none, and FreeTable(0) would walk physical page 0.
	if (fPageTable != 0) {
		vm_page_reservation reservation = {};
		FreeTable(fPageTable, 0, fInitialLevel, &reservation);
		vm_page_unreserve_pages(&reservation);
	}
}


// A map's fRefcount while sAsidLock holder takes its ASID away.
static const int32 kAsidStealing = INT32_MIN / 2;


// Switch user map into TTBR0.
// Passing kernel map here configures empty page table.
void
VMSAv8TranslationMap::SwitchUserMap(VMSAv8TranslationMap *from, VMSAv8TranslationMap *to)
{
	if (to->fIsKernel) {
		arch_vm_install_empty_table_ttbr0();
	} else {
		ASSERT(to->fPageTable != 0);
		uint64_t asid = to->AcquireASID();
		uint64_t ttbr = (asid << 48) | to->fPageTable;
		if ((fHwFeature & HW_COMMON_NOT_PRIVATE) != 0)
			ttbr |= 1;
		WRITE_SPECIALREG(TTBR0_EL1, ttbr);
		arm64_isb();
	}

	// Only now can another CPU reuse the ASID of the outgoing table.
	if (!from->fIsKernel)
		atomic_add(&from->fRefcount, -1);
}


int
VMSAv8TranslationMap::AcquireASID()
{
	int32 count = atomic_get(&fRefcount);
	while (count >= 0) {
		int32 previous = atomic_test_and_set(&fRefcount, count + 1, count);
		if (previous == count)
			break;
		count = previous;
	}
	if (count >= 0) {
		int asid = CurrentASID();
		if (asid >= 0)
			return asid;
	}

	InterruptsSpinLocker locker(sAsidLock);
	if (count < 0)
		atomic_add(&fRefcount, 1);

	if (fASID >= 0)
		return fASID;

	size_t asid = alloc_first_free_asid();
	if (asid == sNumAsids) {
		for (asid = 1; asid < sNumAsids; asid++) {
			VMSAv8TranslationMap* victim = sAsidMapping[asid];
			if (atomic_test_and_set(&victim->fRefcount, kAsidStealing, 0) != 0)
				continue;

			atomic_set(&victim->fASID, -1);
			atomic_set(&victim->fRefcount, 0);
			break;
		}
		if (asid == sNumAsids)
			panic("cannot assign ASID");
	}

	// The lock-free path may install the table as soon as it sees this ASID.
	flush_tlb_whole_asid(asid);
	sAsidMapping[asid] = this;
	atomic_set(&fASID, asid);

	// Whoever changes an entry and then finds no ASID does not invalidate
	// anything (see CurrentASID()). So this CPU must not read an entry before
	// the others can see the ASID.
	arm64_dsb(ish);
	return asid;
}


uint64
VMSAv8TranslationMap::UserTTBR0() const
{
	return static_cast<uint64>(CurrentASID()) << 48 | fPageTable
		| (fHwFeature & HW_COMMON_NOT_PRIVATE ? 1 : 0);
}


int
VMSAv8TranslationMap::CalcStartLevel(int vaBits, int pageBits)
{
	int level = 4;

	int bitsLeft = vaBits - pageBits;
	while (bitsLeft > 0) {
		int tableBits = pageBits - 3;
		bitsLeft -= tableBits;
		level--;
	}

	ASSERT(level >= 0);

	return level;
}


bool
VMSAv8TranslationMap::Lock()
{
	TRACE("VMSAv8TranslationMap::Lock()\n");
	recursive_lock_lock(&fLock);
	return true;
}


void
VMSAv8TranslationMap::Unlock()
{
	TRACE("VMSAv8TranslationMap::Unlock()\n");
	if (recursive_lock_get_recursion(&fLock) == 1) {
		// released for good: what UnmapPage() left to Flush()
		Flush();
		if (sFreeEmptyTables && fTables.TooManyEmpty())
			FreeEmptyTables();
	}
	recursive_lock_unlock(&fLock);
}


addr_t
VMSAv8TranslationMap::MappedSize() const
{
	panic("VMSAv8TranslationMap::MappedSize not implemented");
	return 0;
}


size_t
VMSAv8TranslationMap::MaxPagesNeededToMap(addr_t start, addr_t end) const
{
	constexpr uint64_t level3Range = B_PAGE_SIZE * 512;
	constexpr uint64_t level2Range = level3Range * 512;
	constexpr uint64_t level1Range = level2Range * 512;
	constexpr uint64_t level0Range = level1Range * 512;

	if (start == 0) {
		start = level0Range - B_PAGE_SIZE;
		end += start;
	}

	size_t requiredPages[] = {
		end / level0Range + 1 - start / level0Range,
		end / level1Range + 1 - start / level1Range,
		end / level2Range + 1 - start / level2Range,
		end / level3Range + 1 - start / level3Range
	};

	size_t ret = 0;
	for (int i = fInitialLevel; i < 4; ++i) {
		ret += requiredPages[i];
	}

	return ret;
}


uint64_t*
VMSAv8TranslationMap::TableFromPa(phys_addr_t pa)
{
	return reinterpret_cast<uint64_t*>(KERNEL_PMAP_BASE + pa);
}


void
VMSAv8TranslationMap::FreeTable(phys_addr_t ptPa, uint64_t va, int level,
	vm_page_reservation* reservation)
{
	ASSERT(level < 4);

	int tableBits = fPageBits - 3;
	uint64_t tableSize = 1UL << tableBits;
	uint64_t vaMask = (1UL << fVaBits) - 1;

	int shift = tableBits * (3 - level) + fPageBits;
	uint64_t entrySize = 1UL << shift;

	uint64_t nextVa = va;
	uint64_t* pt = TableFromPa(ptPa);
	for (uint64_t i = 0; i < tableSize; i++) {
		uint64_t oldPte = (uint64_t) atomic_get_and_set64((int64*) &pt[i], 0);

		if (level < 3 && (oldPte & kPteTypeMask) == kPteTypeL012Table) {
			FreeTable(oldPte & kPteAddrMask, nextVa, level + 1, reservation);
		} else if ((oldPte & kPteTypeMask) != 0) {
			uint64_t fullVa = (fIsKernel ? ~vaMask : 0) | nextVa;

			// Use this rather than FlushVAIfAccessed so that we don't have to
			// acquire sAsidLock for every entry.
			flush_va_if_accessed(oldPte, fullVa, fASID);
		}

		nextVa += entrySize;
	}

	vm_page* page = vm_lookup_page(ptPa >> fPageBits);
	DEBUG_PAGE_ACCESS_START(page);
	vm_page_free_etc(NULL, page, reservation);
}


/*!	The page of the table \a ptePtr points into. */
/*static*/ inline vm_page*
VMSAv8TranslationMap::TableOf(const uint64_t* ptePtr)
{
	return vm_lookup_page(((addr_t)ptePtr - KERNEL_PMAP_BASE) / B_PAGE_SIZE);
}


/*!	The entry for \a va in its table of the given level. The tables above must
	exist.
*/
uint64_t*
VMSAv8TranslationMap::TableEntry(addr_t va, int level)
{
	const int tableBits = fPageBits - 3;
	const uint64_t tableMask = (1UL << tableBits) - 1;
	const uint64_t vaMask = (1UL << fVaBits) - 1;

	phys_addr_t table = fPageTable;
	for (int i = fInitialLevel; ; i++) {
		int shift = tableBits * (3 - i) + fPageBits;
		uint64_t* entry = TableFromPa(table)
			+ (((va & vaMask) >> shift) & tableMask);
		if (i == level)
			return entry;
		table = atomic_get64((int64_t*)entry) & kPteAddrMask;
	}
}


/*!	To be called when the valid level 3 entry \a ptePtr has been cleared. Its
	table is not freed before FreeEmptyTables().
*/
inline void
VMSAv8TranslationMap::EntryRemoved(const uint64_t* ptePtr)
{
	if (!fIsKernel)
		fTables.EntriesRemoved(TableOf(ptePtr), 1);
}


bool VMSAv8TranslationMap::sFreeEmptyTables = false;


/*!	Whether empty tables are freed before the address space is deleted. Off
	until it has run on real hardware, as QEMU has no walk caches that could go
	on using a table: "free_page_tables true" in the kernel settings.
*/
/*static*/ void
VMSAv8TranslationMap::InitFreeEmptyTables()
{
	sFreeEmptyTables = get_safemode_boolean("free_page_tables", false);
	if (sFreeEmptyTables)
		dprintf("free empty page tables\n");
}


/*!	Frees the level 3 tables that have been empty the longest, and the level 2
	tables that become empty by that (#663). The map must be locked, and nobody
	may use a pointer to a table meanwhile.

	The entries that referred to them can be in the walk caches of all CPUs,
	which may go on reading the tables because of that, and set access flags in
	them. After the entries were cleared (which is also the break of
	break-before-make for the next table there), everything of the ASID is
	invalidated. That includes the walk caches (only the TLBI operations for the
	last level leave them alone), and is broadcast to all CPUs.
	sAsidLock: a map that has just lost its ASID may still have entries in the
	walk caches, until who took the ASID has flushed it, with that lock held.
	And one that gets an ASID after we have found none gets it after our store
	of the entries.

	A CPU can also be in fixup_entry(), which walks the tables without our lock:
	wait for those, too.
*/
void
VMSAv8TranslationMap::FreeEmptyTables()
{
	ASSERT_LOCKED_RECURSIVE(&fLock);
	ASSERT(!fIsKernel);

	VMUserPageTables::PageList freeTables;

	while (vm_page* table = fTables.RemoveEmptyToFree()) {
		const addr_t va = VMUserPageTables::Base(table);
		uint64_t* entry = TableEntry(va, 2);

		ASSERT_ALWAYS_PRINT((uint64_t)atomic_get64((int64_t*)entry)
				== (((phys_addr_t)table->PhysicalPageNumber() << fPageBits)
					| kPteTypeL012Table),
			"table %p for %#" B_PRIxADDR ", but level 2 entry %#" B_PRIx64,
			table, va, atomic_get64((int64_t*)entry));

#if KDEBUG_LEVEL_2
		const uint64_t* entries = TableFromPa(
			(phys_addr_t)table->PhysicalPageNumber() << fPageBits);
		for (uint32 i = 0; i < (1U << (fPageBits - 3)); i++) {
			// (Protect() leaves attributes in entries that are not valid)
			ASSERT_PRINT((entries[i] & kPteValidMask) == 0,
				"table %p for %#" B_PRIxADDR " is not empty: %"
				B_PRIu32 ": %#" B_PRIx64, table, va, i, entries[i]);
		}
#endif

		atomic_set64((int64_t*)entry, 0);
		freeTables.Add(table);

		vm_page* directory = TableOf(entry);
		if (VMUserPageTables::DirectoryEntryRemoved(directory)
			&& fInitialLevel < 2) {
			atomic_set64((int64_t*)TableEntry(va, 1), 0);
			freeTables.Add(directory);
		}
	}

	if (freeTables.IsEmpty())
		return;

	{
		// A DSB only waits for the invalidations its own CPU issued.
		arm64_dsb(ish);
		InterruptsSpinLocker locker(sAsidLock);
		if (fASID != -1)
			flush_tlb_whole_asid(fASID);
	}
	arm64_wait_for_entry_fixups();

	vm_page_reservation reservation = {};
	while (vm_page* table = freeTables.RemoveHead()) {
		DEBUG_PAGE_ACCESS_START(table);
		vm_page_free_etc(NULL, table, &reservation);
	}
	vm_page_unreserve_pages(&reservation);
}


// Make a new page sub-table.
// The parent table is `ptPa`, and the new sub-table's PTE will be at `index`
// in it. It is for the address `va`.
// Returns the physical address of the new table, or the address of the existing
// one if the PTE is already filled.
phys_addr_t
VMSAv8TranslationMap::GetOrMakeTable(phys_addr_t ptPa, int level, int index,
	addr_t va, vm_page_reservation* reservation)
{
	ASSERT(level < 3);

	uint64_t* ptePtr = TableFromPa(ptPa) + index;
	uint64_t oldPte = atomic_get64((int64*) ptePtr);

	int type = oldPte & kPteTypeMask;
	ASSERT(type != kPteTypeL12Block);

	if (type == kPteTypeL012Table) {
		// This is table entry already, just return it
		return oldPte & kPteAddrMask;
	} else if (reservation != nullptr) {
		// Create new table there
		vm_page* page = vm_page_allocate_page(reservation, PAGE_STATE_WIRED | VM_PAGE_ALLOC_CLEAR);
		phys_addr_t newTablePa = page->PhysicalPageNumber() << fPageBits;
		DEBUG_PAGE_ACCESS_END(page);

		// We only create mappings at the final level so we don't need to handle
		// splitting block mappings
		ASSERT(type != kPteTypeL12Block);

		if (!fIsKernel && level >= 1) {
			// (level 2: a level 3 table, level 1: a level 2 table)
			ASSERT_LOCKED_RECURSIVE(&fLock);
			VMUserPageTables::InitTable(page, level == 2
				? ROUNDDOWN(va, (addr_t)1 << (2 * fPageBits - 3)) : 0, 0);
		}

		// Ensure that writes to page being attached have completed
		arm64_dsb(ishst);

		uint64_t oldPteRefetch = (uint64_t)atomic_test_and_set64((int64*) ptePtr,
			newTablePa | kPteTypeL012Table, oldPte);
		if (oldPteRefetch != oldPte) {
			// If the old PTE has mutated, it must be because another thread has allocated the
			// sub-table at the same time as us. If that has happened, deallocate the page we
			// setup and use the one they installed instead.
			ASSERT((oldPteRefetch & kPteTypeMask) == kPteTypeL012Table);
			DEBUG_PAGE_ACCESS_START(page);
			vm_page_free_etc(NULL, page, reservation);
			return oldPteRefetch & kPteAddrMask;
		}

		if (!fIsKernel && level == 2)
			VMUserPageTables::DirectoryEntryAdded(TableOf(ptePtr));

		return newTablePa;
	}

	// There's no existing table and we have no reservation
	return 0;
}


bool
flush_va_if_accessed(uint64_t pte, addr_t va, int asid)
{
	if (!is_pte_accessed(pte)
		&& ((pte & kPteValidMask) == 0 || (pte & kAttrSWMAYBECACHED) == 0)) {
		return false;
	}

	if ((pte & kAttrNG) == 0) {
		// Flush from all address spaces
		arm64_dsb(ishst); // Ensure PTE write completed
		asm("tlbi vaae1is, %0" ::"r"(((va >> 12) & kTLBIMask)));
		complete_broadcast_tlbi();
	} else if (asid != -1) {
		arm64_dsb(ishst); // Ensure PTE write completed
		asm("tlbi vae1is, %0" ::"r"(((va >> 12) & kTLBIMask) | (uint64_t(asid) << 48)));
		complete_broadcast_tlbi();
		return true;
	}

	return false;
}

/*!	The map's ASID, read without sAsidLock: an invalidation for an ASID
	the map has just lost only removes entries of the map that took it, which
	flushed the whole ASID when it did. A map that has none (-1) has no
	entries in any TLB, and gets a flushed one before it runs again.
*/
int
VMSAv8TranslationMap::CurrentASID() const
{
	return atomic_get((int32*)&fASID);
}


bool
VMSAv8TranslationMap::FlushVAIfAccessed(uint64_t pte, addr_t va)
{
	// No sAsidLock (#236): see CurrentASID(). Interrupts are still off: the
	// DSB has to run on the CPU that issued the invalidation.
	InterruptsLocker locker;
	return flush_va_if_accessed(pte, va, CurrentASID());
}


//	#pragma mark - VMSAv8TLBBatch


VMSAv8TLBBatch::VMSAv8TLBBatch(int32& asid)
	:
	fASID(asid),
	fCount(0),
	fTotal(0),
	fAllUser(false),
	fAllGlobal(false)
{
}


/*!	Records the invalidation of \a va if \a pte, the entry it had, may be
	in a TLB. The new entry must have been written already.
*/
void
VMSAv8TLBBatch::Add(uint64_t pte, addr_t va)
{
	if (!is_pte_accessed(pte)
		&& ((pte & kPteValidMask) == 0 || (pte & kAttrSWMAYBECACHED) == 0)) {
		return;
	}

	bool global = (pte & kAttrNG) == 0;

	if (++fTotal > kMaxPages) {
		if (global)
			fAllGlobal = true;
		else
			fAllUser = true;
		return;
	}

	fPages[fCount++] = (va & ~(addr_t)(B_PAGE_SIZE - 1)) | (global ? 1 : 0);
	if (fCount == kBatchSize)
		_FlushPages();
}


/*!	Invalidates what was recorded, and waits until every CPU has done it. */
void
VMSAv8TLBBatch::Complete()
{
	_FlushPages();

	if (!fAllUser && !fAllGlobal) {
		fTotal = 0;
		return;
	}

	InterruptsLocker locker;
	arm64_dsb(ishst);
	int asid = atomic_get(&fASID);
	if (fAllGlobal)
		asm volatile("tlbi vmalle1is" ::: "memory");
	else if (asid != -1)
		asm volatile("tlbi aside1is, %0" :: "r"(uint64_t(asid) << 48) : "memory");
	complete_broadcast_tlbi();

	fTotal = 0;
	fAllUser = false;
	fAllGlobal = false;
}


void
VMSAv8TLBBatch::_FlushPages()
{
	if (fCount == 0)
		return;

	// A DSB only waits for the invalidations its own CPU issued.
	cpu_status state = disable_interrupts();

	// A CPU could have assigned the map an ASID during the page-table walk.
	arm64_dsb(ishst);
	int asid = atomic_get(&fASID);
	for (int32 i = 0; i < fCount; i++) {
		uint64_t page = (fPages[i] >> 12) & kTLBIMask;
		if ((fPages[i] & 1) != 0)
			asm volatile("tlbi vaae1is, %0" :: "r"(page) : "memory");
		else if (asid != -1) {
			asm volatile("tlbi vae1is, %0"
				:: "r"(page | (uint64_t(asid) << 48)) : "memory");
		}
	}
	complete_broadcast_tlbi();

	restore_interrupts(state);
	fCount = 0;
}


bool
VMSAv8TranslationMap::AttemptPteBreakBeforeMake(uint64_t* ptePtr, uint64_t oldPte, addr_t va)
{
	uint64_t loadedPte = atomic_test_and_set64((int64_t*)ptePtr, 0, oldPte);
	if (loadedPte != oldPte)
		return false;

	FlushVAIfAccessed(oldPte, va);

	return true;
}


template<typename UpdatePte>
void
VMSAv8TranslationMap::ProcessRange(phys_addr_t ptPa, int level, addr_t va, size_t size,
    vm_page_reservation* reservation, UpdatePte&& updatePte)
{
	ASSERT(level < 4);
	ASSERT(ptPa != 0);

	uint64_t pageMask = (1UL << fPageBits) - 1;
	uint64_t vaMask = (1UL << fVaBits) - 1;

	ASSERT((va & pageMask) == 0);

	int tableBits = fPageBits - 3;
	uint64_t tableMask = (1UL << tableBits) - 1;

	int shift = tableBits * (3 - level) + fPageBits;
	uint64_t entrySize = 1UL << shift;
	uint64_t entryMask = entrySize - 1;

	uint64_t alignedDownVa = va & ~entryMask;
	uint64_t end = va + size - 1;
	if (level == 3)
		ASSERT(alignedDownVa == va);

    for (uint64_t effectiveVa = alignedDownVa; effectiveVa < end; effectiveVa += entrySize) {
		int index = ((effectiveVa & vaMask) >> shift) & tableMask;
		uint64_t* ptePtr = TableFromPa(ptPa) + index;

		if (level == 3) {
			updatePte(ptePtr, effectiveVa);
		} else {
			phys_addr_t subTable = GetOrMakeTable(ptPa, level, index,
				effectiveVa, reservation);

			// When reservation is null, we can't create a new subtable. This can be intentional,
			// for example when called from Unmap().
			if (subTable == 0)
				continue;

			if (effectiveVa < va) {
				// The range begins inside the slot.
				if (effectiveVa + entrySize - 1 > end) {
					// The range ends within the slot.
					ProcessRange(subTable, level + 1, va, size, reservation, updatePte);
				} else {
					// The range extends past the end of the slot.
					ProcessRange(subTable, level + 1, va, effectiveVa + entrySize - va, reservation, updatePte);
				}
			} else {
				// The range beginning is aligned to the slot.
				if (effectiveVa + entrySize - 1 > end) {
					// The range ends within the slot.
					ProcessRange(subTable, level + 1, effectiveVa, end - effectiveVa + 1,
						reservation, updatePte);
				} else {
					// The range extends past the end of the slot.
					ProcessRange(subTable, level + 1, effectiveVa, entrySize, reservation, updatePte);
				}
			}
		}
	}
}


/*!	Device memory is mapped Device-nGnRnE: a write has reached the device
	when the instruction is done. Some machines have device memory that only
	takes posted writes (Device-nGnRE) and answers the other kind with an
	SError: on Apple Silicon the windows of the PCIe host bridge, while every
	register of the SoC itself needs the non-posted kind. Whoever knows about
	such a range names it here before it is mapped; B_UNCACHED_MEMORY inside
	it then means Device-nGnRE.
*/
void
arm64_add_posted_mmio_range(phys_addr_t base, phys_size_t size)
{
	if (size == 0 || sPostedRangeCount >= kMaxPostedRanges) {
		dprintf("posted device memory: no room for %#" B_PRIxPHYSADDR "\n",
			base);
		return;
	}
	sPostedRanges[sPostedRangeCount].base = base;
	sPostedRanges[sPostedRangeCount].end = base + size - 1;
	sPostedRangeCount++;
	dprintf("posted device memory (Device-nGnRE): %#" B_PRIxPHYSADDR " to %#"
		B_PRIxPHYSADDR "\n", base, base + size - 1);
}


/*!	The attributes \a attr for the page at \a pa: those of non-posted device
	memory become those of posted device memory inside a posted range.
*/
uint64_t
VMSAv8TranslationMap::DeviceMemoryAttr(uint64_t attr, phys_addr_t pa)
{
	if (sPostedRangeCount == 0
		|| ((attr >> 2) & 7) != MairIndex(MAIR_DEVICE_nGnRnE)) {
		return attr;
	}
	for (int32 i = 0; i < sPostedRangeCount; i++) {
		if (pa >= sPostedRanges[i].base && pa <= sPostedRanges[i].end) {
			return (attr & ~(7UL << 2))
				| ((uint64_t)MairIndex(MAIR_DEVICE_nGnRE) << 2);
		}
	}
	return attr;
}


uint8_t
VMSAv8TranslationMap::MairIndex(uint8_t type)
{
	for (int i = 0; i < 8; i++)
		if (((fMair >> (i * 8)) & 0xff) == type)
			return i;

	panic("MAIR entry not found");
	return 0;
}


uint64_t
VMSAv8TranslationMap::GetMemoryAttr(uint32 attributes, uint32 memoryType, bool isKernel)
{
	uint64_t attr = 0;

	if (!isKernel)
		attr |= kAttrNG;

	if ((attributes & B_EXECUTE_AREA) == 0)
		attr |= kAttrUXN;
	if ((attributes & B_KERNEL_EXECUTE_AREA) == 0)
		attr |= kAttrPXN;

	// SWDBM is software reserved bit that we use to mark that
	// writes are allowed, and fault handler should clear kAttrAPReadOnly.
	// In that case kAttrAPReadOnly doubles as not-dirty bit.
	// Additionally dirty state can be stored in SWDIRTY, in order not to lose
	// dirty state when changing protection from RW to RO.

	// All page permissions begin life in RO state.
	attr |= kAttrAPReadOnly;

	// User-Execute implies User-Read, because it would break PAN otherwise
	if ((attributes & B_READ_AREA) != 0 || (attributes & B_EXECUTE_AREA) != 0)
		attr |= kAttrAPUserAccess; // Allow user reads

	if ((attributes & B_WRITE_AREA) != 0 || (attributes & B_KERNEL_WRITE_AREA) != 0)
		attr |= kAttrSWDBM; // Mark as writeable

	// When supported by hardware copy our SWDBM bit into DBM,
	// so that kAttrAPReadOnly is cleared on write attempt automatically
	// without going through fault handler.
	if ((fHwFeature & HW_DIRTY) != 0 && (attr & kAttrSWDBM) != 0)
		attr |= kAttrDBM;

	// Kernel stacks start out accessed and writable. Exception and interrupt
	// entry push their frame onto the stack, and a page that first gets
	// written there faults inside the entry code, which cannot be handled
	// ("unhandled pagefault" on the stack) on CPUs that leave the access flag
	// and the dirty state to software, such as the Cortex-A72. With KDEBUG the
	// stacks of kernel threads used to be filled at creation, which hid this.
	if (isKernel && (attributes & B_KERNEL_STACK_AREA) != 0
		&& (attr & kAttrSWDBM) != 0) {
		attr &= ~kAttrAPReadOnly;
		attr |= kAttrAF;
	}

	attr |= kAttrSHInnerShareable; // Inner Shareable

	uint8_t type = MAIR_NORMAL_WB;

	switch (memoryType & B_MEMORY_TYPE_MASK) {
		case B_UNCACHED_MEMORY:
			// TODO: This probably should be nGnRE for PCI
			type = MAIR_DEVICE_nGnRnE;
			break;
		case B_WRITE_COMBINING_MEMORY:
			type = MAIR_NORMAL_NC;
			break;
		case B_WRITE_THROUGH_MEMORY:
			type = MAIR_NORMAL_WT;
			break;
		case B_WRITE_PROTECTED_MEMORY:
			type = MAIR_NORMAL_WT;
			break;
		default:
		case B_WRITE_BACK_MEMORY:
			type = MAIR_NORMAL_WB;
			break;
	}

	attr |= MairIndex(type) << 2;

	return attr;
}


status_t
VMSAv8TranslationMap::Map(addr_t va, phys_addr_t pa, uint32 attributes, uint32 memoryType,
	vm_page_reservation* reservation)
{
	TRACE("VMSAv8TranslationMap::Map(0x%" B_PRIxADDR ", 0x%" B_PRIxADDR
		", 0x%x, 0x%x)\n", va, pa, attributes, memoryType);

	SplitLargePages(va, va);

	ThreadCPUPinner pinner(thread_get_current_thread());

	// An entry UnmapPage() left in a TLB must be gone before a new one can
	// take its place (break-before-make). Only a holder of the lock can
	// have left one for this address.
	if (recursive_lock_get_recursion(&fLock) > 0)
		Flush();

	ASSERT(ValidateVa(va));
	uint64_t attr = GetMemoryAttr(attributes, memoryType, fIsKernel);

	// A page is mapped because it is about to be used (or is one of the
	// neighbours fault-around maps with it). Where the CPU leaves the access
	// flag to software (Cortex-A72), an entry without it costs an access
	// flag fault on the first use: start with it set, as MapLarge() and the
	// kernel stacks do (#237). The page counts as accessed once.
	if ((fHwFeature & HW_ACCESS) == 0)
		attr |= kAttrAF;

	// During first mapping we need to allocate root table
	if (fPageTable == 0) {
		vm_page* page = vm_page_allocate_page(reservation, PAGE_STATE_WIRED | VM_PAGE_ALLOC_CLEAR);
		DEBUG_PAGE_ACCESS_END(page);
		fPageTable = page->PhysicalPageNumber() << fPageBits;
	}

	ProcessRange(fPageTable, fInitialLevel, va, B_PAGE_SIZE, reservation,
		[=](uint64_t* ptePtr, uint64_t effectiveVa) {
			phys_addr_t effectivePa = effectiveVa - va + pa;

			// The instruction caches first, as Linux does it: once the entry
			// is in place, another thread of the team can run the page.
			if ((attributes & (B_EXECUTE_AREA | B_KERNEL_EXECUTE_AREA)) != 0) {
				arch_cpu_sync_icache((void*)(KERNEL_PMAP_BASE + effectivePa),
					B_PAGE_SIZE);
			}

			bool replaced = false;
			while (true) {
				uint64_t oldPte = atomic_get64((int64*)ptePtr);
				uint64_t newPte = effectivePa
					| DeviceMemoryAttr(attr, effectivePa) | kPteTypeL3Page;

				if (newPte == oldPte)
					return;

				if ((oldPte & kPteValidMask) != 0) {
					// ARM64 requires "break-before-make". We must set the PTE to an invalid
					// entry and flush the TLB as appropriate before we can write the new PTE.
					if (!AttemptPteBreakBeforeMake(ptePtr, oldPte, effectiveVa))
						continue;
					replaced = true;
				}

				// Install the new PTE
				atomic_set64((int64*)ptePtr, newPte);
				arm64_dsb(ishst); // Ensure PTE write completed
				arm64_isb();
				break;
			}

			if (!fIsKernel && !replaced)
				fTables.EntryAdded(TableOf(ptePtr));
		});

	return B_OK;
}


status_t
VMSAv8TranslationMap::Unmap(addr_t start, addr_t end)
{
	TRACE("VMSAv8TranslationMap::Unmap(0x%" B_PRIxADDR ", 0x%" B_PRIxADDR
		")\n", start, end);
	SplitLargePages(start, end);
	ThreadCPUPinner pinner(thread_get_current_thread());

	size_t size = end - start + 1;
	ASSERT(ValidateVa(start));

	if (fPageTable == 0)
		return B_OK;

	VMSAv8TLBBatch batch(fASID);
	ProcessRange(fPageTable, fInitialLevel, start, size, nullptr,
		[=, &batch](uint64_t* ptePtr, uint64_t effectiveVa) {
			ASSERT(effectiveVa <= end);
			uint64_t oldPte = atomic_get_and_set64((int64_t*)ptePtr, 0);
			batch.Add(oldPte, effectiveVa);
			if ((oldPte & kPteValidMask) != 0)
				EntryRemoved(ptePtr);
		});
	batch.Complete();

	return B_OK;
}


status_t
VMSAv8TranslationMap::UnmapPage(VMArea* area, addr_t address,
	bool updatePageQueue, bool deletingAddressSpace, uint32* _flags)
{
	ASSERT(address % B_PAGE_SIZE == 0);
	ASSERT(_flags == NULL || !updatePageQueue);

	TRACE("VMSAv8TranslationMap::UnmapPage(0x%" B_PRIxADDR "(%s), 0x%"
		B_PRIxADDR ", %d)\n", (addr_t)area, area->name, address,
		updatePageQueue);

	ASSERT(ValidateVa(address));
	SplitLargePages(address, address);
	ThreadCPUPinner pinner(thread_get_current_thread());
	RecursiveLocker locker(fLock);

	uint64_t oldPte = 0;
	ProcessRange(fPageTable, fInitialLevel, address, B_PAGE_SIZE, nullptr,
		[=, &oldPte](uint64_t* ptePtr, uint64_t effectiveVa) {
			oldPte = atomic_get_and_set64((int64_t*)ptePtr, 0);
			if (deletingAddressSpace)
				return;
			if ((oldPte & kPteValidMask) != 0)
				EntryRemoved(ptePtr);
			if (_flags != NULL) {
				// UnmapArea(): its Unlock() invalidates them all (#236)
				fPendingInvalidations.Add(oldPte, effectiveVa);
			} else
				FlushVAIfAccessed(oldPte, effectiveVa);
		});
	if (_flags != NULL && recursive_lock_get_recursion(&fLock) == 1) {
		// the caller does not hold the lock: nobody else would flush them
		Flush();
	}

	if ((oldPte & kPteValidMask) == 0)
		return B_ENTRY_NOT_FOUND;

	pinner.Unlock();

	if (_flags == NULL) {
		if (sFreeEmptyTables && fTables.TooManyEmpty())
			FreeEmptyTables();

		locker.Detach();
		PageUnmapped(area, (oldPte & kPteAddrMask) >> fPageBits, is_pte_accessed(oldPte),
			is_pte_dirty(oldPte), updatePageQueue);
	} else {
		uint32 flags = PAGE_PRESENT;
		if (is_pte_accessed(oldPte))
			flags |= PAGE_ACCESSED;
		if (is_pte_dirty(oldPte))
			flags |= PAGE_MODIFIED;
		*_flags = flags;
	}

	return B_OK;
}


void
VMSAv8TranslationMap::UnmapPages(VMArea* area, addr_t address, size_t size,
	bool updatePageQueue, bool deletingAddressSpace)
{
	TRACE("VMSAv8TranslationMap::UnmapPages(0x%" B_PRIxADDR "(%s), 0x%"
		B_PRIxADDR ", 0x%" B_PRIxSIZE ", %d)\n", (addr_t)area,
		area->name, address, size, updatePageQueue);

	ASSERT(ValidateVa(address));
	VMAreaMappings queue;
	SplitLargePages(address, address + size - 1);
	ThreadCPUPinner pinner(thread_get_current_thread());
	RecursiveLocker locker(fLock);

	// The invalidations are done together at the end (#236). The pages
	// cannot be reused before: the caller holds their caches' locks (see
	// unmap_pages()). While the address space is being deleted, there is
	// nothing to invalidate, as in UnmapPage(): no CPU runs it any more, and
	// its ASID is flushed when it is handed out again.
	VMSAv8TLBBatch batch(fASID);
	ProcessRange(fPageTable, fInitialLevel, address, size, nullptr,
		[=, &queue, &batch](uint64_t* ptePtr, uint64_t effectiveVa) {
			uint64_t oldPte = atomic_get_and_set64((int64_t*)ptePtr, 0);
			if (!deletingAddressSpace)
				batch.Add(oldPte, effectiveVa);
			if ((oldPte & kPteValidMask) == 0)
				return;
			if (!deletingAddressSpace)
				EntryRemoved(ptePtr);

			if (area->cache_type == CACHE_TYPE_DEVICE)
				return;

			page_num_t page = (oldPte & kPteAddrMask) >> fPageBits;
			PageUnmapped(area, page,
				is_pte_accessed(oldPte), is_pte_dirty(oldPte),
				updatePageQueue, &queue);
		});

	batch.Complete();
	if (sFreeEmptyTables && fTables.TooManyEmpty())
		FreeEmptyTables();

	// TODO: As in UnmapPage() we can lose page dirty flags here. ATM it's not
	// really critical here, as in all cases this method is used, the unmapped
	// area range is unmapped for good (resized/cut) and the pages will likely
	// be freed.

	locker.Unlock();

	// free removed mappings
	bool isKernelSpace = area->address_space == VMAddressSpace::Kernel();
	uint32 freeFlags = CACHE_DONT_WAIT_FOR_MEMORY
		| (isKernelSpace ? CACHE_DONT_LOCK_KERNEL_SPACE : 0);

	while (vm_page_mapping* mapping = queue.RemoveHead())
		vm_free_page_mapping(mapping->page->PhysicalPageNumber(), mapping, freeFlags);
}


bool
VMSAv8TranslationMap::ValidateVa(addr_t va)
{
	uint64_t vaMask = (1UL << fVaBits) - 1;
	bool kernelAddr = (va & (1UL << 63)) != 0;
	if (kernelAddr != fIsKernel)
		return false;
	if ((va & ~vaMask) != (fIsKernel ? ~vaMask : 0))
		return false;
	return true;
}


status_t
VMSAv8TranslationMap::Query(addr_t va, phys_addr_t* pa, uint32* flags)
{
	*flags = 0;
	*pa = 0;

	uint64_t pageMask = (1UL << fPageBits) - 1;
	va &= ~pageMask;

	ThreadCPUPinner pinner(thread_get_current_thread());
	ASSERT(ValidateVa(va));

	auto query = [=](uint64_t* ptePtr, uint64_t effectiveVa) {
			uint64_t pte = atomic_get64((int64_t*)ptePtr);

			// Don't set flags for invalid entries
			if ((pte & kPteValidMask) == 0)
				return;

			*pa = pte & kPteAddrMask;
			*flags |= PAGE_PRESENT | B_KERNEL_READ_AREA;
			if (is_pte_accessed(pte))
				*flags |= PAGE_ACCESSED;
			if (is_pte_dirty(pte))
				*flags |= PAGE_MODIFIED;

			if ((pte & kAttrPXN) == 0)
				*flags |= B_KERNEL_EXECUTE_AREA;

			if ((pte & kAttrAPUserAccess) != 0) {
				*flags |= B_READ_AREA;
				if ((pte & kAttrUXN) == 0)
					*flags |= B_EXECUTE_AREA;
			}

			if ((pte & kAttrSWDBM) != 0) {
				*flags |= B_KERNEL_WRITE_AREA;
				if ((pte & kAttrAPUserAccess) != 0)
					*flags |= B_WRITE_AREA;
			}
		};

	if (atomic_get(&fLargePageCount) > 0) {
		if (uint64_t* block = BlockEntry(va)) {
			query(block, va);
			if (*flags != 0) {
				*pa = (*pa & ~(phys_addr_t)(LargePageSize() - 1))
					+ (va & (LargePageSize() - 1));
				return B_OK;
			}
		}
	}

	ProcessRange(fPageTable, fInitialLevel, va, B_PAGE_SIZE, nullptr, query);

	return B_OK;
}


status_t
VMSAv8TranslationMap::QueryInterrupt(
	addr_t virtualAddress, phys_addr_t* _physicalAddress, uint32* _flags)
{
	return Query(virtualAddress, _physicalAddress, _flags);
}


status_t
VMSAv8TranslationMap::Protect(addr_t start, addr_t end, uint32 attributes, uint32 memoryType)
{
	SplitLargePages(start, end);
	TRACE("VMSAv8TranslationMap::Protect(0x%" B_PRIxADDR ", 0x%"
		B_PRIxADDR ", 0x%x, 0x%x)\n", start, end, attributes, memoryType);

	uint64_t attr = GetMemoryAttr(attributes, memoryType, fIsKernel);
	size_t size = end - start + 1;
	ASSERT(ValidateVa(start));

	ThreadCPUPinner pinner(thread_get_current_thread());

	VMSAv8TLBBatch batch(fASID);
	ProcessRange(fPageTable, fInitialLevel, start, size, nullptr,
		[=, &batch](uint64_t* ptePtr, uint64_t effectiveVa) {
			ASSERT(effectiveVa <= end);
			uint64_t currentPte = atomic_get64((int64_t*)ptePtr);
			phys_addr_t pa = currentPte & kPteAddrMask;

			// The instruction caches need to be brought in line with the page
			// when it becomes executable, or when it was writable through this
			// entry (JIT code made read+execute). A page that stays executable
			// and was read-only here has nothing new for them (#235): fork()
			// and mprotect() on such ranges used to clean and invalidate
			// every page of them again.
			if ((attributes & (B_EXECUTE_AREA | B_KERNEL_EXECUTE_AREA)) != 0
				&& (currentPte & kPteValidMask) != 0 && pa != 0
				&& ((currentPte & (kAttrUXN | kAttrPXN))
						== (kAttrUXN | kAttrPXN)
					|| (currentPte & kAttrSWDBM) != 0)) {
				arch_cpu_sync_icache((void*)(KERNEL_PMAP_BASE + pa),
					B_PAGE_SIZE);
			}

			// We need to use an atomic compare-swap loop because we must
			// need to clear somes bits while setting others.
			while (true) {
				uint64_t oldPte = atomic_get64((int64_t*)ptePtr);
				uint64_t newPte = oldPte & ~kPteAttrMask;
				newPte |= DeviceMemoryAttr(attr, oldPte & kPteAddrMask);

				// Preserve access bit.
				newPte |= oldPte & kAttrAF;

				// Preserve the dirty bit.
				if (is_pte_dirty(oldPte))
					newPte = set_pte_dirty(newPte);

				uint64_t oldMemoryType = oldPte & (kAttrShareability | kAttrMemoryAttrIdx);
				uint64_t newMemoryType = newPte & (kAttrShareability | kAttrMemoryAttrIdx);
				if (oldMemoryType != newMemoryType) {
					// ARM64 requires "break-before-make". We must set the PTE to an invalid
					// entry and flush the TLB as appropriate before we can write the new PTE.
					// In this case specifically, it applies any time we change cacheability or
					// shareability.
					if (!AttemptPteBreakBeforeMake(ptePtr, oldPte, effectiveVa))
						continue;

					atomic_set64((int64_t*)ptePtr, newPte);
					arm64_dsb(ishst); // Ensure PTE write completed
					arm64_isb();

					// No compare-exchange loop required in this case.
					break;
				} else {
					if ((uint64_t)atomic_test_and_set64((int64_t*)ptePtr, newPte, oldPte) == oldPte) {
						batch.Add(oldPte, effectiveVa);
						break;
					}
				}
			}
		});
	batch.Complete();

	return B_OK;
}


status_t
VMSAv8TranslationMap::ClearFlags(addr_t va, uint32 flags)
{
	SplitLargePages(va, va);
	ASSERT(ValidateVa(va));

	bool clearAF = flags & PAGE_ACCESSED;
	bool setRO = flags & PAGE_MODIFIED;

	if (!clearAF && !setRO)
		return B_OK;

	ThreadCPUPinner pinner(thread_get_current_thread());

	ProcessRange(fPageTable, fInitialLevel, va, B_PAGE_SIZE, nullptr,
		[=](uint64_t* ptePtr, uint64_t effectiveVa) {
			if (clearAF && setRO) {
				// We need to use an atomic compare-swap loop because we must
				// need to clear one bit while setting the other.
				while (true) {
					uint64_t oldPte = atomic_get64((int64_t*)ptePtr);
					uint64_t newPte = oldPte & ~kAttrAF;
					newPte = set_pte_clean(newPte);

                    if ((uint64_t)atomic_test_and_set64((int64_t*)ptePtr, newPte, oldPte) == oldPte) {
						FlushVAIfAccessed(oldPte, va);
						break;
					}
				}
			} else if (clearAF) {
				// no invalidation: mark the entry as possibly cached first
				atomic_or64((int64_t*)ptePtr, kAttrSWMAYBECACHED);
				atomic_and64((int64_t*)ptePtr, ~kAttrAF);
			} else {
				while (true) {
					uint64_t oldPte = atomic_get64((int64_t*)ptePtr);
					if (!is_pte_dirty(oldPte))
						return;
					uint64_t newPte = set_pte_clean(oldPte);
                    if ((uint64_t)atomic_test_and_set64((int64_t*)ptePtr, newPte, oldPte) == oldPte) {
						FlushVAIfAccessed(oldPte, va);
						break;
					}
				}
			}
		});

	return B_OK;
}


bool
VMSAv8TranslationMap::ClearAccessedAndModified(
	VMArea* area, addr_t address, bool unmapIfUnaccessed, bool& _modified)
{
	TRACE("VMSAv8TranslationMap::ClearAccessedAndModified(0x%"
		B_PRIxADDR "(%s), 0x%" B_PRIxADDR ", %d)\n", (addr_t)area,
		area->name, address, unmapIfUnaccessed);
	ASSERT(ValidateVa(address));

	RecursiveLocker locker(fLock);
	SplitLargePages(address, address);
	ThreadCPUPinner pinner(thread_get_current_thread());

	uint64_t oldPte = 0;
	ProcessRange(fPageTable, fInitialLevel, address, B_PAGE_SIZE, nullptr,
		[=, &oldPte](uint64_t* ptePtr, uint64_t effectiveVa) {
			// We need to use an atomic compare-swap loop because we must
			// first read the old PTE and make decisions based on the AF
			// bit to proceed.
			while (true) {
				oldPte = atomic_get64((int64_t*)ptePtr);
				if ((oldPte & kPteValidMask) == 0)
					return;
				uint64_t newPte = oldPte & ~(kAttrAF | kAttrSWMAYBECACHED);
				newPte = set_pte_clean(newPte);

				// If the page has been not be accessed, then unmap it.
				if (unmapIfUnaccessed && (oldPte & kAttrAF) == 0)
					newPte = 0;

				if ((uint64_t)atomic_test_and_set64((int64_t*)ptePtr, newPte, oldPte) == oldPte) {
					if (newPte == 0)
						EntryRemoved(ptePtr);
					break;
				}
			}
			arm64_dsb(ishst); // Ensure PTE write completed
		});

	pinner.Unlock();
	if ((oldPte & kPteValidMask) == 0) {
		_modified = false;
		return false;
	}
	_modified = is_pte_dirty(oldPte);

	// Accessed state comes from the PTE. A global flush or a user map whose
	// ASID was recycled need not return true from FlushVAIfAccessed(), but
	// their accessed PTE was retained and still needs its mapping record.
	// An entry whose AF was cleared before without an invalidation is
	// flushed as well.
	FlushVAIfAccessed(oldPte, address);
	if (is_pte_accessed(oldPte))
		return true;

	if (!unmapIfUnaccessed)
		return false;

	if (sFreeEmptyTables && fTables.TooManyEmpty())
		FreeEmptyTables();

	locker.Detach(); // UnaccessedPageUnmapped takes ownership
	phys_addr_t oldPa = oldPte & kPteAddrMask;
	UnaccessedPageUnmapped(area, oldPa >> fPageBits);
	return false;
}



bool
VMSAv8TranslationMap::TestAndClearAccessed(VMArea* area, addr_t address,
	bool& _modified)
{
	ASSERT(ValidateVa(address));

	// A stale TLB entry only delays AF being set again, so no invalidation
	// (and no sAsidLock); the entry is marked as possibly cached, so that
	// the next change invalidates it. The dirty state stays.
	// No lock either: the caller holds the page's cache lock, so the mapping
	// stays, and with it the tables (only empty ones are freed).
	ThreadCPUPinner pinner(thread_get_current_thread());

	if (atomic_get(&fLargePageCount) > 0) {
		// One AF for all pages of a block: its first page clears it, the
		// others only report it. (An existing mapping can't become a block,
		// only be split.)
		if (uint64_t* block = BlockEntry(address)) {
			uint64_t oldPte = atomic_get64((int64_t*)block);
			while (address % LargePageSize() == 0
				&& (oldPte & kPteTypeMask) == kPteTypeL12Block
				&& (oldPte & kAttrAF) != 0) {
				uint64_t newPte = (oldPte & ~kAttrAF) | kAttrSWMAYBECACHED;
				uint64_t previous = (uint64_t)atomic_test_and_set64(
					(int64_t*)block, newPte, oldPte);
				if (previous == oldPte)
					break;
				oldPte = previous;
			}
			if ((oldPte & kPteTypeMask) == kPteTypeL12Block) {
				_modified = is_pte_dirty(oldPte);
				return is_pte_accessed(oldPte);
			}
		}
	}

	uint64_t oldPte = 0;
	ProcessRange(fPageTable, fInitialLevel, address, B_PAGE_SIZE, nullptr,
		[&oldPte](uint64_t* ptePtr, uint64_t effectiveVa) {
			while (true) {
				oldPte = atomic_get64((int64_t*)ptePtr);
				if ((oldPte & kPteValidMask) == 0 || (oldPte & kAttrAF) == 0)
					return;
				uint64_t newPte = (oldPte & ~kAttrAF) | kAttrSWMAYBECACHED;
				if ((uint64_t)atomic_test_and_set64((int64_t*)ptePtr, newPte,
						oldPte) == oldPte) {
					return;
				}
			}
		});

	if ((oldPte & kPteValidMask) == 0) {
		_modified = false;
		return false;
	}
	_modified = is_pte_dirty(oldPte);
	return is_pte_accessed(oldPte);
}


size_t
VMSAv8TranslationMap::LargePageSize() const
{
	// level 2 blocks with the 4 KiB granule
	if (fIsKernel || fPageBits != 12 || fInitialLevel > 2)
		return 0;
	return 1UL << (fPageBits + (fPageBits - 3));
}


/*!	The level 2 entry for \a va, creating the tables above it from
	\a reservation if that is not \c NULL.
*/
uint64_t*
VMSAv8TranslationMap::LargePageEntry(addr_t va, vm_page_reservation* reservation)
{
	if (fPageTable == 0)
		return NULL;

	const int tableBits = fPageBits - 3;
	const uint64_t tableMask = (1UL << tableBits) - 1;
	const uint64_t vaMask = (1UL << fVaBits) - 1;

	phys_addr_t table = fPageTable;
	for (int level = fInitialLevel; level < 2; level++) {
		int shift = tableBits * (3 - level) + fPageBits;
		int index = ((va & vaMask) >> shift) & tableMask;
		uint64_t entry = atomic_get64((int64_t*)(TableFromPa(table) + index));
		if ((entry & kPteTypeMask) == kPteTypeL12Block)
			return NULL;
		table = GetOrMakeTable(table, level, index, va, reservation);
		if (table == 0)
			return NULL;
	}

	int shift = tableBits + fPageBits;
	int index = ((va & vaMask) >> shift) & tableMask;
	return TableFromPa(table) + index;
}


uint64_t*
VMSAv8TranslationMap::BlockEntry(addr_t va)
{
	uint64_t* entry = LargePageEntry(va, NULL);
	if (entry == NULL
		|| (atomic_get64((int64_t*)entry) & kPteTypeMask) != kPteTypeL12Block) {
		return NULL;
	}
	return entry;
}


bool
VMSAv8TranslationMap::CanMapLarge(addr_t va)
{
	ASSERT_LOCKED_RECURSIVE(&fLock);

	size_t largeSize = LargePageSize();
	if (largeSize == 0 || va % largeSize != 0)
		return false;

	ThreadCPUPinner pinner(thread_get_current_thread());
	uint64_t* entry = LargePageEntry(va, NULL);
	return entry == NULL || atomic_get64((int64_t*)entry) == 0;
}


status_t
VMSAv8TranslationMap::MapLarge(addr_t va, phys_addr_t pa, uint32 attributes,
	uint32 memoryType, vm_page_reservation* reservation)
{
	ASSERT_LOCKED_RECURSIVE(&fLock);

	size_t largeSize = LargePageSize();
	if (largeSize == 0 || va % largeSize != 0 || pa % largeSize != 0)
		return B_BAD_VALUE;
	ASSERT(ValidateVa(va));

	ThreadCPUPinner pinner(thread_get_current_thread());

	if (fPageTable == 0) {
		vm_page* page = vm_page_allocate_page(reservation,
			PAGE_STATE_WIRED | VM_PAGE_ALLOC_CLEAR);
		DEBUG_PAGE_ACCESS_END(page);
		fPageTable = page->PhysicalPageNumber() << fPageBits;
	}

	uint64_t* entry = LargePageEntry(va, reservation);
	if (entry == NULL)
		return B_NO_MEMORY;
	if (atomic_get64((int64_t*)entry) != 0)
		return B_BUSY;
	if (reservation->count == 0)
		return B_NO_MEMORY;

	// keep a page to split it later
	reservation->count--;
	fSplitReservation.count++;

	// It is about to be accessed: start with AF set, so that there is no
	// access flag fault on CPUs that leave it to software.
	uint64_t attr = GetMemoryAttr(attributes, memoryType, false) | kAttrAF;
	if ((attributes & (B_EXECUTE_AREA | B_KERNEL_EXECUTE_AREA)) != 0)
		arch_cpu_sync_icache((void*)(KERNEL_PMAP_BASE + pa), largeSize);
	atomic_set64((int64_t*)entry, pa | attr | kPteTypeL12Block);
	VMUserPageTables::DirectoryEntryAdded(TableOf(entry));
	arm64_dsb(ishst);
	arm64_isb();

	atomic_add(&fLargePageCount, 1);
	return B_OK;
}


/*!	Splits the blocks in the range into level 3 tables, so that the callers
	can work on page entries.
*/
void
VMSAv8TranslationMap::SplitLargePages(addr_t start, addr_t end)
{
	if (atomic_get(&fLargePageCount) == 0)
		return;

	const size_t largeSize = LargePageSize();
	RecursiveLocker locker(fLock);
	ThreadCPUPinner pinner(thread_get_current_thread());

	for (addr_t va = ROUNDDOWN(start, largeSize); va <= end; va += largeSize) {
		if (uint64_t* entry = BlockEntry(va))
			SplitLargePage(va, entry);
		if (va + largeSize < va)
			break;
	}
}


void
VMSAv8TranslationMap::SplitLargePage(addr_t va, uint64_t* entry)
{
	// break before make: invalid, invalidated, then the table
	uint64_t oldPte = atomic_get64((int64_t*)entry);
	while (true) {
		uint64_t previous = (uint64_t)atomic_test_and_set64((int64_t*)entry,
			0, oldPte);
		if (previous == oldPte)
			break;
		oldPte = previous;
	}
	arm64_dsb(ishst);
	// whatever AF says: the block may be in a TLB
	flush_va_if_accessed(oldPte | kAttrAF, va, CurrentASID());

	vm_page* page = vm_page_allocate_page(&fSplitReservation,
		PAGE_STATE_WIRED | VM_PAGE_ALLOC_CLEAR);
	DEBUG_PAGE_ACCESS_END(page);
	VMUserPageTables::InitTable(page, va, 1U << (fPageBits - 3));
	phys_addr_t tablePa = page->PhysicalPageNumber() << fPageBits;
	uint64_t* table = TableFromPa(tablePa);

	const size_t largeSize = LargePageSize();
	phys_addr_t base = oldPte & kPteAddrMask & ~(phys_addr_t)(largeSize - 1);
	uint64_t attr = oldPte & ~(kPteAddrMask | kPteTypeMask);
	for (uint32 i = 0; i < (1U << (fPageBits - 3)); i++) {
		table[i] = (base + ((phys_addr_t)i << fPageBits)) | attr
			| kPteTypeL3Page;
	}

	arm64_dsb(ishst);
	atomic_set64((int64_t*)entry, tablePa | kPteTypeL012Table);
	arm64_dsb(ishst);
	arm64_isb();

	atomic_add(&fLargePageCount, -1);
}

void
VMSAv8TranslationMap::Flush()
{
	// Everything but the UnmapPage() calls of UnmapArea() invalidates before
	// it returns.
	if (!fPendingInvalidations.IsEmpty())
		fPendingInvalidations.Complete();
}
