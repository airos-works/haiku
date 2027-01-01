/*
 * Copyright 2004-2009, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 */


#include "vnode_store.h"

#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#include <AutoDeleter.h>
#include <KernelExport.h>
#include <fs_cache.h>

#include <condition_variable.h>
#include <driver_settings.h>
#include <file_cache.h>
#include <generic_syscall.h>
#include <low_resource_manager.h>
#include <thread.h>
#include <util/AutoLock.h>
#include <util/kernel_cpp.h>
#include <vfs.h>
#include <vm/vm.h>
#include <vm/vm_page.h>
#include <vm/VMCache.h>

#include "IORequest.h"
#include "../vm/ModifiedPageQueue.h"


//#define TRACE_FILE_CACHE
#ifdef TRACE_FILE_CACHE
#	define TRACE(x) dprintf x
#else
#	define TRACE(x) ;
#endif

// maximum number of iovecs per request
#define MAX_IO_VECS			32	// 128 kB

#define BYPASS_IO_SIZE		65536

static const bigtime_t kModifiedQuotaTimeout = 10 * 1000 * 1000;
	// how long a write waits for the page writer to get its device's
	// modified pages under the quota before it adds its own regardless

// cached pages a read copies with one round trip of the cache's lock
#define COPY_RUN_PAGES		16

// how often a read starts over because the file was truncated meanwhile
static const int32 kMaxReadRestarts = 8;

// A read of no more than this copies with the cache locked (the headers of a
// program or library fit).
static const size_t kFewBytes = 768;

#define LAST_ACCESSES		3

// read-ahead: the first window of a sequential stream, its growth limit,
// and the most one asynchronous read covers
#define READ_AHEAD_INITIAL	(128 * 1024)
#define READ_AHEAD_MAX		(2 * 1024 * 1024)
#define READ_AHEAD_CHUNK	(1024 * 1024)
#define READ_AHEAD_STREAMS	4

/*!	A sequential reader of a file. Reading into the latest window (from
	\c end - \c window on) issues the next one, so that one is in flight
	while the reader consumes the last.
*/
struct read_ahead_stream {
	off_t			next;		// where the next sequential read starts
	off_t			end;		// end of what has been read ahead
	uint32			window;		// size of the latest window, 0 before any
	uint32			used;		// when the stream was read last
};

struct file_cache_ref {
	VMCache			*cache;
	struct vnode	*vnode;
	off_t			last_access[LAST_ACCESSES];
		// TODO: it would probably be enough to only store the least
		//	significant 31 bits, and make this uint32 (one bit for
		//	write vs. read)
	int32			last_access_index;
	uint16			disabled_count;
	int32			read_ahead_inline;
		// read ahead that completed before it was submitted, in a row: the
		// file system (or device) serves reads synchronously
	spinlock		read_ahead_lock;
		// protects the streams: every read looks at them, and the cache's
		// lock is busy enough
	uint32			read_ahead_clock;
	read_ahead_stream read_ahead[READ_AHEAD_STREAMS];

	inline VMVnodeCache* VnodeCache() const
	{
		return static_cast<VMVnodeCache*>(cache);
	}

	inline void SetLastAccess(int32 index, off_t access, bool isWrite)
	{
		// we remember writes as negative offsets
		last_access[index] = isWrite ? -access : access;
	}

	inline off_t LastAccess(int32 index, bool isWrite) const
	{
		return isWrite ? -last_access[index] : last_access[index];
	}

	inline uint32 LastAccessPageOffset(int32 index, bool isWrite)
	{
		return LastAccess(index, isWrite) >> PAGE_SHIFT;
	}
};

class PrecacheIO : public AsyncIOCallback {
public:
								PrecacheIO(file_cache_ref* ref, off_t offset,
									generic_size_t size);
								~PrecacheIO();

			status_t			Prepare(vm_page_reservation* reservation);
			bool				ReadAsync();

	virtual	void				IOFinished(status_t status,
									bool partialTransfer,
									generic_size_t bytesTransferred);

private:
			file_cache_ref*		fRef;
			VMCache*			fCache;
			vm_page**			fPages;
			size_t				fPageCount;
			ConditionVariable*	fBusyConditions;
			generic_io_vec*		fVecs;
			off_t				fOffset;
			uint32				fVecCount;
			generic_size_t		fSize;
			int32				fReferences;
				// ReadAsync() and IOFinished() each have one
};

typedef status_t (*cache_func)(file_cache_ref* ref, off_t offset,
	int32 pageOffset, addr_t buffer, size_t bufferSize, bool useBuffer,
	vm_page_reservation* reservation, size_t reservePages);

static void add_to_iovec(generic_io_vec* vecs, uint32 &index, uint32 max,
	generic_addr_t address, generic_size_t size);


static struct cache_module_info* sCacheModule;


static const uint32 kZeroVecCount = 32;
static const size_t kZeroVecSize = kZeroVecCount * B_PAGE_SIZE;
static phys_addr_t sZeroPage = (phys_addr_t)-1;
static generic_io_vec sZeroVecs[kZeroVecCount];


//	#pragma mark -


PrecacheIO::PrecacheIO(file_cache_ref* ref, off_t offset, generic_size_t size)
	:
	fRef(ref),
	fCache(ref->cache),
	fPages(NULL),
	fVecs(NULL),
	fOffset(offset),
	fVecCount(0),
	fSize(size),
	fReferences(2)
{
	fPageCount = (size + B_PAGE_SIZE - 1) / B_PAGE_SIZE;
	fCache->AcquireRefLocked();
	fCache->AcquireStoreRef();
}


PrecacheIO::~PrecacheIO()
{
	delete[] fPages;
	delete[] fVecs;
	fCache->ReleaseStoreRef();
	fCache->ReleaseRef();
}


status_t
PrecacheIO::Prepare(vm_page_reservation* reservation)
{
	if (fPageCount == 0)
		return B_BAD_VALUE;

	fPages = new(std::nothrow) vm_page*[fPageCount];
	if (fPages == NULL)
		return B_NO_MEMORY;

	fVecs = new(std::nothrow) generic_io_vec[fPageCount];
	if (fVecs == NULL)
		return B_NO_MEMORY;

	// allocate pages for the cache and mark them busy
	uint32 i = 0;
	for (generic_size_t pos = 0; pos < fSize; pos += B_PAGE_SIZE) {
		vm_page* page = vm_page_allocate_page(reservation,
			PAGE_STATE_CACHED | VM_PAGE_ALLOC_BUSY);
		page->busy_io = true;

		fCache->InsertPage(page, fOffset + pos);
		DEBUG_PAGE_ACCESS_END(page);

		add_to_iovec(fVecs, fVecCount, fPageCount,
			page->PhysicalPageNumber() * B_PAGE_SIZE, B_PAGE_SIZE);
		fPages[i++] = page;
	}

	return B_OK;
}


/*!	Starts reading. The object deletes itself when that is done.
	\return Whether it was done before this returned (the file system or the
		device read synchronously).
*/
bool
PrecacheIO::ReadAsync()
{
	vfs_asynchronous_read_pages(fRef->vnode, NULL, fOffset, fVecs, fVecCount,
		fSize, B_PHYSICAL_IO_REQUEST, this);

	if (atomic_add(&fReferences, -1) != 1)
		return false;

	delete this;
	return true;
}


void
PrecacheIO::IOFinished(status_t status, bool partialTransfer,
	generic_size_t bytesTransferred)
{
	fCache->Lock();

	// Make successfully loaded pages accessible again (partially
	// transferred pages are considered failed)
	phys_size_t pagesTransferred
		= (bytesTransferred + B_PAGE_SIZE - 1) / B_PAGE_SIZE;

	// (someone may have truncated the file meanwhile, even before our offset)
	const off_t validEnd = static_cast<VMVnodeCache*>(fCache)->ValidEnd();
	if ((fOffset + (off_t)bytesTransferred) > validEnd)
		bytesTransferred = max_c(validEnd - fOffset, 0);

	for (uint32 i = 0; i < pagesTransferred; i++) {
		DEBUG_PAGE_ACCESS_START(fPages[i]);

		if (i == pagesTransferred - 1
			&& (bytesTransferred % B_PAGE_SIZE) != 0) {
			// clear partial page
			size_t bytesTouched = bytesTransferred % B_PAGE_SIZE;
			vm_memset_physical(
				((phys_addr_t)fPages[i]->PhysicalPageNumber() << PAGE_SHIFT)
					+ bytesTouched,
				0, B_PAGE_SIZE - bytesTouched);
		}

		if (!fPages[i]->busy_io) {
			// The busy_io flag was cleared. Let the cache handle the rest.
			fCache->FreeRemovedPage(fPages[i]);
			continue;
		}

		fPages[i]->busy_io = false;
		fCache->MarkPageUnbusy(fPages[i]);
		DEBUG_PAGE_ACCESS_END(fPages[i]);
	}

	// Free pages after failed I/O
	for (uint32 i = pagesTransferred; i < fPageCount; i++) {
		DEBUG_PAGE_ACCESS_START(fPages[i]);
		if (!fPages[i]->busy_io) {
			fCache->FreeRemovedPage(fPages[i]);
			continue;
		}

		fCache->NotifyPageEvents(fPages[i], PAGE_EVENT_NOT_BUSY);
		fCache->RemovePage(fPages[i]);
		vm_page_free(fCache, fPages[i]);
	}

	fCache->Unlock();

	if (atomic_add(&fReferences, -1) == 1)
		delete this;
}


