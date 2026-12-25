/*
 * Copyright 2002-2009, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001-2002, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */
#ifndef _KERNEL_VM_VM_PAGE_H
#define _KERNEL_VM_VM_PAGE_H


#include <vm/vm.h>
#include <vm/vm_types.h>


struct kernel_args;

// Number of pages mapped anywhere, a statistic only: counted per CPU, so
// that mapping and unmapping does not write one global cache line (#97).
void vm_page_add_mapped_pages(int32 count);
int32 vm_page_mapped_pages_count();

// Whether cached pages are freed for new ones so fast that speculative
// reads would only evict pages before they are used (#98).
bool vm_page_cache_thrashing();


struct vm_page_reservation {
	uint32	count;

#if KDEBUG && defined(__cplusplus)
	vm_page_reservation() : count(0) {}
	~vm_page_reservation()
	{
		ASSERT(count == 0);
	}
#endif
};


#ifdef __cplusplus
extern "C" {
#endif

void vm_page_init_num_pages(struct kernel_args *args);
status_t vm_page_init(struct kernel_args *args);
status_t vm_page_init_post_area(struct kernel_args *args);
status_t vm_page_init_post_thread(struct kernel_args *args);

status_t vm_mark_page_inuse(page_num_t page);
status_t vm_mark_page_range_inuse(page_num_t startPage, page_num_t length);
void vm_page_free_etc(VMCache* cache, vm_page* page,
	vm_page_reservation* reservation);

void vm_page_set_state(struct vm_page *page, int state);
void vm_page_requeue(struct vm_page *page, bool tail, struct VMPageQueue** _queue);
void vm_page_mark_cached_page_used(struct vm_page *page);

// get some data about the number of pages in the system
page_num_t vm_page_num_pages(void);
page_num_t vm_page_num_free_pages(void);
page_num_t vm_page_num_unused_pages(void);
void vm_page_get_stats(system_info *info);
phys_addr_t vm_page_max_address();
phys_addr_t vm_page_min_address();

status_t vm_page_write_modified_page_range(struct VMCache *cache,
	uint32 firstPage, uint32 endPage, bool waitForBusyPages);
status_t vm_page_write_modified_pages(struct VMCache *cache,
	bool waitForBusyPages);
void vm_page_schedule_write_page(struct vm_page *page);
void vm_page_schedule_write_page_range(struct VMCache *cache,
	uint32 firstPage, uint32 endPage);

void vm_page_unreserve_pages(vm_page_reservation* reservation);
void vm_page_reserve_pages(vm_page_reservation* reservation, uint32 count,
	int priority);
bool vm_page_try_reserve_free_pages(vm_page_reservation* reservation,
	uint32 count, int priority);
	// for speculative allocations: only free pages beyond the page daemon's
	// target, never cached pages freed for it
bool vm_page_try_reserve_pages(vm_page_reservation* reservation, uint32 count,
	int priority);

struct vm_page *vm_page_allocate_page(vm_page_reservation* reservation,
	uint32 flags);
struct vm_page *vm_page_allocate_page_run(uint32 flags, page_num_t length,
	const physical_address_restrictions* restrictions, int priority);
struct vm_page *vm_page_at_index(int32 index);
struct vm_page *vm_lookup_page(page_num_t pageNumber);
bool vm_page_is_dummy(struct vm_page *page);
page_num_t vm_page_physical_page_number(const struct vm_page *page);
	// The same as vm_page::PhysicalPageNumber(), but out of line: for
	// add-ons built outside the tree, so that they do not depend on how the
	// number is found. They can test for it with
	// HAVE_VM_PAGE_PHYSICAL_PAGE_NUMBER.
#define HAVE_VM_PAGE_PHYSICAL_PAGE_NUMBER	1

#ifdef __cplusplus
}
#endif


static inline void
vm_page_free(struct VMCache *cache, struct vm_page *page)
{
	vm_page_free_etc(cache, page, NULL);
}


#endif	/* _KERNEL_VM_VM_PAGE_H */
