/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Buffer object memory in 16 KiB aligned runs (agx_memory.h).
 */


#include "agx_memory.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <kernel.h>
#include <lock.h>
#include <util/AutoLock.h>
#include <vm/vm.h>
#include <vm/vm_page.h>
#include <vm/VMArea.h>
#include <vm/VMCache.h>
#include <util/iovec_support.h>


#define TRACE_ALWAYS(x...)	dprintf("apple_agx: " x)


namespace agx {


static const uint64 kUnit = 16 * 1024;		// the GPU's page
static const uint32 kUnitPages = kUnit / B_PAGE_SIZE;

static mutex sLock = MUTEX_INITIALIZER("apple_agx memory");
static uint64 sMaxRun = 2 * 1024 * 1024;
static AgxMemory* sWaiting = NULL;			// freed, still mapped
static AgxMemoryStats sStats;
static page_num_t sSearchHint = 0;			// where the last run ended
// The largest run worth trying: a search that fails walks the whole page
// array (twice: from the hint and from the start), so a size that was not
// found is not tried again for a while; it is probed again two seconds
// later.
static uint64 sRunLimit = 2 * 1024 * 1024;
static bigtime_t sRunLimitSince = 0;
static const bigtime_t kRunLimitProbe = 2000000;

// the lab's fragmentation (agx_memory_fragment())
static vm_page** sHeld = NULL;
static uint64 sHeldCount = 0;


void
agx_memory_init(uint64 maxRun)
{
	maxRun = ROUNDDOWN(maxRun, kUnit);
	if (maxRun < kUnit)
		maxRun = kUnit;
	// a power of two: the halving below lands on 16 KiB
	uint64 run = kUnit;
	while (run * 2 <= maxRun)
		run *= 2;
	sMaxRun = run;
	sRunLimit = run;
}


/*!	A run of \a pages pages, 16 KiB aligned, from the page allocator: from
	where the last one ended first (the allocator searches its page array
	from the start address on), then from the start. \a wait: cached pages
	may be taken, and the reservation waits for memory (only for the
	smallest run: a failed search of that kind is logged by the allocator).
*/
static vm_page*
allocate_run(page_num_t pages, bool wait)
{
	physical_address_restrictions restrictions = {};
	restrictions.alignment = kUnit;
	uint32 flags = PAGE_STATE_WIRED | (wait ? 0 : VM_PAGE_ALLOC_DONT_WAIT);
	vm_page* page = NULL;
	if (sSearchHint != 0) {
		restrictions.low_address = (phys_addr_t)sSearchHint * B_PAGE_SIZE;
		page = vm_page_allocate_page_run(flags, pages, &restrictions,
			VM_PRIORITY_USER);
	}
	if (page == NULL) {
		restrictions.low_address = 0;
		page = vm_page_allocate_page_run(flags, pages, &restrictions,
			VM_PRIORITY_USER);
	}
	if (page != NULL) {
		sSearchHint = page->PhysicalPageNumber() + pages;
		for (page_num_t i = 0; i < pages; i++)
			DEBUG_PAGE_ACCESS_END(&page[i]);
	}
	return page;
}


static void
free_run(phys_addr_t physical, uint64 size)
{
	vm_page* page = vm_lookup_page(physical / B_PAGE_SIZE);
	if (page == NULL) {
		panic("apple_agx: no page for %#" B_PRIxPHYSADDR, physical);
		return;
	}
	for (uint64 i = 0; i < size / B_PAGE_SIZE; i++) {
		DEBUG_PAGE_ACCESS_START(&page[i]);
		vm_page_free(NULL, &page[i]);
	}
}


static void
free_pieces(AgxMemory* memory)
{
	for (uint32 i = 0; i < memory->piece_count; i++)
		free_run(memory->pieces[i].physical, memory->pieces[i].size);
}


status_t
agx_memory_allocate(uint64 size, AgxMemory** _memory)
{
	size = ROUNDUP(size, kUnit);
	if (size == 0)
		return B_BAD_VALUE;
	uint64 maxPieces = size / kUnit;
	MutexLocker locker(sLock);
	sStats.allocations++;

	// at most one piece per unit; the array is cut to size below
	AgxPiece* pieces = (AgxPiece*)malloc(
		min_c(maxPieces, (uint64)4096) * sizeof(AgxPiece));
	uint32 capacity = min_c(maxPieces, (uint64)4096);
	if (pieces == NULL) {
		sStats.failures++;
		return B_NO_MEMORY;
	}
	uint32 count = 0;
	uint64 done = 0;
	if (sRunLimit < sMaxRun && system_time() - sRunLimitSince
			> kRunLimitProbe) {
		sRunLimit *= 2;
		sRunLimitSince = system_time();
	}
	uint64 run = sRunLimit;
	status_t status = B_OK;
	while (done < size) {
		while (run > size - done && run > kUnit)
			run /= 2;
		vm_page* page = allocate_run(run / B_PAGE_SIZE, false);
		if (page == NULL && run == kUnit)
			page = allocate_run(kUnitPages, true);
		if (page == NULL) {
			if (run > kUnit) {
				sStats.run_failures++;
				run /= 2;
				if (run < sRunLimit) {
					sRunLimit = run;
					sRunLimitSince = system_time();
				}
				continue;
			}
			status = B_NO_MEMORY;
			break;
		}
		phys_addr_t physical = (phys_addr_t)page->PhysicalPageNumber()
			* B_PAGE_SIZE;
		if (count > 0 && pieces[count - 1].physical + pieces[count - 1].size
				== physical) {
			// the run after the last one: one piece
			pieces[count - 1].size += run;
		} else {
			if (count == capacity) {
				uint32 newCapacity = min_c((uint64)capacity * 2, maxPieces);
				AgxPiece* grown = (AgxPiece*)realloc(pieces,
					newCapacity * sizeof(AgxPiece));
				if (grown == NULL) {
					free_run(physical, run);
					status = B_NO_MEMORY;
					break;
				}
				pieces = grown;
				capacity = newCapacity;
			}
			pieces[count].physical = physical;
			pieces[count].size = run;
			count++;
		}
		if (run == kUnit)
			sStats.smallest_runs++;
		done += run;
	}

	AgxMemory* memory = NULL;
	if (status == B_OK) {
		memory = (AgxMemory*)malloc(sizeof(AgxMemory)
			+ count * sizeof(AgxPiece));
		if (memory == NULL)
			status = B_NO_MEMORY;
	}
	if (status != B_OK) {
		for (uint32 i = 0; i < count; i++)
			free_run(pieces[i].physical, pieces[i].size);
		free(pieces);
		sStats.failures++;
		return status;
	}
	memory->next = NULL;
	memory->size = size;
	memory->piece_count = count;
	memcpy(memory->pieces, pieces, count * sizeof(AgxPiece));
	free(pieces);
	locker.Unlock();

	// one kernel area over the pieces: normal, cached memory (the arm64
	// translation map's default type), cloned into teams as it is
	generic_io_vec* vecs = (generic_io_vec*)malloc(
		count * sizeof(generic_io_vec));
	if (vecs == NULL) {
		locker.Lock();
		free_pieces(memory);
		sStats.failures++;
		free(memory);
		return B_NO_MEMORY;
	}
	for (uint32 i = 0; i < count; i++) {
		vecs[i].base = memory->pieces[i].physical;
		vecs[i].length = memory->pieces[i].size;
	}
	void* address = NULL;
	addr_t mappedSize = size;
	area_id area = vm_map_physical_memory_vecs(B_SYSTEM_TEAM, "apple_agx bo",
		&address, B_ANY_KERNEL_ADDRESS, &mappedSize,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, vecs, count);
	free(vecs);
	VMCache* cache = NULL;
	if (area >= 0) {
		VMArea* vmArea = VMAreas::Lookup(area);
		if (vmArea != NULL) {
			// with a reference, kept until the pages are freed
			cache = vm_area_get_locked_cache(vmArea);
			cache->Unlock();
		}
	}
	if (area < 0 || cache == NULL) {
		if (area >= 0)
			delete_area(area);
		locker.Lock();
		free_pieces(memory);
		sStats.failures++;
		free(memory);
		return area < 0 ? area : B_ERROR;
	}
	memory->area = area;
	memory->address = (uint8*)address;
	memory->cache = cache;
	// the pages come as the allocator had them
	memset(address, 0, size);

	locker.Lock();
	sStats.buffers++;
	sStats.bytes += size;
	sStats.pieces += count;
	if (count == 1)
		sStats.single++;
	*_memory = memory;
	return B_OK;
}


//!	Whether no area maps the memory any more (its cache's area list).
static bool
unmapped(AgxMemory* memory)
{
	memory->cache->Lock();
	bool empty = memory->cache->areas.IsEmpty();
	memory->cache->Unlock();
	return empty;
}


static void
release(AgxMemory* memory)
{
	free_pieces(memory);
	memory->cache->ReleaseRef();
	free(memory);
}


/*!	The kernel's mapping goes; the pages go back to the page allocator once
	no team maps them either (agx_memory_collect(), from the driver's
	thread).
*/
void
agx_memory_free(AgxMemory* memory)
{
	if (memory == NULL)
		return;
	if (memory->area >= 0) {
		delete_area(memory->area);
		memory->area = -1;
		memory->address = NULL;
	}
	MutexLocker locker(sLock);
	sStats.buffers--;
	sStats.bytes -= memory->size;
	sStats.pieces -= memory->piece_count;
	if (memory->piece_count == 1)
		sStats.single--;
	if (unmapped(memory)) {
		release(memory);
		return;
	}
	memory->next = sWaiting;
	sWaiting = memory;
	sStats.waiting++;
	sStats.waiting_bytes += memory->size;
}


//!	Frees what no team maps any more; returns how much still waits.
uint32
agx_memory_collect()
{
	MutexLocker locker(sLock);
	uint32 left = 0;
	AgxMemory** link = &sWaiting;
	while (*link != NULL) {
		AgxMemory* memory = *link;
		if (unmapped(memory)) {
			*link = memory->next;
			sStats.waiting--;
			sStats.waiting_bytes -= memory->size;
			release(memory);
		} else {
			link = &memory->next;
			left++;
		}
	}
	return left;
}


/*!	The physical address of the byte at \a offset, and how many bytes from
	there are physically contiguous (to the end of its piece).
*/
phys_addr_t
agx_memory_physical(const AgxMemory* memory, uint64 offset,
	uint64* _contiguous)
{
	for (uint32 i = 0; i < memory->piece_count; i++) {
		const AgxPiece& piece = memory->pieces[i];
		if (offset < piece.size) {
			if (_contiguous != NULL)
				*_contiguous = piece.size - offset;
			return piece.physical + offset;
		}
		offset -= piece.size;
	}
	if (_contiguous != NULL)
		*_contiguous = 0;
	return 0;
}


void
agx_memory_get_stats(AgxMemoryStats& stats)
{
	MutexLocker locker(sLock);
	stats = sStats;
}


/*!	The lab's fragmented memory: up to \a bytes of free memory taken in
	runs of 32 KiB, of which one page (at 16 KiB) is kept: what is left free
	there has no aligned run longer than 16 KiB. \a bytes 0 gives everything
	kept back. Takes free pages only and never waits.
*/
status_t
agx_memory_fragment(uint64 bytes, uint64* _held)
{
	MutexLocker locker(sLock);
	if (bytes == 0) {
		for (uint64 i = 0; i < sHeldCount; i++) {
			DEBUG_PAGE_ACCESS_START(sHeld[i]);
			vm_page_free(NULL, sHeld[i]);
		}
		free(sHeld);
		sHeld = NULL;
		sHeldCount = 0;
		*_held = 0;
		return B_OK;
	}
	if (sHeld != NULL)
		return B_BUSY;
	uint64 windows = bytes / (2 * kUnit);
	sHeld = (vm_page**)malloc(windows * sizeof(vm_page*));
	if (sHeld == NULL)
		return B_NO_MEMORY;
	physical_address_restrictions restrictions = {};
	restrictions.alignment = 2 * kUnit;
	page_num_t pages = 2 * kUnitPages;
	page_num_t hint = 0;
	for (uint64 w = 0; w < windows; w++) {
		restrictions.low_address = (phys_addr_t)hint * B_PAGE_SIZE;
		vm_page* page = vm_page_allocate_page_run(
			PAGE_STATE_WIRED | VM_PAGE_ALLOC_DONT_WAIT, pages, &restrictions,
			VM_PRIORITY_USER);
		if (page == NULL)
			break;
		hint = page->PhysicalPageNumber() + pages;
		for (page_num_t i = 0; i < pages; i++) {
			if (i == kUnitPages) {
				DEBUG_PAGE_ACCESS_END(&page[i]);
				sHeld[sHeldCount++] = &page[i];
			} else
				vm_page_free(NULL, &page[i]);
		}
	}
	*_held = sHeldCount * B_PAGE_SIZE;
	TRACE_ALWAYS("lab: %" B_PRIu64 " MiB of memory cut into runs of 16 KiB at "
		"most (%" B_PRIu64 " pages kept)\n",
		sHeldCount * 2 * kUnit / (1024 * 1024), sHeldCount);
	return B_OK;
}


}	// namespace agx