//	#pragma mark -


static void
add_to_iovec(generic_io_vec* vecs, uint32 &index, uint32 max,
	generic_addr_t address, generic_size_t size)
{
	if (index > 0 && vecs[index - 1].base + vecs[index - 1].length == address) {
		// the iovec can be combined with the previous one
		vecs[index - 1].length += size;
		return;
	}

	if (index == max)
		panic("no more space for iovecs!");

	// we need to start a new iovec
	vecs[index].base = address;
	vecs[index].length = size;
	index++;
}


static inline bool
access_is_sequential(file_cache_ref* ref)
{
	return ref->last_access[ref->last_access_index] != 0;
}


static inline void
push_access(file_cache_ref* ref, off_t offset, generic_size_t bytes,
	bool isWrite)
{
	TRACE(("%p: push %lld, %ld, %s\n", ref, offset, bytes,
		isWrite ? "write" : "read"));

	int32 index = ref->last_access_index;
	int32 previous = index - 1;
	if (previous < 0)
		previous = LAST_ACCESSES - 1;

	if (offset != ref->LastAccess(previous, isWrite))
		ref->last_access[previous] = 0;

	ref->SetLastAccess(index, offset + bytes, isWrite);

	if (++index >= LAST_ACCESSES)
		index = 0;
	ref->last_access_index = index;
}


static void
reserve_pages(file_cache_ref* ref, vm_page_reservation* reservation,
	size_t reservePages, bool isWrite)
{
	if (low_resource_state(B_KERNEL_RESOURCE_PAGES) != B_NO_LOW_RESOURCE) {
		VMCache* cache = ref->cache;
		cache->Lock();

		if (cache->consumers.IsEmpty() && cache->areas.IsEmpty()
			&& access_is_sequential(ref)) {
			// we are not mapped, and we're accessed sequentially

			if (isWrite) {
				// Just write some pages back, and actually wait until they
				// have been written back in order to relieve the page pressure
				// a bit.
				int32 index = ref->last_access_index;
				int32 previous = index - 1;
				if (previous < 0)
					previous = LAST_ACCESSES - 1;

				// (not waiting for busy pages: our caller has some)
				vm_page_write_modified_page_range(cache,
					ref->LastAccessPageOffset(previous, true),
					ref->LastAccessPageOffset(index, true), false);
			} else {
				// free some pages from our cache
				// TODO: start with oldest
				uint32 left = reservePages;
				vm_page* page;
				for (VMCachePagesTree::Iterator it = cache->pages.GetIterator();
						(page = it.Next()) != NULL && left > 0;) {
					if (page->State() == PAGE_STATE_CACHED && !page->busy) {
						DEBUG_PAGE_ACCESS_START(page);
						ASSERT(!page->IsMapped());
						ASSERT(!page->modified);
						cache->RemovePage(page);
						vm_page_free(cache, page);
						left--;
					}
				}
			}
		}
		cache->Unlock();
	}

	vm_page_reserve_pages(reservation, reservePages, VM_PRIORITY_USER);
}


static inline status_t
read_pages_and_clear_partial(file_cache_ref* ref, off_t offset,
	const generic_io_vec* vecs, size_t count, uint32 flags,
	generic_size_t* _numBytes)
{
	generic_size_t bytesUntouched = *_numBytes;

	status_t status = vfs_read_pages(ref->vnode, NULL, offset, vecs, count,
		flags, _numBytes);

	generic_size_t bytesEnd = *_numBytes;

	// (someone may have truncated the file meanwhile, even before "offset")
	const off_t validEnd = ref->VnodeCache()->ValidEnd();
	if (offset + (off_t)bytesEnd > validEnd)
		bytesEnd = max_c(validEnd - offset, 0);

	if (status == B_OK && bytesEnd < bytesUntouched) {
		// Clear out any leftovers that were not touched by the above read.
		// We're doing this here so that not every file system/device has to
		// implement this.
		bytesUntouched -= bytesEnd;

		for (int32 i = count; i-- > 0 && bytesUntouched != 0; ) {
			generic_size_t length = min_c(bytesUntouched, vecs[i].length);
			vm_memset_physical(vecs[i].base + vecs[i].length - length, 0,
				length);

			bytesUntouched -= length;
		}
	}

	return status;
}


/*!	Reads the requested amount of data into the cache, and allocates
	pages needed to fulfill that request. This function is called by cache_io().
	It can only handle a certain amount of bytes, and the caller must make
	sure that it matches that criterion.
	The cache_ref lock must be held when calling this function; during
	operation it will unlock the cache, though.
*/
static status_t
read_into_cache(file_cache_ref* ref, off_t offset,
	int32 pageOffset, addr_t buffer, size_t bufferSize, bool useBuffer,
	vm_page_reservation* reservation, size_t reservePages)
{
	TRACE(("read_into_cache(offset = %lld, pageOffset = %ld, buffer = %#lx, "
		"bufferSize = %lu\n", offset, pageOffset, buffer, bufferSize));

	VMCache* cache = ref->cache;

	// TODO: We're using way too much stack! Rather allocate a sufficiently
	// large chunk on the heap.
	generic_io_vec vecs[MAX_IO_VECS];
	uint32 vecCount = 0;

	generic_size_t numBytes = PAGE_ALIGN(pageOffset + bufferSize);
	vm_page* pages[MAX_IO_VECS];
	int32 pageIndex = 0;

	// allocate pages for the cache and mark them busy
	for (generic_size_t pos = 0; pos < numBytes; pos += B_PAGE_SIZE) {
		vm_page* page = pages[pageIndex++] = vm_page_allocate_page(
			reservation, PAGE_STATE_CACHED | VM_PAGE_ALLOC_BUSY);
		page->busy_io = true;

		cache->InsertPage(page, offset + pos);
		DEBUG_PAGE_ACCESS_END(page);

		add_to_iovec(vecs, vecCount, MAX_IO_VECS,
			page->PhysicalPageNumber() * B_PAGE_SIZE, B_PAGE_SIZE);
			// TODO: check if the array is large enough (currently panics)!
	}

	push_access(ref, offset, bufferSize, false);
	cache->Unlock();
	vm_page_unreserve_pages(reservation);

	// read file into reserved pages
	status_t status = read_pages_and_clear_partial(ref, offset, vecs,
		vecCount, B_PHYSICAL_IO_REQUEST, &numBytes);
	if (status != B_OK) {
		// reading failed, free allocated pages

		dprintf("file_cache: read pages failed: %s\n", strerror(status));

		cache->Lock();

		for (int32 i = 0; i < pageIndex; i++) {
			DEBUG_PAGE_ACCESS_START(pages[i]);
			if (!pages[i]->busy_io) {
				cache->FreeRemovedPage(pages[i]);
				continue;
			}

			cache->NotifyPageEvents(pages[i], PAGE_EVENT_NOT_BUSY);
			cache->RemovePage(pages[i]);
			vm_page_free(cache, pages[i]);
		}

		return status;
	}

	// copy the pages if needed
	for (int32 i = 0; i < pageIndex; i++) {
		if (useBuffer && bufferSize != 0) {
			size_t bytes = min_c(bufferSize, (size_t)B_PAGE_SIZE - pageOffset);

			status = vm_memcpy_from_physical((void*)buffer,
				pages[i]->PhysicalPageNumber() * B_PAGE_SIZE + pageOffset,
				bytes, IS_USER_ADDRESS(buffer));
			if (status != B_OK)
				break;

			buffer += bytes;
			bufferSize -= bytes;
			pageOffset = 0;
		}
	}

	reserve_pages(ref, reservation, reservePages, false);
	cache->Lock();

	// make the pages accessible in the cache
	for (int32 i = pageIndex; i-- > 0;) {
		DEBUG_PAGE_ACCESS_START(pages[i]);
		if (!pages[i]->busy_io) {
			cache->FreeRemovedPage(pages[i]);
			continue;
		}

		pages[i]->busy_io = false;
		cache->MarkPageUnbusy(pages[i]);
		DEBUG_PAGE_ACCESS_END(pages[i]);
	}

	return status;
}


static status_t
read_from_file(file_cache_ref* ref, off_t offset,
	int32 pageOffset, addr_t buffer, size_t bufferSize, bool useBuffer,
	vm_page_reservation* reservation, size_t reservePages)
{
	TRACE(("read_from_file(offset = %lld, pageOffset = %ld, buffer = %#lx, "
		"bufferSize = %lu\n", offset, pageOffset, buffer, bufferSize));

	if (!useBuffer)
		return B_OK;

	generic_io_vec vec;
	vec.base = buffer;
	vec.length = bufferSize;

	push_access(ref, offset, bufferSize, false);
	ref->cache->Unlock();
	vm_page_unreserve_pages(reservation);

	generic_size_t toRead = bufferSize;
	status_t status = vfs_read_pages(ref->vnode, NULL, offset + pageOffset,
		&vec, 1, 0, &toRead);

	if (status == B_OK)
		reserve_pages(ref, reservation, reservePages, false);

	ref->cache->Lock();

	return status;
}


