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
	static	const uint32		kPoolPages = 32;

			area_id				fRegionArea;
			uint8*				fRegion;
			phys_addr_t			fRegionPhysical;
			size_t				fRegionSize;
			area_id				fPoolArea;
			uint8*				fPool;
			phys_addr_t			fPoolPhysical;
			uint32				fPoolUsed;		// a bit per page
			uint32				fUsed;
};


/*!	Memory the firmware sees in the kernel half of the UAT: a range of GPU
	addresses with one protection, filled from blocks of contiguous memory
	that are mapped as they are needed. Nothing is ever given back (the
	init data lives as long as the firmware).
*/
class GpuHeap {
public:
								GpuHeap();
								~GpuHeap();

			void				Init(const char* name, UatPageTable* table,
									uint64 start, uint64 end, uint64 prot,
									size_t blockSize);

	//!	Zeroed memory, aligned to 0x80 (or \a alignment).
			status_t			Allocate(size_t size, void** _address,
									uint64* _gpuAddress,
									size_t alignment = 0x80);

			size_t				Used() const { return fUsed; }
			size_t				Mapped() const { return fMapped; }
			const char*			Name() const { return fName; }

private:
			struct Block {
				area_id			area;
				uint8*			address;
				uint64			gpu_address;
				size_t			size;
				size_t			used;
			};

	static	const uint32		kMaxBlocks = 16;

			const char*			fName;
			UatPageTable*		fTable;
			uint64				fNext;
			uint64				fEnd;
			uint64				fProt;
			size_t				fBlockSize;
			Block				fBlocks[kMaxBlocks];
			uint32				fBlockCount;
			size_t				fUsed;
			size_t				fMapped;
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
