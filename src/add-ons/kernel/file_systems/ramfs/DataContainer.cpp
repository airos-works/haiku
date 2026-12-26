/*
 * Copyright 2007, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Copyright 2019-2024, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT license.
 */

#include "DataContainer.h"

#include <StackOrHeapArray.h>
#include <util/AutoLock.h>
#include <util/BitUtils.h>
#include <slab/Slab.h>
#include <thread.h>
#include <vfs.h>

#include <vm/VMCache.h>
#include <vm/vm_page.h>
#include "VMAnonymousNoSwapCache.h"
#include "vnode_store.h"

#include "AllocationInfo.h"
#include "DebugSupport.h"
#include "Misc.h"
#include "Volume.h"


// Initial size of the DataContainer's small buffer. If it contains data up to
// this size, nothing is allocated, but the small buffer is used instead.
// 16 bytes are for free, since they are shared with the block list.
// (actually even more, since the list has an initial size).
// I ran a test analyzing what sizes the attributes in my system have:
//     size   percentage   bytes used in average
//   <=   0         0.00                   93.45
//   <=   4        25.46                   75.48
//   <=   8        30.54                   73.02
//   <=  16        52.98                   60.37
//   <=  32        80.19                   51.74
//   <=  64        94.38                   70.54
//   <= 126        96.90                  128.23
//
// For average memory usage it is assumed, that attributes larger than 126
// bytes have size 127, that the list has an initial capacity of 10 entries
// (40 bytes), that the block reference consumes 4 bytes and the block header
// 12 bytes. The optimal length is actually 35, with 51.05 bytes per
// attribute, but I conservatively rounded to 32.
static const off_t kMinimumSmallBufferSize = 32;
static const off_t kMaximumSmallBufferSize = (B_PAGE_SIZE / 4);

// how much of a caller's buffer is locked into memory at a time, if needed
static const size_t kMaxLockedBufferSize = 32 * B_PAGE_SIZE;


// We don't use VMVnodeCache because it's for caching pages that exist on disk.
// All we need is an AnonymousCache that tracks when the vnode is referenced.
class VMForVnodeCache final : public VMAnonymousNoSwapCache {
public:
	status_t Init()
	{
		fVnode = NULL;
		return VMAnonymousNoSwapCache::Init(false, 0, 0, 0);
	}

	status_t AcquireUnreferencedStoreRef() override
	{
		return B_NOT_SUPPORTED;
	}

	void AcquireStoreRef() override
	{
		vfs_acquire_vnode(fVnode);
	}

	void ReleaseStoreRef() override
	{
		vfs_put_vnode(fVnode);
	}

	status_t Fault(struct VMAddressSpace* aspace, off_t offset) override
	{
		// There is nothing behind the end of the file. A page added there
		// would become part of it when it grows.
		if (offset >= virtual_end)
			return B_BAD_ADDRESS;

		return VMAnonymousNoSwapCache::Fault(aspace, offset);
	}

protected:
	virtual	void DeleteObject()
	{
		static_assert(sizeof(VMForVnodeCache) <= sizeof(VMVnodeCache), "cache too large");
		object_cache_delete(gVnodeCacheObjectCache, this);
	}

private:
	friend class DataContainer;
	struct vnode* fVnode;
};


DataContainer::DataContainer(Volume *volume)
	: fVolume(volume),
	  fSize(0),
	  fCache(NULL),
	  fUsedPages(0),
	  fSmallBuffer(NULL),
	  fSmallBufferSize(0)
{
}


DataContainer::~DataContainer()
{
	if (fCache != NULL) {
		// (a program may still have it mapped, but that is no longer ours)
		_UpdateUsedPages(0);
		fCache->Lock();
		fCache->ReleaseRefAndUnlock();
		fCache = NULL;
	}
	if (fSmallBuffer != NULL) {
		free(fSmallBuffer);
		fSmallBuffer = NULL;
	}
}


status_t
DataContainer::InitCheck() const
{
	return (fVolume != NULL ? B_OK : B_ERROR);
}