/*!	Like read_into_cache() but writes data into the cache.
	To preserve data consistency, it might also read pages into the cache,
	though, if only a partial page gets written.
	The same restrictions apply.
*/
static status_t
write_to_cache(file_cache_ref* ref, off_t offset,
	int32 pageOffset, addr_t buffer, size_t bufferSize, bool useBuffer,
	vm_page_reservation* reservation, size_t reservePages)
{
	// TODO: We're using way too much stack! Rather allocate a sufficiently
	// large chunk on the heap.
	generic_io_vec vecs[MAX_IO_VECS];
	uint32 vecCount = 0;
	generic_size_t numBytes = PAGE_ALIGN(pageOffset + bufferSize);
	vm_page* pages[MAX_IO_VECS];
	int32 pageIndex = 0;
	status_t status = B_OK;
	const off_t writeEnd = offset + pageOffset + (off_t)bufferSize;

	// ToDo: this should be settable somewhere
	bool writeThrough = false;

	// allocate pages for the cache and mark them busy
	for (generic_size_t pos = 0; pos < numBytes; pos += B_PAGE_SIZE) {
		// TODO: if space is becoming tight, and this cache is already grown
		//	big - shouldn't we better steal the pages directly in that case?
		//	(a working set like approach for the file cache)
		vm_page* page = pages[pageIndex++] = vm_page_allocate_page(
			reservation, PAGE_STATE_CACHED | VM_PAGE_ALLOC_BUSY);
		page->busy_io = true;

		ref->cache->InsertPage(page, offset + pos);

		page->modified = !writeThrough;
		if (!writeThrough)
			vm_page_set_state(page, PAGE_STATE_MODIFIED);

		DEBUG_PAGE_ACCESS_END(page);

		add_to_iovec(vecs, vecCount, MAX_IO_VECS,
			page->PhysicalPageNumber() * B_PAGE_SIZE, B_PAGE_SIZE);
	}

	push_access(ref, offset, bufferSize, true);
	ref->cache->Unlock();
	vm_page_unreserve_pages(reservation);

	// copy contents (and read in partially written pages first)

	if (pageOffset != 0) {
		// This is only a partial write, so we have to read the rest of the page
		// from the file to have consistent data in the cache
		generic_io_vec readVec = { vecs[0].base, B_PAGE_SIZE };
		generic_size_t bytesRead = B_PAGE_SIZE;

		status = vfs_read_pages(ref->vnode, NULL, offset, &readVec, 1,
			B_PHYSICAL_IO_REQUEST, &bytesRead);
	}

	size_t lastPageOffset = (pageOffset + bufferSize) % B_PAGE_SIZE;
	if (status == B_OK && lastPageOffset != 0) {
		// get the last page in the I/O vectors
		generic_addr_t last = vecs[vecCount - 1].base
			+ vecs[vecCount - 1].length - B_PAGE_SIZE;

		if (writeEnd >= ref->VnodeCache()->ValidEnd()) {
			// The space in the page after this write action needs to be cleaned:
			// that is where the file ends, for now at least. If it grows, the
			// disk may already have blocks for what follows, but not the data.
			vm_memset_physical(last + lastPageOffset, 0,
				B_PAGE_SIZE - lastPageOffset);
		} else {
			// the end of this write does not happen on a page boundary, so we
			// need to fetch the last page before we can update it
			generic_io_vec readVec = { last, B_PAGE_SIZE };
			generic_size_t bytesRead = B_PAGE_SIZE;

			const off_t lastPage = PAGE_ALIGN(writeEnd) - B_PAGE_SIZE;
			status = vfs_read_pages(ref->vnode, NULL, lastPage, &readVec, 1,
				B_PHYSICAL_IO_REQUEST, &bytesRead);

			// (the disk may have something else in the rest of the last block)
			const off_t validEnd = ref->VnodeCache()->ValidEnd();
			if (lastPage + (off_t)bytesRead > validEnd)
				bytesRead = max_c(validEnd - lastPage, 0);

			if (status == B_OK && bytesRead < B_PAGE_SIZE) {
				// the space beyond the file size needs to be cleaned
				vm_memset_physical(last + bytesRead, 0,
					B_PAGE_SIZE - bytesRead);
			}
		}
	}

	if (status == B_OK) {
		for (uint32 i = 0; i < vecCount; i++) {
			generic_addr_t base = vecs[i].base;
			generic_size_t bytes = min_c((generic_size_t)bufferSize,
				generic_size_t(vecs[i].length - pageOffset));

			if (useBuffer) {
				// copy data from user buffer
				status = vm_memcpy_to_physical(base + pageOffset, (void*)buffer, bytes,
					IS_USER_ADDRESS(buffer));
			} else {
				// clear buffer instead
				vm_memset_physical(base + pageOffset, 0, bytes);
			}
			if (status != B_OK)
				break;

			bufferSize -= bytes;
			if (bufferSize == 0)
				break;

			buffer += bytes;
			pageOffset = 0;
		}
	}

	if (status == B_OK && writeThrough) {
		// write cached pages back to the file if we were asked to do that
		status = vfs_write_pages(ref->vnode, NULL, offset, vecs,
			vecCount, B_PHYSICAL_IO_REQUEST, &numBytes);
	}

	if (status == B_OK)
		reserve_pages(ref, reservation, reservePages, true);

	ref->cache->Lock();

	// make the pages accessible in the cache, or remove them if we failed
	for (int32 i = pageIndex; i-- > 0; ) {
		DEBUG_PAGE_ACCESS_START(pages[i]);
		if (!pages[i]->busy_io) {
			ref->cache->FreeRemovedPage(pages[i]);
			continue;
		}

		pages[i]->busy_io = false;
		if (status == B_OK) {
			ref->cache->MarkPageUnbusy(pages[i]);
			DEBUG_PAGE_ACCESS_END(pages[i]);
		} else {
			pages[i]->modified = false;
			vm_page_set_state(pages[i], PAGE_STATE_CACHED);
			ref->cache->NotifyPageEvents(pages[i], PAGE_EVENT_NOT_BUSY);
			ref->cache->RemovePage(pages[i]);
			vm_page_free_etc(ref->cache, pages[i], reservation);
		}
	}

	if (status == B_OK)
		ref->VnodeCache()->DataAdded(writeEnd);

	return status;
}


/*!	To be called after data was written to the file without the cache, with the
	cache locked. Someone else may have read pages of that range into the cache
	meanwhile (a page fault on a mapping of the file, or read ahead) and got
	what the disk had before. They would keep that, so the data is copied to
	them as well. Pages that are read from now on have the new contents.
	\param writeBack Whether these pages have to be written again, even though
		the disk has the data: one may have been changed through a mapping, and
		been written after our data.
	The cache is unlocked for some of the time. The valid end of the file
	therefore follows what has been looked at: a page that is read into the
	cache behind our back would get zeros from there on, and keep them.
*/
static status_t
update_cached_pages(file_cache_ref* ref, off_t offset, addr_t buffer,
	size_t size, bool useBuffer, bool writeBack)
{
	VMCache* cache = ref->cache;
	const off_t end = offset + (off_t)size;

	while (offset < end) {
		VMCachePagesTree::Iterator it = cache->pages.GetIterator(
			offset >> PAGE_SHIFT, true, true);
		vm_page* page = it.Next();
		if (page == NULL)
			break;
		const off_t pageStart = (off_t)page->cache_offset << PAGE_SHIFT;
		if (pageStart >= end)
			break;

		// there are no pages before this one
		ref->VnodeCache()->DataAdded(max_c(pageStart, offset));

		if (page->busy) {
			cache->WaitForPageEvents(page, PAGE_EVENT_NOT_BUSY, true);
			continue;
		}

		if (pageStart > offset) {
			buffer += pageStart - offset;
			offset = pageStart;
		}
		const size_t bytes = min_c(pageStart + (off_t)B_PAGE_SIZE, end)
			- offset;

		// (as in do_cache_io())
		page->busy = true;
		cache->Unlock();

		const phys_addr_t address
			= (phys_addr_t)page->PhysicalPageNumber() * B_PAGE_SIZE
				+ (offset - pageStart);
		status_t status = B_OK;
		if (useBuffer) {
			status = vm_memcpy_to_physical(address, (void*)buffer, bytes,
				IS_USER_ADDRESS(buffer));
		} else
			vm_memset_physical(address, 0, bytes);

		cache->Lock();

		if (writeBack) {
			DEBUG_PAGE_ACCESS_START(page);
			page->modified = true;
			if (page->State() != PAGE_STATE_MODIFIED)
				vm_page_set_state(page, PAGE_STATE_MODIFIED);
			DEBUG_PAGE_ACCESS_END(page);
		}
		cache->MarkPageUnbusy(page);

		if (status != B_OK)
			return status;

		buffer += bytes;
		offset += bytes;
		ref->VnodeCache()->DataAdded(offset);
	}

	ref->VnodeCache()->DataAdded(end);
	return B_OK;
}


