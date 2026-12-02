/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef AGX_UAT_H
#define AGX_UAT_H


/*!	The GPU's MMU (UAT): ARM64 page tables with a 16 KiB granule and three
	levels for 39 bit addresses, which the GPU and its firmware coprocessor
	share. Each of 64 contexts has a lower half (TTBR0) and the kernel half
	(TTBR1), which all contexts share and which already holds the
	firmware's own mappings: the boot loader made it, the driver adds its
	range (0xffffffa000000000 to 0xffffffb000000000) to it.

	After pgtable.rs and mmu.rs of the Asahi Linux driver
	(github.com/AsahiLinux/linux commit 201be96df565, "GPL-2.0-only OR
	MIT", used under the MIT license; Copyright The Asahi Linux
	Contributors; the notice is in agx_fw_13_5.h) and m1n1's hw/uat.py
	(MIT). The kernel has 4 KiB pages: every table and every mapped page
	here is a physically contiguous, 16 KiB aligned 16 KiB unit, and
	anything else is refused.

	Neither the kernel nor the hardware is needed: the tables are reached
	through a UatMemory, which the host test (test/) gives a fake memory.
*/


#include <SupportDefs.h>


namespace agx {


#define AGX_UAT_PAGE_BITS	14
#define AGX_UAT_PAGE_SIZE	(1ULL << AGX_UAT_PAGE_BITS)
#define AGX_UAT_PAGE_MASK	(AGX_UAT_PAGE_SIZE - 1)
#define AGX_UAT_IAS			39
#define AGX_UAT_ENTRIES		2048	// a table page's entries
#define AGX_UAT_NUM_CONTEXTS	64

// the driver's part of the kernel half
#define AGX_IOVA_KERN_BASE	0xffffffa000000000ULL
#define AGX_IOVA_KERN_TOP	0xffffffb000000000ULL

// a page's permissions and memory type (pgtable.rs, Prot::as_pte())
#define AGX_PTE_AF				(1ULL << 10)
#define AGX_PTE_NON_GLOBAL		(1ULL << 11)
#define AGX_PTE_TYPE_TABLE		3ULL	// also "page" at the last level
#define AGX_PTE_AP_SHIFT		6
#define AGX_PTE_MEMATTR_SHIFT	2
#define AGX_PTE_HIGH_SHIFT		52
#define AGX_PTE_PROT_BITS		((3ULL << 6) | (7ULL << 2) | (0xfffULL << 52))

#define AGX_MEMATTR_CACHED		0
#define AGX_MEMATTR_DEVICE		1
#define AGX_MEMATTR_UNCACHED	2

#define AGX_AP_FW_GPU			0
#define AGX_AP_FW				1
#define AGX_AP_GPU				2

#define AGX_HIGH_PXN			(1ULL << 1)
#define AGX_HIGH_UXN			(1ULL << 2)
#define AGX_HIGH_GPU_ACCESS		(1ULL << 3)

static inline uint64
agx_prot(uint32 ap, uint32 uxn, uint32 pxn, uint32 memattr)
{
	return (uint64)ap << AGX_PTE_AP_SHIFT
		| (AGX_HIGH_GPU_ACCESS | (pxn ? AGX_HIGH_PXN : 0)
			| (uxn ? AGX_HIGH_UXN : 0)) << AGX_PTE_HIGH_SHIFT
		| (uint64)memattr << AGX_PTE_MEMATTR_SHIFT
		| AGX_PTE_AF;
}

// pgtable.rs, mod prot
#define AGX_PROT_FW_MMIO_RW \
	agx_prot(AGX_AP_FW, 1, 0, AGX_MEMATTR_DEVICE)
#define AGX_PROT_FW_MMIO_RO \
	agx_prot(AGX_AP_FW, 0, 0, AGX_MEMATTR_DEVICE)
#define AGX_PROT_FW_SHARED_RW \
	agx_prot(AGX_AP_FW, 1, 0, AGX_MEMATTR_UNCACHED)
#define AGX_PROT_FW_SHARED_RO \
	agx_prot(AGX_AP_FW, 0, 0, AGX_MEMATTR_UNCACHED)
#define AGX_PROT_FW_PRIV_RW \
	agx_prot(AGX_AP_FW, 1, 0, AGX_MEMATTR_CACHED)
#define AGX_PROT_GPU_FW_SHARED_RW \
	agx_prot(AGX_AP_FW_GPU, 1, 1, AGX_MEMATTR_UNCACHED)
#define AGX_PROT_GPU_FW_PRIV_RW \
	agx_prot(AGX_AP_FW_GPU, 1, 1, AGX_MEMATTR_CACHED)
#define AGX_PROT_GPU_RO_FW_PRIV_RW \
	agx_prot(AGX_AP_FW, 1, 1, AGX_MEMATTR_CACHED)
#define AGX_PROT_GPU_SHARED_RW \
	agx_prot(AGX_AP_GPU, 1, 0, AGX_MEMATTR_UNCACHED)
#define AGX_PROT_GPU_SHARED_RO \
	agx_prot(AGX_AP_GPU, 0, 0, AGX_MEMATTR_UNCACHED)
#define AGX_PROT_GPU_SHARED_WO \
	agx_prot(AGX_AP_GPU, 0, 1, AGX_MEMATTR_UNCACHED)

// TTBR values in the TTB slots (mmu.rs)
#define AGX_TTBR_VALID			1ULL
#define AGX_TTBR_ASID_SHIFT		48


/*!	Where the tables are: the CPU's view of a table page, and new ones. */
class UatMemory {
public:
	virtual						~UatMemory() {}

