/*
 * Copyright 2009-2010, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Copyright 2002-2009, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001-2002, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */
#ifndef _KERNEL_VM_VM_TYPES_H
#define _KERNEL_VM_VM_TYPES_H


#include <new>

#include <AllocationTracking.h>
#include <arch/vm_types.h>
#include <condition_variable.h>
#include <kernel.h>
#include <lock.h>
#include <util/DoublyLinkedList.h>
#include <util/DoublyLinkedQueue.h>
#include <util/SplayTree.h>

#include <sys/uio.h>

#include "kernel_debug_config.h"


#define VM_PAGE_ALLOCATION_TRACKING_AVAILABLE \
	(VM_PAGE_ALLOCATION_TRACKING && PAGE_ALLOCATION_TRACING != 0 \
		&& PAGE_ALLOCATION_TRACING_STACK_TRACE > 0)


class AsyncIOCallback;
struct vm_page;
struct vm_page_mapping;
struct VMCache;
struct VMCacheRef;
typedef DoublyLinkedListLink<vm_page_mapping> vm_page_mapping_link;


struct virtual_address_restrictions {
	void*	address;
				// base or exact address, depending on address_specification
	uint32	address_specification;
				// address specification as passed to create_area()
	size_t	alignment;
				// address alignment; overridden when
				// address_specification == B_ANY_KERNEL_BLOCK_ADDRESS
};

struct physical_address_restrictions {
	phys_addr_t	low_address;
					// lowest acceptable address
	phys_addr_t	high_address;
					// lowest no longer acceptable address; for ranges: the
					// highest acceptable non-inclusive end address
	phys_size_t	alignment;
					// address alignment
	phys_size_t	boundary;
					// multiples of which may not be crossed by the address
					// range
};


typedef struct vm_page_mapping {
	vm_page_mapping_link page_link;
	vm_page_mapping_link area_link;
	struct vm_page *page;
	struct VMArea *area;
} vm_page_mapping;

class DoublyLinkedPageLink {
	public:
		inline vm_page_mapping_link *operator()(vm_page_mapping *element) const
		{
			return &element->page_link;
		}

		inline const vm_page_mapping_link *operator()(
			const vm_page_mapping *element) const
		{
			return &element->page_link;
		}
};

class DoublyLinkedAreaLink {
	public:
		inline vm_page_mapping_link *operator()(vm_page_mapping *element) const
		{
			return &element->area_link;
		}

		inline const vm_page_mapping_link *operator()(
			const vm_page_mapping *element) const
		{
			return &element->area_link;
		}
};

typedef class DoublyLinkedQueue<vm_page_mapping, DoublyLinkedPageLink>
	vm_page_mappings;
typedef class DoublyLinkedQueue<vm_page_mapping, DoublyLinkedAreaLink>
	VMAreaMappings;

typedef phys_addr_t page_num_t;


struct VMCacheRef {
			VMCache*			cache;

								VMCacheRef(VMCache* cache);
};


/*!	A link from one page descriptor to another in 32 bits, where a pointer
	takes 64: the linked page's index in the page array plus one, or 0 for
	none. It converts from and to vm_page*, so code that sets or follows the
	link reads as it would with a pointer. Only descriptors in the page array
	can be linked; vm_page_init() makes sure that the indices fit (2^32 pages
	are 16 TiB of physical address range).
*/
class VMPageLink {
public:
	inline						VMPageLink();

	inline						operator vm_page*() const;
	inline	VMPageLink&			operator=(vm_page* page);
	inline	bool				operator==(const vm_page* page) const;
	inline	bool				operator!=(const vm_page* page) const;

private:
	static	inline uint32		_Index(const vm_page* page);

private:
			uint32				fIndex;
};


// Pages link each other in the page queues (DoublyLinkedList) and in their
// cache's tree (SplayTree) through VMPageLinks; the list and tree templates
// handle them as they would pointers. (VMCache's RemovedPagesQueue reads
// cache_link as a DoublyLinkedListLink: both are two VMPageLinks.)

template<>
class DoublyLinkedListLink<vm_page> {
public:
	VMPageLink	next;
	VMPageLink	previous;
};

template<>
struct SplayTreeLink<vm_page> {
	VMPageLink	left;
	VMPageLink	right;
};


