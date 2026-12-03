/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef AGX_MEMORY_H
#define AGX_MEMORY_H


#include <OS.h>


struct VMCache;


namespace agx {


/*!	The memory of a buffer object (agx-gpu-plan.md, 4.3): the GPU's pages
	are 16 KiB, the CPU's 4 KiB, so a buffer is made of physically
	contiguous, 16 KiB aligned runs ("pieces") of 16 KiB to "bo_run_kib"
	(2 MiB by default), as large as the page allocator has them: after a
	long uptime memory need not have one run of a buffer's size. The kernel
	maps the pieces as one area (a device cache over them, cached like any
	RAM), which is cloned into the teams that map the buffer; the UAT maps
	them piece by piece.

	The pages are the driver's (wired, outside any VMCache's page list):
	they go back to the page allocator only when no area maps them any
	more, the kernel's own and every team's clone (also clones a fork()
	copied), which the cache's area list tells.
*/
struct AgxPiece {
	phys_addr_t		physical;
	uint64			size;
};

struct AgxMemory {
	AgxMemory*		next;			// in the list of memory still mapped
	area_id			area;			// the kernel's mapping (-1: gone)
	uint8*			address;
	uint64			size;
	VMCache*		cache;			// referenced: its areas
	uint32			piece_count;
	AgxPiece		pieces[];
};

struct AgxMemoryStats {
	uint64			buffers;		// live (allocated, not freed)
	uint64			bytes;
	uint64			pieces;
	uint64			single;			// buffers of one piece
	uint64			waiting;		// freed, still mapped somewhere
	uint64			waiting_bytes;
	uint64			allocations;	// since the start
	uint64			failures;
	uint64			run_failures;	// runs not found (then a smaller one)
	uint64			smallest_runs;	// pieces of 16 KiB
};


void			agx_memory_init(uint64 maxRun);
status_t		agx_memory_allocate(uint64 size, AgxMemory** _memory);
void			agx_memory_free(AgxMemory* memory);
uint32			agx_memory_collect();
phys_addr_t		agx_memory_physical(const AgxMemory* memory, uint64 offset,
					uint64* _contiguous);
void			agx_memory_get_stats(AgxMemoryStats& stats);

// lab: physical memory cut into runs no larger than 16 KiB (the stress test)
status_t		agx_memory_fragment(uint64 bytes, uint64* _held);


}	// namespace agx


#endif	// AGX_MEMORY_H
