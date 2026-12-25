/*
 * Copyright 2008-2009, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Copyright 2003-2007, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001-2002, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */
#ifndef _KERNEL_VM_VM_CACHE_H
#define _KERNEL_VM_VM_CACHE_H


#include <debug.h>
#include <kernel.h>
#include <util/DoublyLinkedList.h>
#include <vm/vm.h>
#include <vm/vm_types.h>
#include <vm/VMArea.h>
#include <vm/VMModifiedRanges.h>

#include "kernel_debug_config.h"


struct kernel_args;
struct ObjectCache;
class ModifiedPageQueue;


enum {
	CACHE_TYPE_OTHER = 0,
		// a file system's own: the only place the data of a file is in
	CACHE_TYPE_RAM = 1,
	CACHE_TYPE_VNODE,
	CACHE_TYPE_DEVICE,
	CACHE_TYPE_NULL
};

enum {
	PAGE_EVENT_NOT_BUSY	= 0x01		// page not busy anymore
};


extern ObjectCache* gCacheRefObjectCache;
extern ObjectCache* gAnonymousCacheObjectCache;
extern ObjectCache* gAnonymousNoSwapCacheObjectCache;
extern ObjectCache* gVnodeCacheObjectCache;
extern ObjectCache* gDeviceCacheObjectCache;
extern ObjectCache* gNullCacheObjectCache;


struct VMCachePagesTreeDefinition {
	typedef page_num_t KeyType;
	typedef	vm_page NodeType;

	static page_num_t GetKey(const NodeType* node)
	{
		return node->cache_offset;
	}

	static SplayTreeLink<NodeType>* GetLink(NodeType* node)
	{
		return &node->cache_link;
	}

	static int Compare(page_num_t key, const NodeType* node)
	{
		return key == node->cache_offset ? 0
			: (key < node->cache_offset ? -1 : 1);
	}

	static VMPageLink* GetListLink(NodeType* node)
	{
		return &node->cache_next;
	}
};

typedef IteratableSplayTree<VMCachePagesTreeDefinition> VMCachePagesTree;


struct VMCache : public DoublyLinkedListLinkImpl<VMCache> {
public:
	typedef DoublyLinkedList<VMCache> ConsumerList;

public:
								VMCache();
	virtual						~VMCache();

			status_t			Init(const char* name, uint32 cacheType,
									uint32 allocationFlags);

	virtual	void				Delete();

	inline	bool				Lock();
	inline	bool				TryLock();
	inline	bool				SwitchLock(mutex* from);
	inline	bool				SwitchFromReadLock(rw_lock* from);
			void				Unlock(bool consumerLocked = false);
	inline	void				AssertLocked();

	inline	void				AcquireRefLocked();
	inline	void				AcquireRef();
	inline	void				ReleaseRefLocked();
	inline	void				ReleaseRef();
	inline	void				ReleaseRefAndUnlock(
									bool consumerLocked = false);
			int32				RefCount() const
									{ return fRefCount; }

			void*				UserData()	{ return fUserData; }
			void				SetUserData(void* data)	{ fUserData = data; }
									// Settable by the lock owner and valid as
									// long as the lock is owned.

	inline	VMCacheRef*			CacheRef() const	{ return fCacheRef; }

			void				WaitForPageEvents(vm_page* page, uint32 events,
									bool relock);
			void				NotifyPageEvents(vm_page* page, uint32 events)
									{ if (fPageEventWaiters != NULL)
										_NotifyPageEvents(page, events); }
	inline	void				MarkPageUnbusy(vm_page* page);
			void				FreeRemovedPage(vm_page* page);
			bool				HasRemovedPages() const
									{ return !fRemovedBusyPages.IsEmpty(); }
			void				WaitForRemovedPages(page_num_t firstPage,
									page_num_t endPage);

			vm_page*			LookupPage(off_t offset);
			void				InsertPage(vm_page* page, off_t offset);
			void				RemovePage(vm_page* page);
			void				MovePage(vm_page* page, off_t offset);
			void				MovePage(vm_page* page);
			void				MoveAllPages(VMCache* fromCache);

	inline	page_num_t			WiredPagesCount() const;
	inline	void				IncrementWiredPagesCount();
	inline	void				DecrementWiredPagesCount();

	virtual	int32				GuardSize()	{ return 0; }

			void				AddConsumer(VMCache* consumer);

			void				InsertAreaLocked(VMArea* area);
			void				RemoveArea(VMArea* area);
			void				TakeAreasFrom(VMCache* fromCache);
			uint32				CountWritableAreas(VMArea* ignoreArea) const;

	virtual	status_t			Resize(off_t newSize, int priority);
	virtual	status_t			Rebase(off_t newBase, int priority);
	virtual	status_t			Adopt(VMCache* source, off_t offset, off_t size,
									off_t newOffset);