/*! Only the wired zero page used below qualifies. Checking the final
	physical vectors also works after a filesystem splits a request and
	cannot mistake transformed data for zeros.
*/
extern "C" bool
file_cache_is_zero_write(const io_request* request)
{
	IOBuffer* buffer = request->Buffer();
	if (!request->IsWrite() || !buffer->IsPhysical()
		|| sZeroPage == (phys_addr_t)-1 || request->Length() == 0) {
		return false;
	}

	generic_size_t remaining = request->Length();
	for (size_t i = 0; i < buffer->VecCount(); i++) {
		const generic_io_vec& vec = buffer->VecAt(i);
		if (vec.base < sZeroPage || vec.base - sZeroPage >= B_PAGE_SIZE
			|| vec.length > B_PAGE_SIZE - (vec.base - sZeroPage)
			|| vec.length > remaining) {
			return false;
		}
		remaining -= vec.length;
	}
	return remaining == 0;
}


static status_t
write_zeros_to_file(struct vnode* vnode, off_t offset,
	size_t* _size)
{
	size_t size = *_size;
	status_t status = B_OK;
	while (size > 0) {
		generic_size_t length = min_c(size, kZeroVecSize);
		generic_io_vec* vecs = sZeroVecs;
		generic_io_vec vec;
		size_t count = kZeroVecCount;
		if (length != kZeroVecSize) {
			if (length > B_PAGE_SIZE) {
				length = ROUNDDOWN(length, B_PAGE_SIZE);
				count = length / B_PAGE_SIZE;
			} else {
				vec.base = sZeroPage;
				vec.length = length;
				vecs = &vec;
				count = 1;
			}
		}

		status = vfs_write_pages(vnode, NULL, offset,
			vecs, count, B_PHYSICAL_IO_REQUEST, &length);
		if (status != B_OK || length == 0)
			break;

		offset += length;
		size -= length;
	}

	*_size = *_size - size;
	return status;
}


static status_t
write_to_file(file_cache_ref* ref, off_t offset, int32 pageOffset,
	addr_t buffer, size_t bufferSize, bool useBuffer,
	vm_page_reservation* reservation, size_t reservePages)
{
	push_access(ref, offset, bufferSize, true);
	ref->cache->Unlock();
	vm_page_unreserve_pages(reservation);

	status_t status = B_OK;

	if (!useBuffer) {
		status = write_zeros_to_file(ref->vnode, offset + pageOffset,
			&bufferSize);
	} else {
		generic_io_vec vec;
		vec.base = buffer;
		vec.length = bufferSize;
		generic_size_t toWrite = bufferSize;
		status = vfs_write_pages(ref->vnode, NULL, offset + pageOffset,
			&vec, 1, 0, &toWrite);
	}

	if (status == B_OK)
		reserve_pages(ref, reservation, reservePages, true);

	ref->cache->Lock();

	if (status == B_OK) {
		status = update_cached_pages(ref, offset + pageOffset, buffer,
			bufferSize, useBuffer, true);
	}
	return status;
}


static inline status_t
satisfy_cache_io(file_cache_ref* ref, cache_func function,
	off_t offset, addr_t buffer, bool useBuffer, int32 &pageOffset,
	size_t bytesLeft, size_t &reservePages, off_t &lastOffset,
	addr_t &lastBuffer, int32 &lastPageOffset, size_t &lastLeft,
	size_t &lastReservedPages, vm_page_reservation* reservation)
{
	if (lastBuffer == buffer)
		return B_OK;

	size_t requestSize = buffer - lastBuffer;
	reservePages = min_c(MAX_IO_VECS, (lastLeft - requestSize
		+ lastPageOffset + B_PAGE_SIZE - 1) >> PAGE_SHIFT);

	status_t status = function(ref, lastOffset, lastPageOffset,
		lastBuffer, requestSize, useBuffer, reservation, reservePages);
	if (status == B_OK) {
		lastReservedPages = reservePages;
		lastBuffer = buffer;
		lastLeft = bytesLeft;
		lastOffset = offset;
		lastPageOffset = 0;
		pageOffset = 0;
	}
	return status;
}


/*!	Copies a few bytes of a cached page to the buffer. The cache must be locked
	and is unlocked. The start of each program and library is read by everybody
	who starts it: this way the page is not busy meanwhile, so that nobody has to
	wait for it, and the cache is locked only once.
	(Not inlined, for the size of the stack frame.)
*/
static __attribute__((noinline)) status_t
read_few_bytes_and_unlock(VMCache* cache, vm_page* page, int32 pageOffset,
	addr_t buffer, size_t bytes)
{
	ASSERT(bytes <= kFewBytes);

	// The buffer could be a mapping of this very file, so that it can't be
	// accessed with the cache locked.
	char copy[kFewBytes];
	status_t status = vm_memcpy_from_physical(copy,
		(phys_addr_t)page->PhysicalPageNumber() * B_PAGE_SIZE + pageOffset,
		bytes, false);
	vm_page_mark_cached_page_used(page);
	cache->Unlock();

	if (status != B_OK)
		return status;
	if (IS_USER_ADDRESS(buffer))
		return user_memcpy((void*)buffer, copy, bytes);
	memcpy((void*)buffer, copy, bytes);
	return B_OK;
}