VMCache*
DataContainer::GetCache(struct vnode* vnode)
{
	// TODO: Because we always get the cache for files on creation vs. on demand,
	// this means files (no matter how small) always use cache mode at present.
	if (!_IsCacheMode() && _SwitchToCacheMode() != B_OK)
		return NULL;
	((VMForVnodeCache*)fCache)->fVnode = vnode;
	return fCache;
}


status_t
DataContainer::Resize(off_t newSize)
{
//	PRINT("DataContainer::Resize(%lld), fSize: %lld\n", newSize, fSize);

	if (_RequiresCacheMode(newSize)) {
		if (newSize < fSize) {
			// shrink
			// resize the VMCache, which will automatically free pages
			AutoLocker<VMCache> _(fCache);
			status_t error = _ResizeCache(newSize);
			if (error != B_OK)
				return error;
		} else {
			// grow
			const off_t present = _IsCacheMode() ? PAGE_ALIGN(fSize) : 0;
			const off_t needed = PAGE_ALIGN(newSize) - present;
			if (needed > 0 && !fVolume->HasRoomFor(needed))
				return B_DEVICE_FULL;

			status_t error = B_OK;
			if (!_IsCacheMode())
				error = _SwitchToCacheMode();
			if (error != B_OK)
				return error;

			AutoLocker<VMCache> _(fCache);
			_ClearLastPage();
			error = _ResizeCache(newSize);
			if (error != B_OK) {
				// someone else was faster
				return error == B_NO_MEMORY ? B_DEVICE_FULL : error;
			}

			// pages will be added as they are written to; so nothing else
			// needs to be done here.
		}
	} else if (fSmallBufferSize < newSize
			|| (fSmallBufferSize - newSize) > (kMaximumSmallBufferSize / 2)) {
		const size_t newBufferSize = max_c(next_power_of_2(newSize),
			kMinimumSmallBufferSize);
		if ((off_t)newBufferSize > fSmallBufferSize
			&& !fVolume->HasRoomFor(newBufferSize)) {
			return B_DEVICE_FULL;
		}
		void* newBuffer = realloc(fSmallBuffer, newBufferSize);
		if (newBuffer == NULL)
			return B_NO_MEMORY;

		fSmallBufferSize = newBufferSize;
		fSmallBuffer = (uint8*)newBuffer;
	}

	if (!_IsCacheMode() && newSize > fSize) {
		// the buffer still has what was cut off, or other data of the heap
		memset(fSmallBuffer + fSize, 0, newSize - fSize);
	}

	fSize = newSize;
	return B_OK;
}


/*!	Also changes how much memory the file has. The cache must be locked. */
status_t
DataContainer::_ResizeCache(off_t newSize)
{
	status_t error = fCache->Resize(newSize, VM_PRIORITY_USER);
	_UpdateUsedPages(fCache->Commitment());
	return error;
}


void
DataContainer::_UpdateUsedPages(off_t bytes)
{
	const int64 usedPages = bytes / B_PAGE_SIZE;
	fVolume->AddUsedPages(usedPages - fUsedPages);
	fUsedPages = usedPages;
}


/*!	To be called before the file grows: a mapping may have left something behind
	its end, in its last page, that must not become part of it. Nothing else
	does that, so there is nothing to do for a file that was never mapped
	writable. The cache must be locked.
*/
void
DataContainer::_ClearLastPage()
{
	const uint32 bytes = fSize % B_PAGE_SIZE;
	if (bytes == 0 || !fCache->MappingsMayBeModified())
		return;

	vm_page* page = fCache->LookupPage(fSize);
	if (page != NULL) {
		vm_memset_physical(page->PhysicalPageNumber() * B_PAGE_SIZE + bytes, 0,
			B_PAGE_SIZE - bytes);
	}
}