	virtual	ssize_t				Discard(off_t offset, off_t size);

			status_t			FlushAndRemoveAllPages();

			status_t			SetMinimalCommitment(off_t commitment,
									int priority);
	virtual	off_t				Commitment() const;
	virtual	bool				CanOvercommit();
	virtual	status_t			Commit(off_t size, int priority);
	virtual	void				TakeCommitmentFrom(VMCache* from, off_t commitment);

	// backing store operations
	virtual	bool				StoreHasPage(off_t offset);
	virtual	status_t			Read(off_t offset, const generic_io_vec *vecs,
									size_t count, uint32 flags,
									generic_size_t *_numBytes);
	virtual	status_t			Write(off_t offset, const generic_io_vec *vecs,
									size_t count, uint32 flags,
									generic_size_t *_numBytes);
	virtual	status_t			WriteAsync(off_t offset,
									const generic_io_vec* vecs, size_t count,
									generic_size_t numBytes, uint32 flags,
									AsyncIOCallback* callback);
	virtual	bool				CanWritePage(off_t offset);
	virtual	ModifiedPageQueue*	ModifiedQueue();
			status_t			WriteModified(
									bool waitForBusyPages = true);

	// where modified pages are, see VMModifiedRanges
	inline	void				PageModified(vm_page* page);
	inline	void				MayBeMappedWritable();
	inline	bool				MayHaveModifiedPages() const;
	inline	VMModifiedRanges*	ModifiedRanges() const
									{ return fModifiedRanges; }
	inline	bool				MappingsMayBeModified() const
									{ return fMappingsMayBeModified; }
			void				CheckMappingsMayBeModified();

	virtual	int32				MaxPagesPerWrite() const
									{ return -1; } // no restriction
	virtual	int32				MaxPagesPerAsyncWrite() const
									{ return -1; } // no restriction

	virtual	status_t			Fault(struct VMAddressSpace *aspace,
									off_t offset);

	inline	uint64				FaultCount() const
									{ return fFaultCount; }
	inline	void				IncrementFaultCount()
									{ fFaultCount++; }

	inline	uint64				CopiedPagesCount() const
									{ return fCopiedPagesCount; }
	inline	void				IncrementCopiedPagesCount()
									{ fCopiedPagesCount++; }

	virtual	void				Merge(VMCache* source);

	virtual	status_t			AcquireUnreferencedStoreRef();
	virtual	void				AcquireStoreRef();
	virtual	void				ReleaseStoreRef();

	virtual	bool				DebugStoreHasPage(off_t offset);
			vm_page*			DebugLookupPage(off_t offset);

	virtual	void				Dump(bool showPages) const;

protected:
	virtual	void				DeleteObject() = 0;

			bool				_HasRemovedBusyPage(page_num_t pageIndex);

public:
	// After the other virtuals: add-ons built before it call those.
	virtual	status_t			CommitPages(page_num_t count, int priority);
	virtual	void				RemovedPageFreed(page_num_t pageIndex);

			VMArea::CacheList	areas;
			ConsumerList		consumers;
				// list of caches that use this cache as a source
			VMCachePagesTree	pages;
			VMCache*			source;
			off_t				virtual_base;
			off_t				virtual_end;
			off_t				source_end;
				// Exclusive upper bound on offsets inherited from source.
				// Shrinking an area hides the old tail even after regrowth.
			uint32				page_count;
			uint32				temporary : 1;
			uint32				type : 6;
			uint32				read_around_pages : 9;
				// size of the last read-around of a page fault (#98)
			uint32				read_around_failed : 1;
				// a read-around failed: faults read single pages
			uint32				takes_source_pages : 1;
				// A write fault takes the page from the source instead of
				// copying it. The cache has to be the source's only consumer.
				// Unlike the areas of a private mapping, those of a shared
				// one would go on showing the old page otherwise.
			off_t				read_around_next;
				// a fault here continues that read-around sequentially

#if DEBUG_CACHE_LIST
			VMCache*			debug_previous;
			VMCache*			debug_next;
#endif

private:
			struct PageEventWaiter;
			friend struct VMCacheRef;

private:
			void				_NotifyPageEvents(vm_page* page, uint32 events);

	inline	bool				_IsMergeable() const;

			void				_MergeWithOnlyConsumer();
			void				_RemoveConsumer(VMCache* consumer);

			bool				_FreePageRange(VMCachePagesTree::Iterator it,
									page_num_t* toPage, page_num_t* freedPages);

private:
	typedef DoublyLinkedQueue<vm_page, DoublyLinkedListCLink<vm_page,
		SplayTreeLink<vm_page>, &vm_page::cache_link> > RemovedPagesQueue;

private:
			int32				fRefCount;
			mutex				fLock;
			PageEventWaiter*	fPageEventWaiters;
			void*				fUserData;
			VMCacheRef*			fCacheRef;
			RemovedPagesQueue	fRemovedBusyPages;