struct vm_page {
	// The physical page number is not stored: it is the page's place in the
	// page array (PhysicalPageNumber()).

	DoublyLinkedListLink<vm_page> queue_link;

private:
	VMCacheRef*				cache_ref;
public:
	page_num_t				cache_offset;
								// in page size units
								// TODO: Only 32 bit on 32 bit platforms!
								// Introduce a new 64 bit type page_off_t!

	SplayTreeLink<vm_page>	cache_link;

	vm_page_mappings		mappings;

#if DEBUG_PAGE_QUEUE
	void*					queue;
#endif

#if DEBUG_PAGE_ACCESS
	int32					accessing_thread;
#endif

#if VM_PAGE_ALLOCATION_TRACKING_AVAILABLE
	AllocationTrackingInfo	allocation_tracking_info;
#endif

private:
	uint8					state : 3;
public:
	bool					busy : 1;
	bool					busy_io : 1;
	bool					accessed : 1;
	bool					modified : 1;
	uint8					_unused : 1;

	uint8					usage_count;

	inline vm_page();

	inline page_num_t PhysicalPageNumber() const;

	VMCacheRef* CacheRef() const			{ return cache_ref; }
	void SetCacheRef(VMCacheRef* cacheRef)	{ this->cache_ref = cacheRef; }

	VMCache* Cache() const
		{ return cache_ref != NULL ? cache_ref->cache : NULL; }

	bool IsMapped() const
		{ return fWiredCount > 0 || !mappings.IsEmpty(); }

	uint8 State() const				{ return state; }
	void InitState(uint8 newState);
	void SetState(uint8 newState);

	inline uint16 WiredCount() const	{ return fWiredCount; }
	inline void IncrementWiredCount();
	inline void DecrementWiredCount();
		// both implemented in VMCache.h to avoid inclusion here

private:
	uint16					fWiredCount;

public:
	VMPageLink				cache_next;
		// the next page of the cache (VMCachePagesTree); it goes beside the
		// four bytes above, where the struct had padding
};


enum {
	PAGE_STATE_ACTIVE = 0,
	PAGE_STATE_INACTIVE,
	PAGE_STATE_MODIFIED,
	PAGE_STATE_CACHED,
	PAGE_STATE_FREE,
	PAGE_STATE_CLEAR,
	PAGE_STATE_WIRED,
	PAGE_STATE_UNUSED,

	PAGE_STATE_COUNT,

	PAGE_STATE_FIRST_UNQUEUED = PAGE_STATE_WIRED
};


#define VM_PAGE_ALLOC_STATE	0x00000007
#define VM_PAGE_ALLOC_CLEAR	0x00000010
#define VM_PAGE_ALLOC_BUSY	0x00000020
#define VM_PAGE_ALLOC_DONT_WAIT	0x00000040
	// page runs: fail instead of waiting for pages; free pages only


extern "C" bool vm_page_is_dummy(struct vm_page *page);

extern vm_page* gPageArrayOrigin;
	// Where the page array would start if it began at physical page 0, so
	// that a page's number is its distance from here. Set up by
	// vm_page_init(); never dereferenced.
extern vm_page* gPageLinkBase;
	// One descriptor before the page array: a VMPageLink is the linked
	// page's distance from here, so that 0 can stand for none. Set up by
	// vm_page_init(); never dereferenced.


inline
VMPageLink::VMPageLink()
	:
	fIndex(0)
{
}


inline
VMPageLink::operator vm_page*() const
{
	return fIndex != 0 ? gPageLinkBase + fIndex : NULL;
}


inline VMPageLink&
VMPageLink::operator=(vm_page* page)
{
	fIndex = _Index(page);
	return *this;
}


inline bool
VMPageLink::operator==(const vm_page* page) const
{
	return fIndex == _Index(page);
}


inline bool
VMPageLink::operator!=(const vm_page* page) const
{
	return fIndex != _Index(page);
}


/*static*/ inline uint32
VMPageLink::_Index(const vm_page* page)
{
	// a constant NULL folds to 0
	if (page == NULL)
		return 0;

	ASSERT_PRINT(page > gPageLinkBase
			&& (page_num_t)(page - gPageLinkBase) <= 0xffffffff,
		"page %p cannot be linked", page);
	return page - gPageLinkBase;
}