status_t
DataContainer::ReadAt(off_t offset, void *_buffer, size_t size,
	size_t *bytesRead)
{
	uint8 *buffer = (uint8*)_buffer;
	status_t error = (buffer && offset >= 0 &&
		bytesRead ? B_OK : B_BAD_VALUE);
	if (error != B_OK)
		return error;

	// read not more than we have to offer
	offset = min(offset, fSize);
	size = min(size, size_t(fSize - offset));

	if (!_IsCacheMode()) {
		// in non-cache mode, use the "small buffer"
		if (IS_USER_ADDRESS(buffer)) {
			error = user_memcpy(buffer, fSmallBuffer + offset, size);
			if (error != B_OK)
				size = 0;
		} else {
			memcpy(buffer, fSmallBuffer + offset, size);
		}

		if (bytesRead != NULL)
			*bytesRead = size;
		return error;
	}

	// cache mode
	error = _DoCacheIO(offset, buffer, size, bytesRead, false);

	// (what could be read counts, as with other file systems)
	return *bytesRead > 0 ? B_OK : error;
}


status_t
DataContainer::WriteAt(off_t offset, const void *_buffer, size_t size,
	size_t *bytesWritten)
{
	PRINT("DataContainer::WriteAt(%lld, %p, %lu, %p), fSize: %lld\n", offset, _buffer, size, bytesWritten, fSize);

	const uint8 *buffer = (const uint8*)_buffer;
	status_t error = (buffer && offset >= 0 && bytesWritten
		? B_OK : B_BAD_VALUE);
	if (error != B_OK)
		return error;

	// resize the container, if necessary
	const off_t oldSize = fSize;
	if ((offset + (off_t)size) > fSize)
		error = Resize(offset + size);
	if (error != B_OK)
		return error;

	if (!_IsCacheMode()) {
		// in non-cache mode, use the "small buffer"
		if (IS_USER_ADDRESS(buffer)) {
			error = user_memcpy(fSmallBuffer + offset, buffer, size);
			if (error != B_OK) {
				size = 0;
				if (fSize > oldSize)
					Resize(oldSize);
			}
		} else {
			memcpy(fSmallBuffer + offset, buffer, size);
		}

		if (bytesWritten != NULL)
			*bytesWritten = size;
		return error;
	}

	// cache mode
	error = _DoCacheIO(offset, (uint8*)buffer, size, bytesWritten, true);
	if (error != B_OK && fSize > oldSize) {
		// the file ends where the data does
		Resize(*bytesWritten > 0
			? max_c(oldSize, offset + (off_t)*bytesWritten) : oldSize);
	}

	PRINT("DataContainer::WriteAt() done: %lx, fSize: %lld\n", error, fSize);
	return *bytesWritten > 0 ? B_OK : error;
}


off_t
DataContainer::GetCommittedSize() const
{
	if (_IsCacheMode())
		return sizeof(VMForVnodeCache) + fCache->Commitment();
	else
		return fSmallBufferSize;
}


inline bool
DataContainer::_RequiresCacheMode(size_t size)
{
	// we cannot back out of cache mode after entering it,
	// as there may be other consumers of our VMCache
	return _IsCacheMode() || (size > kMaximumSmallBufferSize);
}


inline bool
DataContainer::_IsCacheMode() const
{
	return fCache != NULL;
}


inline int32
DataContainer::_CountBlocks() const
{
	if (_IsCacheMode())
		return fCache->page_count;
	else if (fSize == 0)	// small buffer mode, empty buffer
		return 0;
	return 1;	// small buffer mode, non-empty buffer
}


status_t
DataContainer::_SwitchToCacheMode()
{
	VMForVnodeCache* cache = new(gVnodeCacheObjectCache, 0) VMForVnodeCache;
	if (cache == NULL)
		return B_NO_MEMORY;

	status_t error = cache->Init();
	if (error != B_OK)
		return error;

	cache->Lock();
	cache->temporary = 1;
	cache->type = CACHE_TYPE_OTHER;
	cache->virtual_end = fSize;

	error = cache->Commit(PAGE_ALIGN(fSize), VM_PRIORITY_USER);
	if (error != B_OK) {
		cache->ReleaseRefAndUnlock();
		return error;
	}
	_UpdateUsedPages(cache->Commitment());
	cache->Unlock();
		// _DoCacheIO() locks it itself

	fCache = cache;
	if (fSize != 0) {
		size_t bytesWritten;
		error = _DoCacheIO(0, fSmallBuffer, fSize, &bytesWritten, true);
		if (error != B_OK) {
			// the small buffer still has everything
			_UpdateUsedPages(0);
			fCache = NULL;
			cache->Lock();
			cache->ReleaseRefAndUnlock();
			return error;
		}
	}

	free(fSmallBuffer);
	fSmallBuffer = NULL;
	fSmallBufferSize = 0;
	return B_OK;
}


