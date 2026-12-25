/*
 * Copyright 2022 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef VMSA_V8_TRANSLATION_MAP_H
#define VMSA_V8_TRANSLATION_MAP_H


#include <arch_cpu_defs.h>
#include <vm/VMTranslationMap.h>
#include <vm/VMUserPageTables.h>
#include <vm/vm_page.h>


static constexpr uint64_t kPteAddrMask = (((1UL << 36) - 1) << 12);
static constexpr uint64_t kPteAttrMask = ~(kPteAddrMask | 0x3);
static constexpr uint64_t kPteTLBCompatMask = (kPteAddrMask | (0x3 << 2) | (0x3 << 8));

static constexpr uint64_t kPteValidMask = 0x1;
static constexpr uint64_t kPteTypeMask = 0x3;
static constexpr uint64_t kPteTypeL012Table = 0x3;
static constexpr uint64_t kPteTypeL12Block = 0x1;
static constexpr uint64_t kPteTypeL3Page = 0x3;

static constexpr uint64_t kAttrSWMAYBECACHED = (1UL << 57);
	// AF was cleared without a TLB invalidation (page daemon ageing), so a
	// TLB may still hold the entry
static constexpr uint64_t kAttrSWDIRTY = (1UL << 56);
static constexpr uint64_t kAttrSWDBM = (1UL << 55);
static constexpr uint64_t kAttrUXN = (1UL << 54);
static constexpr uint64_t kAttrPXN = (1UL << 53);
static constexpr uint64_t kAttrDBM = (1UL << 51);
static constexpr uint64_t kAttrNG = (1UL << 11);
static constexpr uint64_t kAttrAF = (1UL << 10);
static constexpr uint64_t kAttrShareability = (3UL << 8);
static constexpr uint64_t kAttrSHInnerShareable = (3UL << 8);
static constexpr uint64_t kAttrAPReadOnly = (1UL << 7);
static constexpr uint64_t kAttrAPUserAccess = (1UL << 6);
static constexpr uint64_t kAttrMemoryAttrIdx = (3UL << 2);

static constexpr uint64_t kTLBIMask = ((1UL << 44) - 1);
static constexpr uint64_t kASIDMask = 0xFF00000000000000UL;


/*!	The TLB invalidations of an operation on a translation map, collected
	(#236): after the page table entries have been changed, one DSB ISHST,
	the TLBIs of up to kBatchSize pages, and one DSB ISH that waits for all
	CPUs to have done them, instead of both barriers for every page. Above
	kMaxPages pages the whole ASID (or, for global entries, all of EL1&0's
	entries) is invalidated once instead.
*/
class VMSAv8TLBBatch {
public:
								explicit VMSAv8TLBBatch(int32& asid);

			bool				IsEmpty() const
									{ return fCount == 0 && !fAllUser
										&& !fAllGlobal; }

			void				Add(uint64_t pte, addr_t va);
			void				Complete();

private:
			void				_FlushPages();

	static	const int32			kBatchSize = 32;
	static	const int32			kMaxPages = 512;

			int32&				fASID;
			addr_t				fPages[kBatchSize];
									// page address, bit 0 set for a global
									// entry
			int32				fCount;
			int32				fTotal;
			bool				fAllUser;
			bool				fAllGlobal;
};


struct VMSAv8TranslationMap : public VMTranslationMap {
public:
	VMSAv8TranslationMap(
		bool kernel, phys_addr_t pageTable, int pageBits, int vaBits, int minBlockLevel);
	~VMSAv8TranslationMap();

	virtual	bool				Lock();
	virtual	void				Unlock();

	virtual	addr_t				MappedSize() const;
	virtual	size_t				MaxPagesNeededToMap(addr_t start,
									addr_t end) const;

	virtual	status_t			Map(addr_t virtualAddress,
									phys_addr_t physicalAddress,
									uint32 attributes, uint32 memoryType,
									vm_page_reservation* reservation);
	virtual	status_t			Unmap(addr_t start, addr_t end);

	virtual	status_t			UnmapPage(VMArea* area, addr_t address,
									bool updatePageQueue,
									bool deletingAddressSpace, uint32* _flags);
	virtual	void				UnmapPages(VMArea* area, addr_t base,
									size_t size, bool updatePageQueue,
									bool deletingAddressSpace);