	//!	The CPU's address of the 16 KiB table page at \a physical.
	virtual	uint64*				TablePage(phys_addr_t physical) = 0;

	//!	A new, zeroed table page.
	virtual	status_t			AllocateTable(phys_addr_t* _physical) = 0;
	virtual	void				FreeTable(phys_addr_t physical) = 0;

	/*!	Whether the table page at \a physical came from AllocateTable()
		(the boot loader's and the firmware's are never freed).
	*/
	virtual	bool				OwnsTable(phys_addr_t physical) = 0;

	//!	Orders the table writes before the GPU or firmware walks them.
	virtual	void				Barrier() {}
};


class UatPageTable {
public:
	/*!	The tables below \a ttb (a top level page). \a owned: the TTB is
		this object's (a lower half: non-global pages, the TTB freed with
		it); otherwise it is the boot loader's kernel half.
	*/
								UatPageTable(UatMemory& memory,
									phys_addr_t ttb, bool owned,
									uint64 vaStart, uint64 vaEnd,
									uint32 outputBits);
								~UatPageTable();

			phys_addr_t			TTB() const { return fTTB; }

	/*!	Maps [\a iova, \a iova + \a size) to physical memory from
		\a physical on, with \a prot (AGX_PROT_*). Everything 16 KiB
		aligned, in the table's range, and not mapped yet; else nothing is
		changed.
	*/
			status_t			Map(uint64 iova, phys_addr_t physical,
									uint64 size, uint64 prot);
			status_t			Unmap(uint64 iova, uint64 size);
			status_t			Reprotect(uint64 iova, uint64 size,
									uint64 prot);

	//!	The last level entry of \a iova (0 if there is none).
			uint64				Lookup(uint64 iova) const;

	//!	How many table pages this object allocated (and has not freed).
			uint32				AllocatedTables() const
									{ return fAllocatedTables; }

	/*!	Frees the tables below the range that hold no mapping any more
		(the last level and, when empty, the middle one).
	*/
			void				FreeEmptyTables();

	//!	The entry's physical address bits.
	static	uint64				OutputAddress(uint64 pte, uint32 outputBits);

private:
			bool				_CheckRange(uint64 iova, uint64 size) const;
			uint64*				_LeafTable(uint64 iova, bool allocate);
	static	uint32				_Index(uint64 iova, uint32 level);

			UatMemory&			fMemory;
			phys_addr_t			fTTB;
			bool				fOwned;
			uint64				fVAStart;
			uint64				fVAEnd;
			uint64				fOutputMask;
			uint32				fAllocatedTables;
};


}	// namespace agx


#endif	// AGX_UAT_H