/*!	Copies between the pages and the buffer, which may be a mapping of this very
	file: our pages are busy meanwhile, and a page fault must not wait for one of
	them. It fails instead, and the copying ends early. Then the rest of the
	buffer is locked into memory, while none of our pages is busy, and we go on.
	\param _bytesProcessed Set to how much was copied, also in case of an error.
*/
status_t
DataContainer::_DoCacheIO(off_t offset, uint8* buffer, size_t length,
	size_t* _bytesProcessed, bool isWrite)
{
	*_bytesProcessed = 0;
	if (length == 0)
		return B_OK;

	size_t done = 0;
	status_t error = _CopyPages(offset, buffer, length, &done, isWrite);

	const uint32 lockFlags = isWrite ? 0 : B_READ_DEVICE;
	while (done < length && (error == B_BUSY || error == B_BAD_ADDRESS)
		&& IS_USER_ADDRESS(buffer)) {
		// a piece at a time: what is locked cannot be paged out
		const size_t lockSize = min_c(length - done, kMaxLockedBufferSize);
		error = lock_memory(buffer + done, lockSize, lockFlags);
		if (error != B_OK) {
			if (error != B_NO_MEMORY)
				error = B_BAD_ADDRESS;
			break;
		}

		size_t bytes = 0;
		error = _CopyPages(offset + done, buffer + done, lockSize, &bytes,
			isWrite);
		unlock_memory(buffer + done, lockSize, lockFlags);
		done += bytes;
		if (error != B_OK)
			break;

		if (done < length) {
			// most likely the rest needs no help
			bytes = 0;
			error = _CopyPages(offset + done, buffer + done, length - done,
				&bytes, isWrite);
			done += bytes;
		}
	}

	*_bytesProcessed = done;
	return error;
}


status_t
DataContainer::_CopyPages(off_t offset, uint8* buffer, size_t length,
	size_t* _bytesProcessed, bool isWrite)
{
	const bool user = IS_USER_ADDRESS(buffer);

	const size_t pageCount = (offset % B_PAGE_SIZE + length + B_PAGE_SIZE - 1)
		/ B_PAGE_SIZE;
	BStackOrHeapArray<io_page, 16> pages(pageCount);
	if (!pages.IsValid())
		return B_NO_MEMORY;

	if (isWrite)
		_GetPagesForWrite(offset, length, pageCount, pages);
	else
		_GetPagesForRead(offset, pageCount, pages);
	thread_get_current_thread()->page_fault_waits_allowed--;

	status_t error = B_OK;
	size_t done = 0;
	size_t pageOffset = offset % B_PAGE_SIZE;
	size_t i = 0;

	for (; i < pageCount; i++) {
		vm_page* page = pages[i].page;
		const size_t bytes = min_c(length - done, B_PAGE_SIZE - pageOffset);
		const phys_addr_t at = page != NULL
			? page->PhysicalPageNumber() * B_PAGE_SIZE + pageOffset : 0;

		if (isWrite) {
			page->modified = true;
			error = vm_memcpy_to_physical(at, buffer + done, bytes, user);
		} else if (page != NULL) {
			error = vm_memcpy_from_physical(buffer + done, at, bytes, user);
		} else if (user) {
			error = user_memset(buffer + done, 0, bytes);
		} else
			memset(buffer + done, 0, bytes);

		if (error != B_OK)
			break;
		done += bytes;
		pageOffset = 0;
	}

	// Nobody may see what was in the memory of the pages that got no data.
	for (; i < pageCount; i++) {
		if (pages[i].needsClearing) {
			vm_memset_physical(
				pages[i].page->PhysicalPageNumber() * B_PAGE_SIZE, 0,
				B_PAGE_SIZE);
		}
	}

	thread_get_current_thread()->page_fault_waits_allowed++;
	_PutPages(pageCount, pages);

	*_bytesProcessed = done;
	return error;
}