static status_t
do_cache_io(void* _cacheRef, off_t offset, addr_t buffer,
	size_t* _size, bool doWrite)
{
	if (_cacheRef == NULL)
		panic("cache_io() called with NULL ref!\n");

	file_cache_ref* ref = (file_cache_ref*)_cacheRef;
	VMCache* cache = ref->cache;

	const bool useBuffer = buffer != 0;
	const off_t startOffset = offset;
	const size_t size = *_size;

	TRACE(("cache_io(ref = %p, offset = %lld, buffer = %p, size = %lu, %s)\n",
		ref, offset, (void*)buffer, size, doWrite ? "write" : "read"));

	int32 pageOffset = offset & (B_PAGE_SIZE - 1);
	offset -= pageOffset;

	// "offset" and "lastOffset" are always aligned to B_PAGE_SIZE,
	// the "last*" variables always point to the end of the last
	// satisfied request part

	const uint32 kMaxChunkSize = MAX_IO_VECS * B_PAGE_SIZE;

	size_t lastReservedPages = min_c(MAX_IO_VECS, (pageOffset + size
		+ B_PAGE_SIZE - 1) >> PAGE_SHIFT);
	vm_page_reservation reservation;
	reserve_pages(ref, &reservation, lastReservedPages, doWrite);
	CObjectDeleter<vm_page_reservation, void, vm_page_unreserve_pages>
		pagesUnreserver(&reservation);

	AutoLocker<VMCache> locker(cache);

	ModifiedPageQueue* modifiedQueue = NULL;
	if (doWrite) {
		modifiedQueue = cache->ModifiedQueue();
		if (modifiedQueue == NULL)
			modifiedQueue = vm_page_default_modified_queue();
	}

	size_t bytesLeft = size, lastLeft = size;
	int32 lastPageOffset = pageOffset;
	addr_t lastBuffer = buffer;
	off_t lastOffset = offset;
	size_t reservePages = 0;
	size_t pagesProcessed = 0;
	cache_func function = NULL;

	auto partial = [&](status_t error) -> status_t {
		if (lastOffset > startOffset) {
			// don't return the error, but treat this as a partial read/write
			*_size = lastOffset - startOffset;

			// unless cache_io() can retry the rest: a fault on the buffer
			// may have failed only because it could not wait for a page
			if (error == B_BUSY || error == B_BAD_ADDRESS)
				return error;
			return B_OK;
		}

		return error;
	};

	status_t status = B_OK;
	while (bytesLeft > 0) {
		// periodic rechecks
		if ((pagesProcessed % MAX_IO_VECS) == 0) {
			// Re-evaluate the low memory situation and select the
			// read/write hook accordingly
			if (size >= BYPASS_IO_SIZE
				&& low_resource_state(B_KERNEL_RESOURCE_PAGES)
					!= B_NO_LOW_RESOURCE) {
				// In low memory situations we bypass the cache beyond a
				// certain I/O size.
				function = doWrite ? write_to_file : read_from_file;

				// But not when the file is mapped shared: a page that is read
				// from the disk and changed through the mapping while we write
				// could be written, too, and overwrite our data.
				if (doWrite && !cache->areas.IsEmpty())
					function = write_to_cache;
			} else
				function = doWrite ? write_to_cache : read_into_cache;

			if (doWrite) {
				// Make sure there's enough space in the modified queue for the
				// next set of pages. The situation can change while we have locks
				// released, but since the modified quota is "best effort" anyway
				// as mapped pages may be modified at any time, that's acceptable.
				page_num_t toModified = 0;
				for (size_t i = 0; i < bytesLeft && i < (B_PAGE_SIZE * MAX_IO_VECS);
						i += B_PAGE_SIZE) {
					vm_page* page = cache->LookupPage(offset + i);
					if (page == NULL || page->State() != PAGE_STATE_MODIFIED)
						toModified++;
				}

				// The wait unlocks the cache. Write the pages we found missing
				// so far first: a page fault through a mapping of the file
				// could insert a page among them meanwhile, and
				// write_to_cache() would then insert a second page at that
				// offset.
				status = satisfy_cache_io(ref, function, offset,
					buffer, useBuffer, pageOffset, bytesLeft, reservePages,
					lastOffset, lastBuffer, lastPageOffset, lastLeft,
					lastReservedPages, &reservation);
				if (status != B_OK)
					return partial(status);

				// Not for ever, though: our caller usually holds locks of
				// its file system (BFS its journal, for a write that grows
				// the file), and the pages over the quota may need one of
				// those to go away. After a while this write goes ahead.
				locker.Unlock();
				status = modifiedQueue->WaitIfOverQuota(toModified,
					kModifiedQuotaTimeout, B_CAN_INTERRUPT | B_RELATIVE_TIMEOUT);
				locker.Lock();
				if (status == B_TIMED_OUT)
					status = B_OK;
				if (status != B_OK)
					return partial(status);
			}
		}

		// check if this page is already in memory
		vm_page* page = cache->LookupPage(offset);
		if (page != NULL) {
			// The page may be busy - since we need to unlock the cache sometime
			// in the near future, we need to satisfy the request of the pages
			// we didn't get yet (to make sure no one else interferes in the
			// meantime).
			status = satisfy_cache_io(ref, function, offset,
				buffer, useBuffer, pageOffset, bytesLeft, reservePages,
				lastOffset, lastBuffer, lastPageOffset, lastLeft,
				lastReservedPages, &reservation);
			if (status != B_OK)
				return status;

			// Since satisfy_cache_io() unlocks the cache, we need to look up
			// the page again.
			page = cache->LookupPage(offset);
			if (page != NULL && page->busy) {
				cache->WaitForPageEvents(page, PAGE_EVENT_NOT_BUSY, true);
				continue;
			}
		}

		if (page != NULL && !doWrite && useBuffer && bytesLeft <= kFewBytes
			&& bytesLeft <= size_t(B_PAGE_SIZE - pageOffset)) {
			// a small read, or the end of a larger one
			locker.Detach();
			status = read_few_bytes_and_unlock(cache, page, pageOffset, buffer,
				bytesLeft);
			return status == B_OK ? B_OK : partial(status);
		}

		if (page != NULL && !doWrite && useBuffer) {
			// A read copies a run of cached pages with one round trip of the
			// cache's lock: one page at a time, concurrent readers of the
			// file queue up on the lock, and that costs them more than the
			// copying.
			vm_page* run[COPY_RUN_PAGES];
			size_t runCount = 0;
			{
				const size_t maxRun = min_c((size_t)COPY_RUN_PAGES,
					MAX_IO_VECS - pagesProcessed % MAX_IO_VECS);
				off_t runOffset = offset;
				int32 runPageOffset = pageOffset;
				size_t runLeft = bytesLeft;
				vm_page* next = page;
				while (true) {
					// (the page is not busy: marked busy, it stays ours while
					// the cache is unlocked)
					next->busy = true;
					run[runCount++] = next;

					const size_t bytes = min_c(
						size_t(B_PAGE_SIZE - runPageOffset), runLeft);
					if (runLeft <= bytes || runCount == maxRun)
						break;
					runLeft -= bytes;
					runOffset += B_PAGE_SIZE;
					runPageOffset = 0;

					next = cache->LookupPage(runOffset);
					if (next == NULL || next->busy)
						break;
				}
			}
			locker.Unlock();

			const bool userBuffer = IS_USER_ADDRESS(buffer);
			size_t copied = 0;
			{
				addr_t copyBuffer = buffer;
				size_t copyLeft = bytesLeft;
				int32 copyPageOffset = pageOffset;
				for (; copied < runCount; copied++) {
					const size_t bytes = min_c(
						size_t(B_PAGE_SIZE - copyPageOffset), copyLeft);
					status = vm_memcpy_from_physical((void*)copyBuffer,
						(phys_addr_t)run[copied]->PhysicalPageNumber()
							* B_PAGE_SIZE + copyPageOffset, bytes, userBuffer);
					if (status != B_OK)
						break;
					copyBuffer += bytes;
					copyLeft -= bytes;
					copyPageOffset = 0;
				}
			}

			locker.Lock();

			for (size_t i = 0; i < runCount; i++) {
				vm_page* runPage = run[i];
				cache->MarkPageUnbusy(runPage);

				vm_page_mark_cached_page_used(runPage);
			}

			// what was copied, accounted for as page by page below
			for (size_t i = 0; i < copied; i++) {
				const size_t bytes = min_c(size_t(B_PAGE_SIZE - pageOffset),
					bytesLeft);
				if (bytesLeft <= bytes)
					return B_OK;
				buffer += bytes;
				bytesLeft -= bytes;
				pageOffset = 0;
				offset += B_PAGE_SIZE;
				pagesProcessed++;
			}
			lastBuffer = buffer;
			lastLeft = bytesLeft;
			lastOffset = offset;
			lastPageOffset = pageOffset;

			if (status != B_OK)
				return partial(status);

			if ((lastOffset + (off_t)lastLeft)
					> ref->VnodeCache()->ValidEnd()) {
				// Someone else must've shrunk the cache.
				if (lastOffset > startOffset)
					*_size = lastOffset - startOffset;
				else
					*_size = 0;
				return B_OK;
			}
			continue;
		}

		size_t bytesInPage = min_c(size_t(B_PAGE_SIZE - pageOffset), bytesLeft);

		TRACE(("lookup page from offset %lld: %p, size = %lu, pageOffset "
			"= %lu\n", offset, page, bytesLeft, pageOffset));

		if (page != NULL) {
			if (doWrite || useBuffer) {
				// Since the following user_mem{cpy,set}() might cause a page
				// fault, which in turn might cause pages to be reserved, we
				// need to unlock the cache temporarily to avoid a potential
				// deadlock. To make sure that our page doesn't go away, we mark
				// it busy for the time.
				page->busy = true;
				locker.Unlock();

				// copy the contents of the page already in memory
				phys_addr_t pageAddress
					= (phys_addr_t)page->PhysicalPageNumber() * B_PAGE_SIZE
						+ pageOffset;
				bool userBuffer = IS_USER_ADDRESS(buffer);
				if (doWrite) {
					if (useBuffer) {
						status = vm_memcpy_to_physical(pageAddress, (void*)buffer,
							bytesInPage, userBuffer);
					} else {
						vm_memset_physical(pageAddress, 0, bytesInPage);
					}
				} else if (useBuffer) {
					status = vm_memcpy_from_physical((void*)buffer, pageAddress,
						bytesInPage, userBuffer);
				}

				locker.Lock();

				if (doWrite) {
					DEBUG_PAGE_ACCESS_START(page);

					page->modified = true;

					if (page->State() != PAGE_STATE_MODIFIED)
						vm_page_set_state(page, PAGE_STATE_MODIFIED);

					DEBUG_PAGE_ACCESS_END(page);

					if (status == B_OK) {
						ref->VnodeCache()->DataAdded(offset + pageOffset
							+ (off_t)bytesInPage);
					}
				}

				cache->MarkPageUnbusy(page);
			}

			if (!doWrite) {
				vm_page_mark_cached_page_used(page);
			} else if (page->State() == PAGE_STATE_MODIFIED) {
				// Requeue the page, so that those that are written to again
				// and again are written back after the others.
				DEBUG_PAGE_ACCESS_START(page);
				vm_page_requeue(page, true, NULL);
				DEBUG_PAGE_ACCESS_END(page);
			}

			if (status != B_OK)
				return partial(status);

			if (bytesLeft <= bytesInPage) {
				// we've read the last page, so we're done!
				return B_OK;
			}

			// prepare a potential gap request
			lastBuffer = buffer + bytesInPage;
			lastLeft = bytesLeft - bytesInPage;
			lastOffset = offset + B_PAGE_SIZE;
			lastPageOffset = 0;
		}

		// (a read must not get to what a write is just adding, either)
		if (doWrite
			? lastOffset + (off_t)lastLeft > cache->virtual_end
			: lastOffset + lastPageOffset + (off_t)lastLeft
				> ref->VnodeCache()->ValidEnd()) {
			// Someone else must've shrunk the cache.
			if (lastOffset > startOffset)
				*_size = lastOffset - startOffset;
			else
				*_size = 0;
			return B_OK;
		}

		if (bytesLeft <= bytesInPage)
			break;

		buffer += bytesInPage;
		bytesLeft -= bytesInPage;
		pageOffset = 0;
		offset += B_PAGE_SIZE;
		pagesProcessed++;

		if (buffer - lastBuffer + lastPageOffset >= kMaxChunkSize) {
			status = satisfy_cache_io(ref, function, offset,
				buffer, useBuffer, pageOffset, bytesLeft, reservePages,
				lastOffset, lastBuffer, lastPageOffset, lastLeft,
				lastReservedPages, &reservation);
			if (status != B_OK)
				return partial(status);
		}
	}

	// fill the last remaining bytes of the request (either write or read)

	status = function(ref, lastOffset, lastPageOffset, lastBuffer,
		lastLeft, useBuffer, &reservation, 0);
	if (status != B_OK)
		return partial(status);
	return B_OK;
}