			page_num_t			fWiredPagesCount;
			uint64				fFaultCount;
			uint64				fCopiedPagesCount;

protected:
	// (at the end: add-ons know the fields before)
			VMModifiedRanges*	fModifiedRanges;
				// NULL: the cache does not keep track of its modified pages
private:
			bool				fMappingsMayBeModified;
				// pages are, or were, mapped writable: the mappings know
				// about changes that fModifiedRanges doesn't
};


#if DEBUG_CACHE_LIST
extern VMCache* gDebugCacheList;
#endif


class VMCacheFactory {
public:
	static	status_t		CreateAnonymousCache(VMCache*& cache,
								bool canOvercommit, int32 numPrecommittedPages,
								int32 numGuardPages, bool swappable,
								int priority);
	static	status_t		CreateVnodeCache(VMCache*& cache,
								struct vnode* vnode, ModifiedPageQueue* queue);
	static	status_t		CreateDeviceCache(VMCache*& cache,
								addr_t baseAddress);
	static	status_t		CreateNullCache(int priority, VMCache*& cache);
};



bool
VMCache::Lock()
{
	return mutex_lock(&fLock) == B_OK;
}


bool
VMCache::TryLock()
{
	return mutex_trylock(&fLock) == B_OK;
}


bool
VMCache::SwitchLock(mutex* from)
{
	return mutex_switch_lock(from, &fLock) == B_OK;
}


bool
VMCache::SwitchFromReadLock(rw_lock* from)
{
	return mutex_switch_from_read_lock(from, &fLock) == B_OK;
}


void
VMCache::AssertLocked()
{
	ASSERT_LOCKED_MUTEX(&fLock);
}


void
VMCache::AcquireRefLocked()
{
	ASSERT_LOCKED_MUTEX(&fLock);

	fRefCount++;
}


void
VMCache::AcquireRef()
{
	Lock();
	fRefCount++;
	Unlock();
}


void
VMCache::ReleaseRefLocked()
{
	ASSERT_LOCKED_MUTEX(&fLock);

	fRefCount--;
}


void
VMCache::ReleaseRef()
{
	Lock();
	fRefCount--;
	Unlock();
}


void
VMCache::ReleaseRefAndUnlock(bool consumerLocked)
{
	ReleaseRefLocked();
	Unlock(consumerLocked);
}


void
VMCache::MarkPageUnbusy(vm_page* page)
{
	ASSERT(page->busy);
	ASSERT(page->Cache() == this);

	page->busy = false;
	NotifyPageEvents(page, PAGE_EVENT_NOT_BUSY);
}


/*!	To be called when \a page gets changes that are not in the backing store,
	other than through a mapping. The cache must be locked.
*/
void
VMCache::PageModified(vm_page* page)
{
	if (fModifiedRanges != NULL) {
		AssertLocked();
		fModifiedRanges->SetModified(page->cache_offset);
	}
}


/*!	To be called when an area of this cache may map pages writable from now
	on: a write through a mapping sets its modified flag, and nothing else.
	The cache must be locked.
*/
void
VMCache::MayBeMappedWritable()
{
	fMappingsMayBeModified = true;
}


/*!	Whether the cache may have pages that differ from the backing store. If
	not, looking for them can be saved. The cache must be locked.
*/
bool
VMCache::MayHaveModifiedPages() const
{
	return fModifiedRanges == NULL || fMappingsMayBeModified
		|| !fModifiedRanges->IsClean();
}


page_num_t
VMCache::WiredPagesCount() const
{
	return fWiredPagesCount;
}


void
VMCache::IncrementWiredPagesCount()
{
	ASSERT(fWiredPagesCount < page_count);

	fWiredPagesCount++;
}


void
VMCache::DecrementWiredPagesCount()
{
	ASSERT(fWiredPagesCount > 0);

	fWiredPagesCount--;
}


// vm_page methods implemented here to avoid VMCache.h inclusion in vm_types.h

inline void
vm_page::IncrementWiredCount()
{
	if (fWiredCount++ == 0)
		cache_ref->cache->IncrementWiredPagesCount();
}


inline void
vm_page::DecrementWiredCount()
{
	ASSERT_PRINT(fWiredCount > 0, "page: %#" B_PRIx64, PhysicalPageNumber() * B_PAGE_SIZE);

	if (--fWiredCount == 0)
		cache_ref->cache->DecrementWiredPagesCount();
}


#ifdef __cplusplus
extern "C" {
#endif

status_t vm_cache_init(struct kernel_args *args);
void vm_cache_init_post_heap();
struct VMCache *vm_cache_acquire_locked_page_cache(struct vm_page *page,
	bool dontWait);

#ifdef __cplusplus
}
#endif


#endif	/* _KERNEL_VM_VM_CACHE_H */