/*!	Only for pages in the page array: the queue markers after them (see
	vm_page_is_dummy()) have no physical page.
*/
inline page_num_t
vm_page::PhysicalPageNumber() const
{
	ASSERT_PRINT(!vm_page_is_dummy(const_cast<vm_page*>(this)),
		"page %p is not in the page array", this);
	return this - gPageArrayOrigin;
}


inline
vm_page::vm_page()
{
	new(&mappings) vm_page_mappings();
	SetCacheRef(NULL);

	InitState(PAGE_STATE_FREE);
	busy = busy_io = false;
	accessed = modified = false;
	_unused = 0;
	usage_count = 0;

	fWiredCount = 0;

#if DEBUG_PAGE_QUEUE
	queue = NULL;
#endif
#if DEBUG_PAGE_ACCESS
	accessing_thread = -1;
#endif
}


#if DEBUG_PAGE_ACCESS && __GNUC__ != 2
#	include <thread.h>

/*!	For the messages below: markers take part in the access checks, too, but
	have no physical page. */
static inline phys_addr_t
vm_page_debug_physical_address(vm_page* page)
{
	if (vm_page_is_dummy(page))
		return 0;
	return (phys_addr_t)page->PhysicalPageNumber() * B_PAGE_SIZE;
}

static inline void
vm_page_debug_access_start(vm_page* page)
{
	thread_id threadID = thread_get_current_thread_id();
	thread_id previousThread = atomic_test_and_set(&page->accessing_thread,
		threadID, -1);
	if (previousThread != -1) {
		panic("Invalid concurrent access to page 0x%" B_PRIXPHYSADDR " (start), currently "
			"accessed by: %" B_PRId32 "@! page -m %p; sc %" B_PRId32 "; cache _cache",
			vm_page_debug_physical_address(page), previousThread, page, previousThread);
	}
}


static inline void
vm_page_debug_access_end(vm_page* page)
{
	thread_id threadID = thread_get_current_thread_id();
	thread_id previousThread = atomic_test_and_set(&page->accessing_thread, -1,
		threadID);
	if (previousThread != threadID) {
		panic("Invalid concurrent access to page 0x%" B_PRIXPHYSADDR " (end) by "
			"current thread, current accessor is: %" B_PRId32 "@! page -m %p; "
			"sc %" B_PRId32 "; cache _cache", vm_page_debug_physical_address(page),
			previousThread, page, previousThread);
	}
}


static inline void
vm_page_debug_access_check(vm_page* page)
{
	thread_id thread = page->accessing_thread;
	if (thread != thread_get_current_thread_id()) {
		panic("Invalid concurrent access to page 0x%" B_PRIXPHYSADDR " (check), currently "
			"accessed by: %" B_PRId32 "@! page -m %p; sc %" B_PRId32 "; cache _cache",
			vm_page_debug_physical_address(page), thread, page, thread);
	}
}


static inline void
vm_page_debug_access_transfer(vm_page* page, thread_id expectedPreviousThread)
{
	thread_id threadID = thread_get_current_thread_id();
	thread_id previousThread = atomic_test_and_set(&page->accessing_thread,
		threadID, expectedPreviousThread);
	if (previousThread != expectedPreviousThread) {
		panic("Invalid access transfer for page %p, currently accessed by: "
			"%" B_PRId32 ", expected: %" B_PRId32, page, previousThread,
			expectedPreviousThread);
	}
}

#	define DEBUG_PAGE_ACCESS_START(page)	vm_page_debug_access_start(page)
#	define DEBUG_PAGE_ACCESS_END(page)		vm_page_debug_access_end(page)
#	define DEBUG_PAGE_ACCESS_CHECK(page)	vm_page_debug_access_check(page)
#	define DEBUG_PAGE_ACCESS_TRANSFER(page, thread)	\
		vm_page_debug_access_transfer(page, thread)
#else
#	define DEBUG_PAGE_ACCESS_START(page)			do {} while (false)
#	define DEBUG_PAGE_ACCESS_END(page)				do {} while (false)
#	define DEBUG_PAGE_ACCESS_CHECK(page)			do {} while (false)
#	define DEBUG_PAGE_ACCESS_TRANSFER(page, thread)	do {} while (false)
#endif


#endif	// _KERNEL_VM_VM_TYPES_H
