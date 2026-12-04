/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_AGX_DRIVER_H
#define APPLE_AGX_DRIVER_H


#include <OS.h>
#include <lock.h>

#include "apple_rtkit.h"

#include "agx_initdata.h"
#include "agx_uat.h"


namespace agx {


/*!	The table pages of the UAT: the boot loader's (the kernel half's TTB and
	what the firmware has below it, in the "pagetables" region) and our own,
	from a pool of contiguous, 16 KiB aligned memory.
*/
class KernelUatMemory : public UatMemory {
public:
								KernelUatMemory();
	virtual						~KernelUatMemory();

			status_t			Init(phys_addr_t region, size_t regionSize);

	virtual	uint64*				TablePage(phys_addr_t physical);
	virtual	status_t			AllocateTable(phys_addr_t* _physical);
	virtual	void				FreeTable(phys_addr_t physical);
	virtual	bool				OwnsTable(phys_addr_t physical);
	virtual	void				Barrier();

			uint32				UsedTables() const { return fUsed; }

private:
	// The kernel half's, the kernel lower half's and the user VMs' tables:
	// chunks of contiguous memory, the first at the start, the others when
	// they are needed (each GL process takes some 20 to 30 tables; Summit
	// has several such processes), never given back.
	static	const uint32		kChunkPages = 128;	// 2 MiB
	static	const uint32		kMaxChunks = 32;	// 4096 tables, 64 MiB

	struct Chunk {
		area_id					area;
		uint8*					address;
		phys_addr_t				physical;
		uint32					used[kChunkPages / 32];	// a bit per page
	};

			status_t			_AddChunk();
			Chunk*				_ChunkOf(phys_addr_t physical);
	static	bool				_IsUsed(const Chunk& chunk, uint32 index)
									{ return (chunk.used[index / 32]
										& (1u << (index % 32))) != 0; }

			area_id				fRegionArea;
			uint8*				fRegion;
			phys_addr_t			fRegionPhysical;
			size_t				fRegionSize;
			Chunk				fChunks[kMaxChunks];
			uint32				fChunkCount;
			uint32				fUsed;
};


/*!	GPU memory of one kind: a range of GPU addresses with one protection,
	filled from blocks of contiguous, 16 KiB aligned memory that are mapped
	as they are needed (with a page of nothing between them). Objects are
	cut from the blocks at a granule (0x80 for the firmware's structures)
	and can be freed again. The firmware caches the "private" kinds: an
	object freed there must not be handed out again before the firmware's
	cache has been flushed (asahi alloc.rs, "garbage"), so such a heap keeps
	freed objects on a garbage list until CollectGarbage().

	Used for the kernel half (the firmware's structures) and for a user
	VM's kernel-managed range (tiler heap, scenes). Blocks are given back
	only by ReleaseAll(), when the address space goes.
*/
class GpuHeap {
public:
								GpuHeap();
								~GpuHeap();

			void				Init(const char* name, UatPageTable* table,
									uint64 start, uint64 end, uint64 prot,
									size_t blockSize, size_t granule = 0x80,
									bool deferFree = false);

	//!	Zeroed memory, aligned to \a alignment (at least the granule).
			status_t			Allocate(size_t size, void** _address,
									uint64* _gpuAddress,
									size_t alignment = 0x80);
	//!	Frees (or, for a heap the firmware caches, puts on the garbage).
			void				Free(uint64 gpuAddress, size_t size);
	//!	Frees what was garbage: only after a firmware cache flush.
			uint32				CollectGarbage();
			uint32				GarbageCount() const { return fGarbageCount; }
			size_t				GarbageBytes() const { return fGarbageBytes; }

	//!	Unmaps and frees every block (the user VM goes; nothing in use).
			void				ReleaseAll();

			size_t				Used() const { return fUsed; }
			size_t				Mapped() const { return fMapped; }
			uint32				Objects() const { return fObjects; }
			const char*			Name() const { return fName; }

private:
			struct Block {
				area_id			area;
				uint8*			address;
				uint64			gpu_address;
				size_t			size;
				uint32*			bitmap;		// a bit per granule in use
				uint32			units;
			};
			struct Garbage {
				uint64			gpu_address;
				size_t			size;
			};

	static	const uint32		kMaxBlocks = 32;

			status_t			_AddBlock(size_t size);
			bool				_FindFree(const Block& block, uint32 from,
									uint32 to, uint32 count, uint32 step,
									uint32& _unit);
			void				_Release(uint64 gpuAddress, size_t size);

			const char*			fName;
			UatPageTable*		fTable;
			uint64				fNext;
			uint64				fEnd;
			uint64				fProt;
			size_t				fBlockSize;
			size_t				fGranule;
			bool				fDeferFree;
			Block				fBlocks[kMaxBlocks];
			uint32				fBlockCount;
			uint32				fCursorBlock;	// next fit: where the
			uint32				fCursorUnit;	// last object ended
			Garbage*			fGarbage;
			uint32				fGarbageCount;
			uint32				fGarbageCapacity;
			size_t				fGarbageBytes;
			size_t				fUsed;
			size_t				fMapped;
			uint32				fObjects;
};


//!	RTKit's buffers, in the firmware's part of the UAT's kernel half.
class GpuRTKitMemory : public AppleRTKitMemory {
public:
								GpuRTKitMemory();

			void				Init(UatPageTable* table);
	virtual	status_t			Map(phys_addr_t address, size_t size,
									uint64* _deviceAddress);
	virtual	void				Unmap(phys_addr_t address, size_t size);
	virtual	status_t			Lookup(uint64 deviceAddress, size_t size,
									phys_addr_t* _address);

private:
			struct Mapping {
				phys_addr_t		address;
				uint64			device_address;
				size_t			size;
			};

			UatPageTable*		fTable;
			uint64				fNext;
			Mapping				fMappings[8];
};


}	// namespace agx


#endif	// APPLE_AGX_DRIVER_H
