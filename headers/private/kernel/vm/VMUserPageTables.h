/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_VM_VM_USER_PAGE_TABLES_H
#define _KERNEL_VM_VM_USER_PAGE_TABLES_H


#include <debug.h>
#include <util/DoublyLinkedList.h>
#include <vm/vm_types.h>


/*!	Knows how many entries of a user address space's page tables are in use,
	and which tables have none left, so that a translation map can free those
	(#663).

	It covers two kinds of tables: the last level ones, called page tables
	here, and the ones above, called directories. What a table has in use is
	kept in its vm_page's \c cache_offset, as a page that holds a table is in
	no cache; for a page table also the first address it maps.

	A page table that becomes empty stays where it is, as it is often needed
	again at once, and is only put into a list. When that has become too long
	(TooManyEmpty()), the map takes tables from its head, the ones that have
	been empty the longest. So unmapping something usually costs no more than
	the counting, and the invalidation of all of the address space's
	translations, which freeing tables needs, is shared by many of them.

	Everything is protected by the translation map's lock.
*/
class VMUserPageTables {
public:
	typedef DoublyLinkedList<vm_page,
		DoublyLinkedListMemberGetLink<vm_page, &vm_page::queue_link> > PageList;

	static	const uint32		kMaxEmptyTables = 32;
	static	const uint32		kKeepEmptyTables = 8;

public:
								VMUserPageTables()
									: fEmptyCount(0) {}

	// for page tables and directories

	static	void				InitTable(vm_page* table, addr_t base,
									uint32 usedEntries);
	static	uint32				UsedEntries(const vm_page* table)
									{ return table->cache_offset & kCountMask; }

	// for page tables

	static	addr_t				Base(const vm_page* table)
									{ return table->cache_offset
										& ~(page_num_t)kFlagsMask; }

	inline	void				EntryAdded(vm_page* table);
	inline	void				EntriesRemoved(vm_page* table, uint32 count);

			bool				TooManyEmpty() const
									{ return fEmptyCount > kMaxEmptyTables; }
			vm_page*			RemoveEmptyToFree();
									// NULL when few enough are left

	// for directories

	static	inline void			DirectoryEntryAdded(vm_page* directory);
	static	inline bool			DirectoryEntryRemoved(vm_page* directory);
									// returns whether it is empty now

private:
	// The smallest table has 512 entries for 4 KiB each: the lower 21 bits of
	// its first address are zero.
	static	const uint32		kFlagsMask = (1 << 21) - 1;
	static	const uint32		kInEmptyList = 1 << 20;
	static	const uint32		kCountMask = kInEmptyList - 1;

			PageList			fEmptyTables;
			uint32				fEmptyCount;
};


/*static*/ inline void
VMUserPageTables::InitTable(vm_page* table, addr_t base, uint32 usedEntries)
{
	ASSERT((base & kFlagsMask) == 0);
	table->cache_offset = (page_num_t)base | usedEntries;
}


inline void
VMUserPageTables::EntryAdded(vm_page* table)
{
	if ((++table->cache_offset & kInEmptyList) != 0) {
		table->cache_offset &= ~(page_num_t)kInEmptyList;
		fEmptyTables.Remove(table);
		fEmptyCount--;
	}
}


inline void
VMUserPageTables::EntriesRemoved(vm_page* table, uint32 count)
{
	ASSERT_PRINT(UsedEntries(table) >= count, "page table %p: %#" B_PRIx64
		", removed: %" B_PRIu32, table, (uint64)table->cache_offset, count);

	table->cache_offset -= count;
	if (count != 0 && UsedEntries(table) == 0) {
		table->cache_offset |= kInEmptyList;
		fEmptyTables.Add(table);
		fEmptyCount++;
	}
}


inline vm_page*
VMUserPageTables::RemoveEmptyToFree()
{
	if (fEmptyCount <= kKeepEmptyTables)
		return NULL;

	fEmptyCount--;
	vm_page* table = fEmptyTables.RemoveHead();
	table->cache_offset &= ~(page_num_t)kInEmptyList;
	return table;
}


/*static*/ inline void
VMUserPageTables::DirectoryEntryAdded(vm_page* directory)
{
	directory->cache_offset++;
}


/*static*/ inline bool
VMUserPageTables::DirectoryEntryRemoved(vm_page* directory)
{
	ASSERT(UsedEntries(directory) > 0);
	return UsedEntries(directory) != 0
		&& (--directory->cache_offset & kCountMask) == 0;
}


#endif	// _KERNEL_VM_VM_USER_PAGE_TABLES_H