/*!	Gets the pages and marks them busy; those that are missing are \c NULL.
	Always goes from the first to the last page, so that several threads can wait
	for each other's pages.
*/
void
DataContainer::_GetPagesForRead(off_t offset, size_t count, io_page* pages)
{
	offset = ROUNDDOWN(offset, B_PAGE_SIZE);

	AutoLocker<VMCache> locker(fCache);

	for (size_t i = 0; i < count;) {
		vm_page* page = fCache->LookupPage(offset + (off_t)i * B_PAGE_SIZE);
		if (page != NULL) {
			if (page->busy) {
				fCache->WaitForPageEvents(page, PAGE_EVENT_NOT_BUSY, true);
				continue;
			}
			page->busy = true;
		}

		pages[i].page = page;
		pages[i].needsClearing = false;
		i++;
	}
}


/*!	Gets the pages and marks them busy. Those that are missing are added right
	away: a page fault could add one as well while the cache is not locked. A
	new page that will be overwritten completely is not cleared.
	None is busy before all of them can be: whoever we wait for, for memory or
	for a page, may need one of ours.
*/
void
DataContainer::_GetPagesForWrite(off_t offset, size_t length, size_t count,
	io_page* pages)
{
	const off_t firstPage = ROUNDDOWN(offset, B_PAGE_SIZE);
	vm_page_reservation reservation = {};
	size_t reserved = 0;

	// How many pages are missing is only known with the cache locked, and
	// memory can only be reserved without. For a few pages, assume that those
	// the file lacks are ours: that is right when something is appended. (Not
	// for many, as they are not to be had for nothing.)
	const page_num_t filePages = (fSize + B_PAGE_SIZE - 1) / B_PAGE_SIZE;
	const page_num_t presentPages = fCache->page_count;
	if (count <= 16 && presentPages < filePages) {
		reserved = min_c(count, filePages - presentPages);
		vm_page_reserve_pages(&reservation, reserved, VM_PRIORITY_SYSTEM);
	}

	AutoLocker<VMCache> locker(fCache);

	while (true) {
		vm_page* busyPage = NULL;
		size_t missing = 0;
		for (size_t i = 0; i < count; i++) {
			vm_page* page = fCache->LookupPage(
				firstPage + (off_t)i * B_PAGE_SIZE);
			if (page == NULL)
				missing++;
			else if (page->busy) {
				busyPage = page;
				break;
			}
			pages[i].page = page;
		}

		if (busyPage != NULL) {
			fCache->WaitForPageEvents(busyPage, PAGE_EVENT_NOT_BUSY, true);
			continue;
		}
		if (missing <= reserved)
			break;

		// Give back what we have first: others may be waiting for it.
		locker.Unlock();
		vm_page_unreserve_pages(&reservation);
		vm_page_reserve_pages(&reservation, missing, VM_PRIORITY_SYSTEM);
		reserved = missing;
		locker.Lock();
	}

	for (size_t i = 0; i < count; i++) {
		pages[i].needsClearing = false;
		if (pages[i].page != NULL) {
			pages[i].page->busy = true;
			continue;
		}

		const off_t pageOffset = firstPage + (off_t)i * B_PAGE_SIZE;
		const bool overwritten = pageOffset >= offset
			&& pageOffset + B_PAGE_SIZE <= offset + (off_t)length;
		vm_page* page = vm_page_allocate_page(&reservation,
			(overwritten ? 0 : VM_PAGE_ALLOC_CLEAR)
				| PAGE_STATE_WIRED | VM_PAGE_ALLOC_BUSY);
		fCache->InsertPage(page, pageOffset);
		DEBUG_PAGE_ACCESS_END(page);

		pages[i].page = page;
		pages[i].needsClearing = overwritten;
	}

	locker.Unlock();
	vm_page_unreserve_pages(&reservation);
}


void
DataContainer::_PutPages(size_t count, io_page* pages)
{
	AutoLocker<VMCache> locker(fCache);

	for (size_t i = 0; i < count; i++) {
		if (pages[i].page != NULL)
			fCache->MarkPageUnbusy(pages[i].page);
	}
}