	virtual	status_t			Query(addr_t virtualAddress,
									phys_addr_t* _physicalAddress,
									uint32* _flags);
	virtual	status_t			QueryInterrupt(addr_t virtualAddress,
									phys_addr_t* _physicalAddress,
									uint32* _flags);

	virtual	status_t			Protect(addr_t base, addr_t top,
									uint32 attributes, uint32 memoryType);

	virtual	status_t			ClearFlags(addr_t virtualAddress,
									uint32 flags);

	virtual	bool				ClearAccessedAndModified(
									VMArea* area, addr_t address,
									bool unmapIfUnaccessed,
									bool& _modified);
	virtual	bool				TestAndClearAccessed(VMArea* area,
									addr_t address, bool& _modified);

	virtual	size_t				LargePageSize() const;
	virtual	bool				CanMapLarge(addr_t virtualAddress);
	virtual	status_t			MapLarge(addr_t virtualAddress,
									phys_addr_t physicalAddress,
									uint32 attributes, uint32 memoryType,
									vm_page_reservation* reservation);

	virtual	void				Flush();

			void				FreeEmptyTables();

	static	void				InitFreeEmptyTables();
	static	bool				FreesEmptyTables()
									{ return sFreeEmptyTables; }

	enum HWFeature {
		// Can HW update Access and Dirty flags, respectively?
		HW_ACCESS = 0x1,
		HW_DIRTY = 0x2,

		// Can we use the CNP bit to indicate that ASIDs are consistent across cores?
		HW_COMMON_NOT_PRIVATE = 0x4
	};

	static uint32_t fHwFeature;
	static uint64_t fMair;

	static uint64_t GetMemoryAttr(uint32 attributes, uint32 memoryType, bool isKernel);
	static int CalcStartLevel(int vaBits, int pageBits);

	static void SwitchUserMap(VMSAv8TranslationMap *from, VMSAv8TranslationMap *to);

	uint64 UserTTBR0() const;

private:
	bool fIsKernel;
	phys_addr_t fPageTable;
	int fPageBits;
	int fVaBits;
	int fMinBlockLevel;
	int fInitialLevel;
	int fASID;
	int32 fRefcount;
		// CPUs using it; kAsidStealing while its ASID is taken away
	int32 fLargePageCount;
	vm_page_reservation fSplitReservation;
		// a page for every large page (level 2 block), to split it
	VMSAv8TLBBatch fPendingInvalidations;
		// of UnmapPage() calls that leave them to Flush() (UnmapArea()), under
		// fLock
	VMUserPageTables fTables;
		// not used for the kernel's map
	static bool sFreeEmptyTables;

private:
	static uint8_t MairIndex(uint8_t type);
	static uint64_t DeviceMemoryAttr(uint64_t attr, phys_addr_t pa);
	bool ValidateVa(addr_t va);
	uint64_t* TableFromPa(phys_addr_t pa);
	void FreeTable(phys_addr_t ptPa, uint64_t va, int level, vm_page_reservation* reservation);
	phys_addr_t GetOrMakeTable(phys_addr_t ptPa, int level, int index, addr_t va,
		vm_page_reservation* reservation);
	static vm_page* TableOf(const uint64_t* ptePtr);
	uint64_t* TableEntry(addr_t va, int level);
	void EntryRemoved(const uint64_t* ptePtr);
	template<typename UpdatePte>
	void ProcessRange(phys_addr_t ptPa, int level, addr_t va, size_t size,
		vm_page_reservation* reservation, UpdatePte &&updatePte);
	bool AttemptPteBreakBeforeMake(uint64_t* ptePtr, uint64_t oldPte, addr_t va);
	bool FlushVAIfAccessed(uint64_t pte, addr_t va);
	int AcquireASID();
	int CurrentASID() const;
	uint64_t* LargePageEntry(addr_t va, vm_page_reservation* reservation);
	uint64_t* BlockEntry(addr_t va);
	void SplitLargePages(addr_t start, addr_t end);
	void SplitLargePage(addr_t va, uint64_t* entry);
};


#endif