static status_t
cache_io(void* ref, off_t offset, addr_t buffer,
	size_t* _size, bool doWrite)
{
	const size_t originalSize = *_size;

	thread_get_current_thread()->page_fault_waits_allowed--;
	status_t status = do_cache_io(ref, offset, buffer, _size, doWrite);
	thread_get_current_thread()->page_fault_waits_allowed++;

	if (status == B_BUSY || status == B_BAD_ADDRESS) {
		// This likely (B_BUSY) means, or could (B_BAD_ADDRESS) mean, that the
		// fault handler would've needed to wait for a page, but we can't allow
		// that here because it could be one of our pages that it would've
		// waited on, which would cause a deadlock. So, we temporarily lock
		// the memory before retrying.
		off_t retryOffset = offset;
		addr_t retryBuffer = buffer;
		size_t retrySize = originalSize;
		if (*_size != originalSize) {
			retryOffset += *_size;
			retryBuffer += *_size;
			retrySize -= *_size;
		} else {
			*_size = 0;
		}

		// Lock and retry one chunk at a time, the same size do_cache_io()
		// works in: wired pages can't be paged out, so wiring all of a large
		// request at once could take every free page and leave us waiting
		// for one that never comes.
		const uint32 lockFlags = doWrite ? 0 : B_READ_DEVICE;
		const size_t kMaxRetryChunk = MAX_IO_VECS * B_PAGE_SIZE;

		status = B_OK;
		while (retrySize > 0) {
			const size_t lockSize = min_c(retrySize, kMaxRetryChunk);
			status = lock_memory((void*)retryBuffer, lockSize, lockFlags);
			if (status != B_OK) {
				if (status != B_NO_MEMORY) {
					// The buffer cannot be used (e.g. it is read-only, and we
					// are reading). Report that like any other bad buffer.
					status = B_BAD_ADDRESS;
				}
				break;
			}

			size_t chunkDone = lockSize;
			thread_get_current_thread()->page_fault_waits_allowed--;
			status = do_cache_io(ref, retryOffset, retryBuffer, &chunkDone,
				doWrite);
			thread_get_current_thread()->page_fault_waits_allowed++;

			unlock_memory((void*)retryBuffer, lockSize, lockFlags);

			if (status != B_OK && chunkDone == lockSize) {
				// do_cache_io() leaves the size alone when it made no progress
				chunkDone = 0;
			}

			*_size += chunkDone;
			retryOffset += chunkDone;
			retryBuffer += chunkDone;
			retrySize -= chunkDone;

			// stop on an error or a short transfer (end of file)
			if (status != B_OK || chunkDone < lockSize)
				break;
		}

		if (status != B_OK && *_size != 0)
			return B_OK;
	}

	return status;
}


/*!	After a write to a file whose cache is disabled: only mappings use its pages
	then, but they shall see the new contents as well.
	\param mayBeModified What may_have_modified_pages() said before the write:
		if so, the old contents of a page may have been on their way to the disk
		while we wrote, and may have got there last. Who reads the file without
		the cache would see them, so these pages are written again before the
		write is over. Usually, there are none, and nothing to write.
*/
static status_t
update_mapped_pages(file_cache_ref* ref, off_t offset, addr_t buffer,
	size_t size, bool mayBeModified)
{
	const bool useBuffer = buffer != 0;
	const uint32 firstPage = offset >> PAGE_SHIFT;
	const uint32 endPage = (offset + (off_t)size + B_PAGE_SIZE - 1)
		>> PAGE_SHIFT;
	Thread* thread = thread_get_current_thread();

	status_t status = B_OK;
	while (status == B_OK && size > 0) {
		const size_t chunk = min_c(size, (size_t)MAX_IO_VECS * B_PAGE_SIZE);

		// As in cache_io(): the buffer may be a mapping of the very page that
		// is busy while we copy to it.
		bool locked = false;
		while (true) {
			ref->cache->Lock();
			thread->page_fault_waits_allowed--;
			mayBeModified |= ref->cache->MayHaveModifiedPages();
			status = update_cached_pages(ref, offset, buffer, chunk, useBuffer,
				mayBeModified);
			thread->page_fault_waits_allowed++;
			ref->cache->Unlock();

			if (locked || !useBuffer
				|| (status != B_BUSY && status != B_BAD_ADDRESS)) {
				break;
			}
			status = lock_memory((void*)buffer, chunk, 0);
			if (status != B_OK)
				break;
			locked = true;
		}
		if (locked)
			unlock_memory((void*)buffer, chunk, 0);

		buffer += chunk;
		offset += chunk;
		size -= chunk;
	}

	if (status == B_OK && mayBeModified) {
		// (If this fails, the pages stay modified, and are written later.)
		AutoLocker<VMCache> _(ref->cache);
		vm_page_write_modified_page_range(ref->cache, firstPage, endPage, true);
	}
	return status;
}


/*!	Whether the cache of a file may have pages that are not on disk yet, or are
	just being written.
*/
static bool
may_have_modified_pages(file_cache_ref* ref)
{
	AutoLocker<VMCache> _(ref->cache);
	ref->cache->CheckMappingsMayBeModified();
	return ref->cache->page_count > 0 && ref->cache->MayHaveModifiedPages();
}


static status_t
file_cache_control(const char* subsystem, uint32 function, void* buffer,
	size_t bufferSize)
{
	switch (function) {
		case CACHE_CLEAR:
			// ToDo: clear the cache
			dprintf("cache_control: clear cache!\n");
			return B_OK;

		case CACHE_SET_MODULE:
		{
			cache_module_info* module = sCacheModule;

			// unset previous module

			if (sCacheModule != NULL) {
				sCacheModule = NULL;
				snooze(100000);	// 0.1 secs
				put_module(module->info.name);
			}

			// get new module, if any

			if (buffer == NULL)
				return B_OK;

			char name[B_FILE_NAME_LENGTH];
			if (!IS_USER_ADDRESS(buffer)
				|| user_strlcpy(name, (char*)buffer,
						B_FILE_NAME_LENGTH) < B_OK)
				return B_BAD_ADDRESS;

			if (strncmp(name, CACHE_MODULES_NAME, strlen(CACHE_MODULES_NAME)))
				return B_BAD_VALUE;

			dprintf("cache_control: set module %s!\n", name);

			status_t status = get_module(name, (module_info**)&module);
			if (status == B_OK)
				sCacheModule = module;

			return status;
		}
	}

	return B_BAD_HANDLER;
}


//	#pragma mark - private kernel API


/*!	Reads the pages of the range that are not in the cache yet, without
	waiting for them. With \a readAhead, it does not wait for free pages
	either, and gives up when they are short.
	The caller must hold a reference to the cache, but not its lock.
*/
static void
prefetch_range(file_cache_ref* ref, off_t offset, size_t size, bool readAhead)
{
	VMCache* cache = ref->cache;
	const off_t fileSize = ref->VnodeCache()->ValidEnd();
	if (size == 0 || offset >= fileSize)
		return;
	if ((off_t)(offset + size) > fileSize)
		size = fileSize - offset;

	// "offset" and "end" are always aligned to B_PAGE_SIZE
	const off_t end = ROUNDUP(offset + (off_t)size, B_PAGE_SIZE);
	offset = ROUNDDOWN(offset, B_PAGE_SIZE);

	if (readAhead
		&& low_resource_state(B_KERNEL_RESOURCE_PAGES) != B_NO_LOW_RESOURCE) {
		return;
	}

	cache->Lock();

	// Count the pages that are missing: read ahead mostly finds its window
	// cached when the file is.
	const page_num_t firstPage = offset >> PAGE_SHIFT;
	const page_num_t endPage = end >> PAGE_SHIFT;
	page_num_t missing = 0;
	page_num_t expected = firstPage;
	VMCachePagesTree::Iterator it = cache->pages.GetIterator(firstPage, true,
		true);
	while (vm_page* page = it.Next()) {
		if (page->cache_offset >= endPage)
			break;
		missing += page->cache_offset - expected;
		expected = page->cache_offset + 1;
	}
	missing += endPage - expected;

	// Don't do anything if we don't have the resources left, or (when asked
	// to prefetch) the cache already contains more than 2/3 of its pages.
	// (Reading ahead may take cached pages, as long as memory is not short.)
	if (missing == 0
		|| (!readAhead
			&& (vm_page_num_unused_pages() < 2 * missing
				|| (3 * cache->page_count) > (2 * fileSize / B_PAGE_SIZE)))) {
		cache->Unlock();
		return;
	}
	cache->Unlock();

	vm_page_reservation reservation;
	if (readAhead) {
		if (!vm_page_try_reserve_pages(&reservation, missing,
				VM_PRIORITY_USER)) {
			return;
		}
	} else
		vm_page_reserve_pages(&reservation, missing, VM_PRIORITY_USER);

	cache->Lock();

	off_t pos = offset;
	page_num_t reserved = missing;
	while (pos < end && reserved > 0) {
		// (the file may have been truncated while the cache was not locked)
		const off_t validEnd = ref->VnodeCache()->ValidEnd();
		if (pos >= validEnd)
			break;

		// skip what is in memory already
		if (cache->LookupPage(pos) != NULL) {
			pos += B_PAGE_SIZE;
			continue;
		}

		// a run of missing pages; read ahead keeps runs at a size that the
		// reader can start on early
		const off_t runStart = pos;
		size_t runSize = 0;
		size_t maxRun = reserved * B_PAGE_SIZE;
		if (readAhead)
			maxRun = min_c(maxRun, (size_t)READ_AHEAD_CHUNK);
		while (pos < end && pos < validEnd && runSize < maxRun
			&& cache->LookupPage(pos) == NULL) {
			runSize += B_PAGE_SIZE;
			pos += B_PAGE_SIZE;
		}

		PrecacheIO* io = new(std::nothrow) PrecacheIO(ref, runStart, runSize);
		if (io == NULL || io->Prepare(&reservation) != B_OK) {
			cache->Unlock();
			delete io;
			cache->Lock();
			break;
		}
		reserved -= runSize / B_PAGE_SIZE;

		// we must not have the cache locked during I/O
		cache->Unlock();
		const bool completedInline = io->ReadAsync();
		cache->Lock();

		if (readAhead) {
			if (!completedInline)
				atomic_set(&ref->read_ahead_inline, 0);
			else if (atomic_get(&ref->read_ahead_inline) < 2)
				atomic_add(&ref->read_ahead_inline, 1);
		}
	}

	cache->Unlock();
	vm_page_unreserve_pages(&reservation);
}


