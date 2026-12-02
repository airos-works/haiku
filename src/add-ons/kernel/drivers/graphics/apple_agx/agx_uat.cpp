/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The UAT's page tables (agx_uat.h). The walk is pgtable.rs' with_pages()
 * of the Asahi Linux driver (github.com/AsahiLinux/linux commit
 * 201be96df565, "GPL-2.0-only OR MIT", used under the MIT license;
 * Copyright The Asahi Linux Contributors; the notice is in agx_fw_13_5.h).
 */


#include "agx_uat.h"


namespace agx {


static const uint64 kIASMask = (1ULL << AGX_UAT_IAS) - 1;


UatPageTable::UatPageTable(UatMemory& memory, phys_addr_t ttb, bool owned,
	uint64 vaStart, uint64 vaEnd, uint32 outputBits)
	:
	fMemory(memory),
	fTTB(ttb),
	fOwned(owned),
	fVAStart(vaStart),
	fVAEnd(vaEnd),
	fOutputMask(((1ULL << outputBits) - 1) & ~AGX_UAT_PAGE_MASK),
	fAllocatedTables(0)
{
}


UatPageTable::~UatPageTable()
{
	FreeEmptyTables();
	if (fOwned)
		fMemory.FreeTable(fTTB);
}


/*static*/ uint64
UatPageTable::OutputAddress(uint64 pte, uint32 outputBits)
{
	return pte & ((1ULL << outputBits) - 1) & ~AGX_UAT_PAGE_MASK;
}


/*static*/ uint32
UatPageTable::_Index(uint64 iova, uint32 level)
{
	// level 2: the top (8 entries for 39 bits), 1: the middle, 0: the pages
	return (uint32)(((iova & kIASMask) >> (AGX_UAT_PAGE_BITS + 11 * level))
		& (AGX_UAT_ENTRIES - 1));
}


bool
UatPageTable::_CheckRange(uint64 iova, uint64 size) const
{
	if (size == 0 || ((iova | size) & AGX_UAT_PAGE_MASK) != 0)
		return false;
	if (iova < fVAStart || iova + size < iova
		|| (fVAEnd != 0 && iova + size > fVAEnd))
		return false;
	return true;
}


uint64*
UatPageTable::_LeafTable(uint64 iova, bool allocate)
{
	phys_addr_t table = fTTB;
	for (int level = 2; level > 0; level--) {
		uint64* entries = fMemory.TablePage(table);
		if (entries == NULL)
			return NULL;
		uint64& entry = entries[_Index(iova, level)];
		if (entry == 0) {
			if (!allocate)
				return NULL;
			phys_addr_t newTable;
			if (fMemory.AllocateTable(&newTable) != B_OK)
				return NULL;
			fAllocatedTables++;
			fMemory.Barrier();
			entry = newTable | AGX_PTE_TYPE_TABLE;
		} else if ((entry & 3) != AGX_PTE_TYPE_TABLE) {
			// a block or something the firmware put there: not ours
			return NULL;
		}
		table = entry & fOutputMask;
	}
	return fMemory.TablePage(table);
}


status_t
UatPageTable::Map(uint64 iova, phys_addr_t physical, uint64 size,
	uint64 prot)
{
	if (!_CheckRange(iova, size) || (physical & AGX_UAT_PAGE_MASK) != 0
		|| ((physical + size - 1) & ~fOutputMask & ~AGX_UAT_PAGE_MASK) != 0)
		return B_BAD_VALUE;

	// nothing may be mapped there yet: checked first, so that a refusal
	// leaves everything as it was (tables may have been added)
	for (uint64 offset = 0; offset < size; offset += AGX_UAT_PAGE_SIZE) {
		if (Lookup(iova + offset) != 0)
			return B_BUSY;
	}

	uint64 bits = AGX_PTE_TYPE_TABLE | (fOwned ? AGX_PTE_NON_GLOBAL : 0);
	for (uint64 offset = 0; offset < size; offset += AGX_UAT_PAGE_SIZE) {
		uint64* leaf = _LeafTable(iova + offset, true);
		if (leaf == NULL) {
			Unmap(iova, offset);
			return B_NO_MEMORY;
		}
		leaf[_Index(iova + offset, 0)] = (physical + offset) | prot | bits;
	}
	fMemory.Barrier();
	return B_OK;
}


status_t
UatPageTable::Unmap(uint64 iova, uint64 size)
{
	if (size == 0)
		return B_OK;
	if (!_CheckRange(iova, size))
		return B_BAD_VALUE;
	for (uint64 offset = 0; offset < size; offset += AGX_UAT_PAGE_SIZE) {
		uint64* leaf = _LeafTable(iova + offset, false);
		if (leaf != NULL)
			leaf[_Index(iova + offset, 0)] = 0;
	}
	fMemory.Barrier();
	return B_OK;
}


status_t
UatPageTable::Reprotect(uint64 iova, uint64 size, uint64 prot)
{
	if (!_CheckRange(iova, size))
		return B_BAD_VALUE;
	for (uint64 offset = 0; offset < size; offset += AGX_UAT_PAGE_SIZE) {
		uint64* leaf = _LeafTable(iova + offset, false);
		uint64* entry = leaf != NULL ? &leaf[_Index(iova + offset, 0)] : NULL;
		if (entry == NULL || (*entry & 3) != AGX_PTE_TYPE_TABLE)
			return B_ENTRY_NOT_FOUND;
	}
	for (uint64 offset = 0; offset < size; offset += AGX_UAT_PAGE_SIZE) {
		uint64* entry = &_LeafTable(iova + offset, false)[
			_Index(iova + offset, 0)];
		*entry = (*entry & ~AGX_PTE_PROT_BITS) | prot;
	}
	fMemory.Barrier();
	return B_OK;
}


uint64
UatPageTable::Lookup(uint64 iova) const
{
	uint64* leaf = const_cast<UatPageTable*>(this)->_LeafTable(iova, false);
	return leaf != NULL ? leaf[_Index(iova, 0)] : 0;
}


void
UatPageTable::FreeEmptyTables()
{
	// Only below our range of the top table: the kernel half's other
	// entries are the firmware's.
	uint64* top = fMemory.TablePage(fTTB);
	if (top == NULL)
		return;
	// a lower half of our own is ours from address 0 (its first page is
	// only kept free of mappings); the kernel half only in our range
	uint64 start = fOwned ? 0 : fVAStart;
	uint64 end = fVAEnd != 0 ? fVAEnd : (1ULL << AGX_UAT_IAS);
	const uint64 topSpan = 1ULL << (AGX_UAT_PAGE_BITS + 22);
	const uint64 midSpan = 1ULL << (AGX_UAT_PAGE_BITS + 11);
	for (uint64 va = start & ~(topSpan - 1); va < end && va >= (start
			& ~(topSpan - 1)); va += topSpan) {
		uint64& topEntry = top[_Index(va, 2)];
		if ((topEntry & 3) != AGX_PTE_TYPE_TABLE)
			continue;
		phys_addr_t midTable = topEntry & fOutputMask;
		uint64* mid = fMemory.TablePage(midTable);
		if (mid == NULL)
			continue;
		bool midEmpty = true;
		for (uint32 i = 0; i < AGX_UAT_ENTRIES; i++) {
			uint64 vaMid = va + i * midSpan;
			if (mid[i] == 0)
				continue;
			if (vaMid < start || vaMid >= end
				|| (mid[i] & 3) != AGX_PTE_TYPE_TABLE) {
				midEmpty = false;
				continue;
			}
			phys_addr_t leafTable = mid[i] & fOutputMask;
			uint64* leaf = fMemory.TablePage(leafTable);
			bool leafEmpty = leaf != NULL;
			for (uint32 j = 0; leaf != NULL && j < AGX_UAT_ENTRIES; j++) {
				if (leaf[j] != 0) {
					leafEmpty = false;
					break;
				}
			}
			if (!leafEmpty || !fMemory.OwnsTable(leafTable)) {
				midEmpty = false;
				continue;
			}
			mid[i] = 0;
			fMemory.Barrier();
			fMemory.FreeTable(leafTable);
			fAllocatedTables--;
		}
		if (midEmpty && va >= start && va + topSpan <= end
			&& fMemory.OwnsTable(midTable)) {
			topEntry = 0;
			fMemory.Barrier();
			fMemory.FreeTable(midTable);
			fAllocatedTables--;
		}
	}
}


}	// namespace agx