static inline uint32
read_ahead_initial_window(size_t size, uint32 maxWindow)
{
	size_t window = ROUNDUP(size, B_PAGE_SIZE);
	window = window <= READ_AHEAD_INITIAL / 4 ? window * 4 : window * 2;
	return min_c(max_c(window, (size_t)READ_AHEAD_INITIAL / 8),
		(size_t)maxWindow);
}


static inline uint32
read_ahead_next_window(uint32 window, uint32 maxWindow)
{
	window = window < maxWindow / 16 ? window * 4 : window * 2;
	return min_c(window, maxWindow);
}


/*!	Recognizes sequential reads of the file, and reads the data they will
	want next before they ask for it: a window that grows from what the
	reader asks for to READ_AHEAD_MAX, always one ahead of the reader.
	Called after the read itself, which stays a synchronous read where it
	has to read: quicker for a single read, and for a small file read whole.
*/
static void
read_ahead(file_cache_ref* ref, off_t offset, size_t size)
{
	VMCache* cache = ref->cache;
	const off_t end = offset + size;

	off_t start = 0;
	off_t length = 0;

	InterruptsSpinLocker locker(ref->read_ahead_lock);

	read_ahead_stream* stream = NULL;
	read_ahead_stream* oldest = &ref->read_ahead[0];
	const uint32 now = ++ref->read_ahead_clock;
	for (int32 i = 0; i < READ_AHEAD_STREAMS; i++) {
		read_ahead_stream& candidate = ref->read_ahead[i];
		// the read follows the last one, maybe again starting in its last
		// page
		if (candidate.next != 0 && offset <= candidate.next
			&& offset + B_PAGE_SIZE > candidate.next) {
			stream = &candidate;
			break;
		}
		if (now - candidate.used > now - oldest->used)
			oldest = &candidate;
	}

	if (stream == NULL) {
		// the least recently used stream makes room
		stream = oldest;
		stream->window = 0;
		stream->end = 0;
		if (offset != 0) {
			// Wait for the second read to see whether this is sequential;
			// reads at the start of the file usually are.
			stream->next = end;
			stream->used = now;
			return;
		}
	}
	stream->used = now;

	// What is read synchronously keeps the reader waiting: less of that.
	const uint32 maxWindow = atomic_get(&ref->read_ahead_inline) >= 2
		? READ_AHEAD_INITIAL : READ_AHEAD_MAX;

	if (stream->window == 0) {
		// the stream begins: the first window follows the read
		stream->window = read_ahead_initial_window(size, maxWindow);
		start = ROUNDUP(end, B_PAGE_SIZE);
		stream->end = start + stream->window;
		length = stream->window;
	} else if (end > stream->end - (off_t)stream->window) {
		// the reader got to the latest window (or past it): the next one
		stream->window = read_ahead_next_window(stream->window, maxWindow);
		start = max_c(stream->end, ROUNDUP(end, B_PAGE_SIZE));
		stream->end = start + stream->window;
		length = stream->window;
	}
	stream->next = end;

	locker.Unlock();

	if (length > 0 && start < cache->virtual_end)
		prefetch_range(ref, start, length, true);
			// (looks closer at where the file ends)
}


extern "C" void
cache_prefetch_vnode(struct vnode* vnode, off_t offset, size_t size)
{
	if (size == 0)
		return;

	VMCache* cache;
	if (vfs_get_vnode_cache(vnode, &cache, false) != B_OK)
		return;

	// A file system layer may have its own on top of the file's, and not show
	// all of the file any more.
	VMCache* fileCache = cache;
	off_t end = INT64_MAX;
	while (fileCache != NULL && fileCache->type != CACHE_TYPE_VNODE) {
		end = min_c(end, fileCache->source_end);
		fileCache = fileCache->source;
	}
	if (fileCache == NULL || offset >= end) {
		cache->ReleaseRef();
		return;
	}

	file_cache_ref* ref = ((VMVnodeCache*)fileCache)->FileCacheRef();
	if (ref != NULL) {
		prefetch_range(ref, offset, (size_t)min_c((off_t)size, end - offset),
			false);
	}

	cache->ReleaseRef();
}


extern "C" void
cache_prefetch(dev_t mountID, ino_t vnodeID, off_t offset, size_t size)
{
	// ToDo: schedule prefetch

	TRACE(("cache_prefetch(vnode %ld:%lld)\n", mountID, vnodeID));

	// get the vnode for the object, this also grabs a ref to it
	struct vnode* vnode;
	if (vfs_get_vnode(mountID, vnodeID, true, &vnode) != B_OK)
		return;

	cache_prefetch_vnode(vnode, offset, size);
	vfs_put_vnode(vnode);
}


extern "C" void
cache_node_opened(struct vnode* vnode, VMCache* cache,
	dev_t mountID, ino_t parentID, ino_t vnodeID, const char* name)
{
	if (sCacheModule == NULL || sCacheModule->node_opened == NULL)
		return;

	off_t size = -1;
	if (cache != NULL && cache->type == CACHE_TYPE_VNODE) {
		file_cache_ref* ref = ((VMVnodeCache*)cache)->FileCacheRef();
		if (ref != NULL)
			size = cache->virtual_end;
	}

	sCacheModule->node_opened(vnode, mountID, parentID, vnodeID, name,
		size);
}


extern "C" void
cache_node_closed(struct vnode* vnode, VMCache* cache,
	dev_t mountID, ino_t vnodeID)
{
	if (sCacheModule == NULL || sCacheModule->node_closed == NULL)
		return;

	int32 accessType = 0;
	if (cache != NULL && cache->type == CACHE_TYPE_VNODE) {
		// ToDo: set accessType
	}

	sCacheModule->node_closed(vnode, mountID, vnodeID, accessType);
}


extern "C" void
cache_node_launched(size_t argCount, char*  const* args)
{
	if (sCacheModule == NULL || sCacheModule->node_launched == NULL)
		return;

	sCacheModule->node_launched(argCount, args);
}


extern "C" status_t
file_cache_init_post_boot_device(void)
{
	// A cache module (as file_cache/launch_speedup/v1, which no image
	// includes) is only looked for when the kernel settings name one, with
	// "file_cache_module <name>"
	void* handle = load_driver_settings("kernel");
	if (handle == NULL)
		return B_OK;

	// Like CACHE_SET_MODULE, only accept a cache module: any other module
	// would be called through the cache hooks
	const char* name = get_driver_parameter(handle, "file_cache_module", NULL,
		NULL);
	if (name != NULL) {
		if (strncmp(name, CACHE_MODULES_NAME, strlen(CACHE_MODULES_NAME)) != 0)
			dprintf("file_cache: %s is not a cache module\n", name);
		else if (get_module(name, (module_info**)&sCacheModule) == B_OK)
			dprintf("file_cache: using cache module %s\n", name);
	}

	unload_driver_settings(handle);
	return B_OK;
}


extern "C" status_t
file_cache_init(void)
{
	// allocate a clean page we can use for writing zeroes
	vm_page_reservation reservation;
	vm_page_reserve_pages(&reservation, 1, VM_PRIORITY_SYSTEM);
	vm_page* page = vm_page_allocate_page(&reservation,
		PAGE_STATE_WIRED | VM_PAGE_ALLOC_CLEAR);
	vm_page_unreserve_pages(&reservation);

	sZeroPage = (phys_addr_t)page->PhysicalPageNumber() * B_PAGE_SIZE;

	for (uint32 i = 0; i < kZeroVecCount; i++) {
		sZeroVecs[i].base = sZeroPage;
		sZeroVecs[i].length = B_PAGE_SIZE;
	}

	register_generic_syscall(CACHE_SYSCALLS, file_cache_control, 1, 0);
	return B_OK;
}


//	#pragma mark - public FS API


extern "C" void*
file_cache_create(dev_t mountID, ino_t vnodeID, off_t size)
{
	TRACE(("file_cache_create(mountID = %ld, vnodeID = %lld, size = %lld)\n",
		mountID, vnodeID, size));

	file_cache_ref* ref = new file_cache_ref;
	if (ref == NULL)
		return NULL;

	memset(ref->last_access, 0, sizeof(ref->last_access));
	ref->last_access_index = 0;
	ref->disabled_count = 0;
	ref->read_ahead_inline = 0;
	B_INITIALIZE_SPINLOCK(&ref->read_ahead_lock);
	ref->read_ahead_clock = 0;
	memset(ref->read_ahead, 0, sizeof(ref->read_ahead));

	// TODO: delay VMCache creation until data is
	//	requested/written for the first time? Listing lots of
	//	files in Tracker (and elsewhere) could be slowed down.
	//	Since the file_cache_ref itself doesn't have a lock,
	//	we would need to "rent" one during construction, possibly
	//	the vnode lock, maybe a dedicated one.
	//	As there shouldn't be too much contention, we could also
	//	use atomic_test_and_set(), and free the resources again
	//	when that fails...

	// Get the vnode for the object
	// (note, this does not grab a reference to the node)
	if (vfs_lookup_vnode(mountID, vnodeID, &ref->vnode) != B_OK)
		goto err1;

	// Gets (usually creates) the cache for the node
	if (vfs_get_vnode_cache(ref->vnode, &ref->cache, true) != B_OK)
		goto err1;

	ref->cache->virtual_end = size;
	((VMVnodeCache*)ref->cache)->SetFileCacheRef(ref);
	return ref;

err1:
	delete ref;
	return NULL;
}


extern "C" void
file_cache_delete(void* _cacheRef)
{
	file_cache_ref* ref = (file_cache_ref*)_cacheRef;

	if (ref == NULL)
		return;

	TRACE(("file_cache_delete(ref = %p)\n", ref));

	ref->cache->ReleaseRef();
	delete ref;
}


extern "C" void
file_cache_enable(void* _cacheRef)
{
	file_cache_ref* ref = (file_cache_ref*)_cacheRef;

	AutoLocker<VMCache> _(ref->cache);

	if (ref->disabled_count == 0) {
		panic("Unbalanced file_cache_enable()!");
		return;
	}

	ref->disabled_count--;
}


extern "C" status_t
file_cache_disable(void* _cacheRef)
{
	// TODO: This function only removes all pages from the cache and prevents
	// that the file cache functions add any new ones until re-enabled. The
	// VM (on page fault) can still add pages, if the file is mmap()ed. We
	// should mark the cache to prevent shared mappings of the file and fix
	// the page fault code to deal correctly with private mappings (i.e. only
	// insert pages in consumer caches).

	file_cache_ref* ref = (file_cache_ref*)_cacheRef;

	AutoLocker<VMCache> _(ref->cache);

	// If already disabled, there's nothing for us to do.
	if (ref->disabled_count > 0) {
		ref->disabled_count++;
		return B_OK;
	}

	// The file cache is not yet disabled. We need to evict all cached pages.
	status_t error = ref->cache->FlushAndRemoveAllPages();
	if (error != B_OK)
		return error;

	ref->disabled_count++;
	return B_OK;
}


extern "C" bool
file_cache_is_enabled(void* _cacheRef)
{
	file_cache_ref* ref = (file_cache_ref*)_cacheRef;
	AutoLocker<VMCache> _(ref->cache);

	return ref->disabled_count == 0;
}


extern "C" status_t
file_cache_set_size(void* _cacheRef, off_t newSize)
{
	file_cache_ref* ref = (file_cache_ref*)_cacheRef;

	TRACE(("file_cache_set_size(ref = %p, size = %lld)\n", ref, newSize));

	if (ref == NULL)
		return B_OK;

	VMCache* cache = ref->cache;
	AutoLocker<VMCache> _(cache);

	const bool truncated = newSize < cache->virtual_end;
	status_t status = cache->Resize(newSize, VM_PRIORITY_USER);
		// Note, the priority doesn't really matter, since this cache doesn't
		// reserve any memory.
	if (truncated)
		ref->VnodeCache()->Truncated();
	return status;
}


/*!	For a file system that makes a file longer, whose new blocks hold something
	else until the data has been written: called with the old size before
	file_cache_set_size(). The new part does not exist for anybody then, up to
	where it has been filled with file_cache_write(), which has to be done from
	its beginning to its end. A read ends there, a page fault behind it fails.
	When everything is filled, or the file has its old size again, this must be
	called with INT64_MAX.
	The file system must not let any other write happen meanwhile.
*/
extern "C" void
file_cache_set_valid_end(void* _cacheRef, off_t end)
{
	file_cache_ref* ref = (file_cache_ref*)_cacheRef;

	if (ref != NULL)
		ref->VnodeCache()->SetValidEnd(end);
}


extern "C" status_t
file_cache_sync(void* _cacheRef)
{
	file_cache_ref* ref = (file_cache_ref*)_cacheRef;
	if (ref == NULL)
		return B_BAD_VALUE;

	return ref->cache->WriteModified();
}


extern "C" status_t
file_cache_read(void* _cacheRef, off_t offset, void* buffer,
	size_t* _size)
{
	file_cache_ref* ref = (file_cache_ref*)_cacheRef;

	TRACE(("file_cache_read(ref = %p, offset = %lld, buffer = %p, size = %lu)\n",
		ref, offset, buffer, *_size));

	// Bounds checking. We do this here so it applies to uncached I/O.
	if (offset < 0)
		return B_BAD_VALUE;
	const size_t requested = *_size;

	for (int32 restarts = 0; ; restarts++) {
		const int32 truncations = ref->VnodeCache()->Truncations();
		const off_t fileSize = ref->VnodeCache()->ValidEnd();
		if (offset >= fileSize || requested == 0) {
			*_size = 0;
			return B_OK;
		}
		*_size = min_c((off_t)requested, fileSize - offset);

		const bool disabled = ref->disabled_count > 0;
		status_t status;
		if (disabled) {
			// Caching is disabled -- read directly from the file.
			generic_io_vec vec;
			vec.base = (addr_t)buffer;
			generic_size_t size = vec.length = *_size;
			status = vfs_read_pages(ref->vnode, NULL, offset, &vec, 1, 0,
				&size);
			*_size = size;
		} else
			status = cache_io(ref, offset, (addr_t)buffer, _size, false);

		if (ref->VnodeCache()->Truncations() != truncations
			&& restarts < kMaxReadRestarts) {
			// The file was truncated meanwhile. What we have may be the zeros
			// behind its new end, or, if it grows again already, what its new
			// blocks held before. And if we have nothing, there may still be
			// something left to read.
			continue;
		}

		if (status == B_OK && !disabled && *_size > 0)
			read_ahead(ref, offset, *_size);
		return status;
	}
}


extern "C" status_t
file_cache_write(void* _cacheRef, off_t offset,
	const void* buffer, size_t* _size)
{
	file_cache_ref* ref = (file_cache_ref*)_cacheRef;

	// We don't do bounds checking here, as we are relying on the
	// file system which called us to already have done that and made
	// adjustments as necessary, unlike in read().

	if (ref->cache->HasRemovedPages()) {
		// The page writer may still have pages from before a truncation. (No
		// lock is needed to look: the file system's keep the truncation and us
		// apart.)
		AutoLocker<VMCache> _(ref->cache);
		ref->cache->WaitForRemovedPages(offset >> PAGE_SHIFT,
			(offset + (off_t)*_size + B_PAGE_SIZE - 1) >> PAGE_SHIFT);
	}

	if (ref->disabled_count > 0) {
		// Caching is disabled -- write directly to the file.
		const bool mayBeModified = may_have_modified_pages(ref);
		if (buffer != NULL) {
			generic_io_vec vec;
			vec.base = (addr_t)buffer;
			generic_size_t size = vec.length = *_size;

			status_t error = vfs_write_pages(ref->vnode, NULL, offset, &vec,
				1, 0, &size);
			*_size = size;
			if (error == B_OK)
				error = update_mapped_pages(ref, offset, vec.base, size,
					mayBeModified);
			return error;
		}
		status_t error = write_zeros_to_file(ref->vnode, offset, _size);
		if (error == B_OK)
			error = update_mapped_pages(ref, offset, 0, *_size, mayBeModified);
		return error;
	}

	status_t status = cache_io(ref, offset,
		(addr_t)const_cast<void*>(buffer), _size, true);

	TRACE(("file_cache_write(ref = %p, offset = %lld, buffer = %p, size = %lu)"
		" = %ld\n", ref, offset, buffer, *_size, status));

	return status;
}
