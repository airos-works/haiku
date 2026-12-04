/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The GPU of Apple's M1 (AGX G13G), with the firmware macOS 13.5 installed:
 * bring-up, milestones 0 to 2 of the lab's plan (state/agx-gpu-plan.md):
 * the firmware's start here, work submission in agx_render.cpp (render and
 * compute commands), and the asahi UAPI for Mesa in agx_uapi.cpp
 * (milestone 3).
 *
 * The OS never drives the GPU's registers: a coprocessor (the "gfx ASC")
 * runs Apple's RTKit firmware, which schedules, powers and recovers the GPU
 * by itself. The driver shares memory with it through the GPU's MMU (the
 * UAT, agx_uat.h), whose kernel half the boot loader set up and the
 * firmware already uses, and rings doorbells through the ASC's mailbox.
 *
 * The start, as the Asahi Linux driver does it (gpu.rs, mmu.rs, regs.rs,
 * channel.rs of github.com/AsahiLinux/linux commit 201be96df565,
 * "GPL-2.0-only OR MIT", used under the MIT license; Copyright The Asahi
 * Linux Contributors, the notice is in agx_fw_13_5.h; m1n1's Python driver,
 * proxyclient/m1n1/agx, MIT, for the second device control command):
 *
 *  1. the "gfx" power domain on, the coprocessor's CPU started;
 *  2. the handoff page: our magic in, the firmware's magic back (it runs
 *     and reads our memory); TTB slot 0: our lower half, the boot loader's
 *     kernel half;
 *  3. the init data built in the kernel half (agx_initdata.cpp) with its
 *     channels, the registers the firmware wants mapped for it;
 *  4. "Initialize" put on the device control channel, RTKit booted,
 *     endpoints 0x20 and 0x21 started, the init message with the init
 *     data's address, the device control doorbell, a kick;
 *  5. the firmware takes the command off the ring (its read pointer
 *     reaches ours): it accepted the init data.
 *
 * On by default (since milestone 6); "enable false" in
 * /boot/home/config/settings/kernel/drivers/apple_agx switches it off,
 * "start false" stops after the read-only probe (the ID registers, the
 * blobs compared with m1n1's). Refuses anything but a G13G with firmware
 * 13.5.0. The frame buffer and the desktop are not touched.
 * A crashed firmware stays crashed until the machine restarts (Apple's
 * firmware cannot be started again without a reset): the GPU is then lost
 * (agx_uapi.cpp, _DeviceLost()): its jobs fail, new programs draw with
 * softpipe, the programs already drawing go on without it. A GPU fault or
 * timeout loses only the queue whose work caused it; the firmware is
 * resumed. The lab makes all three on purpose ("lab_faults true",
 * agx_tool inject; "fault_control 0" for hard faults).
 */


#include "agx_driver.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Drivers.h>
#include <KernelExport.h>
#include <bus/FDT.h>
#include <device_manager.h>
#include <driver_settings.h>
#include <kernel.h>
#include <util/AutoLock.h>
#include <vm/vm.h>
#include <vm/vm_page.h>

#include <graphics/apple_agx/apple_agx.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_soc.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_agx: " x)

#define APPLE_AGX_SETTINGS				"apple_agx"
#define APPLE_AGX_MARKER_AREA			"apple_agx firmware started"

extern void* gFDT;


namespace agx {



//	#pragma mark - KernelUatMemory


KernelUatMemory::KernelUatMemory()
	:
	fRegionArea(-1),
	fRegion(NULL),
	fRegionPhysical(0),
	fRegionSize(0),
	fChunkCount(0),
	fUsed(0)
{
	memset(fChunks, 0, sizeof(fChunks));
}


KernelUatMemory::~KernelUatMemory()
{
	if (fRegionArea >= 0)
		delete_area(fRegionArea);
	for (uint32 i = 0; i < fChunkCount; i++)
		delete_area(fChunks[i].area);
}


status_t
KernelUatMemory::Init(phys_addr_t region, size_t regionSize)
{
	void* address;
	fRegionArea = map_physical_memory("apple_agx uat pagetables", region,
		regionSize, B_ANY_KERNEL_ADDRESS | B_WRITE_BACK_MEMORY,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fRegionArea < 0)
		return fRegionArea;
	fRegion = (uint8*)address;
	fRegionPhysical = region;
	fRegionSize = regionSize;
	return _AddChunk();
}


//!	Another chunk of table pages. Under the driver's lock (a mutex).
status_t
KernelUatMemory::_AddChunk()
{
	if (fChunkCount == kMaxChunks)
		return B_NO_MEMORY;
	Chunk& chunk = fChunks[fChunkCount];
	void* address;
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = AGX_UAT_PAGE_SIZE;
	area_id area = create_area_etc(B_SYSTEM_TEAM, "apple_agx uat tables",
		kChunkPages * AGX_UAT_PAGE_SIZE, B_CONTIGUOUS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0, &virtualRestrictions,
		&physicalRestrictions, &address);
	if (area < 0)
		return area;
	physical_entry entry;
	status_t status = get_memory_map(address, B_PAGE_SIZE, &entry, 1);
	if (status != B_OK) {
		delete_area(area);
		return status;
	}
	memset(&chunk, 0, sizeof(chunk));
	chunk.area = area;
	chunk.address = (uint8*)address;
	chunk.physical = entry.address;
	fChunkCount++;
	if (fChunkCount > 1) {
		dprintf("apple_agx: %" B_PRIu32 " tables in use: another %" B_PRIu32
			" (%" B_PRIu32 " chunks)\n", fUsed, kChunkPages, fChunkCount);
	}
	return B_OK;
}


KernelUatMemory::Chunk*
KernelUatMemory::_ChunkOf(phys_addr_t physical)
{
	for (uint32 i = 0; i < fChunkCount; i++) {
		Chunk& chunk = fChunks[i];
		if (physical >= chunk.physical
			&& physical < chunk.physical + kChunkPages * AGX_UAT_PAGE_SIZE)
			return &chunk;
	}
	return NULL;
}


uint64*
KernelUatMemory::TablePage(phys_addr_t physical)
{
	if ((physical & AGX_UAT_PAGE_MASK) != 0)
		return NULL;
	if (physical >= fRegionPhysical
		&& physical < fRegionPhysical + fRegionSize)
		return (uint64*)(fRegion + (physical - fRegionPhysical));
	Chunk* chunk = _ChunkOf(physical);
	if (chunk == NULL)
		return NULL;
	return (uint64*)(chunk->address + (physical - chunk->physical));
}


status_t
KernelUatMemory::AllocateTable(phys_addr_t* _physical)
{
	if (fUsed == fChunkCount * kChunkPages) {
		status_t status = _AddChunk();
		if (status != B_OK)
			return B_NO_MEMORY;
	}
	for (uint32 c = 0; c < fChunkCount; c++) {
		Chunk& chunk = fChunks[c];
		for (uint32 i = 0; i < kChunkPages; i++) {
			if (_IsUsed(chunk, i))
				continue;
			chunk.used[i / 32] |= 1u << (i % 32);
			fUsed++;
			memset(chunk.address + i * AGX_UAT_PAGE_SIZE, 0, AGX_UAT_PAGE_SIZE);
			*_physical = chunk.physical + i * AGX_UAT_PAGE_SIZE;
			return B_OK;
		}
	}
	return B_NO_MEMORY;
}


void
KernelUatMemory::FreeTable(phys_addr_t physical)
{
	if (!OwnsTable(physical))
		return;
	Chunk* chunk = _ChunkOf(physical);
	uint32 index = (physical - chunk->physical) / AGX_UAT_PAGE_SIZE;
	chunk->used[index / 32] &= ~(1u << (index % 32));
	fUsed--;
}


bool
KernelUatMemory::OwnsTable(phys_addr_t physical)
{
	Chunk* chunk = _ChunkOf(physical);
	if (chunk == NULL)
		return false;
	return _IsUsed(*chunk, (physical - chunk->physical) / AGX_UAT_PAGE_SIZE);
}


void
KernelUatMemory::Barrier()
{
	memory_sync();
}


//	#pragma mark - GpuHeap


GpuHeap::GpuHeap()
	:
	fName("?"),
	fTable(NULL),
	fNext(0),
	fEnd(0),
	fProt(0),
	fBlockSize(0),
	fGranule(0x80),
	fDeferFree(false),
	fBlockCount(0),
	fCursorBlock(0),
	fCursorUnit(0),
	fGarbage(NULL),
	fGarbageCount(0),
	fGarbageCapacity(0),
	fGarbageBytes(0),
	fUsed(0),
	fMapped(0),
	fObjects(0)
{
}


GpuHeap::~GpuHeap()
{
	// Only reached when the firmware never ran (the kernel half) or the
	// user VM is gone: the mappings go, then the memory.
	ReleaseAll();
	free(fGarbage);
}


void
GpuHeap::Init(const char* name, UatPageTable* table, uint64 start,
	uint64 end, uint64 prot, size_t blockSize, size_t granule, bool deferFree)
{
	fName = name;
	fTable = table;
	fNext = start;
	fEnd = end;
	fProt = prot;
	fBlockSize = blockSize;
	fGranule = granule;
	fDeferFree = deferFree;
}


void
GpuHeap::ReleaseAll()
{
	for (uint32 i = 0; i < fBlockCount; i++) {
		if (fTable != NULL)
			fTable->Unmap(fBlocks[i].gpu_address, fBlocks[i].size);
		delete_area(fBlocks[i].area);
		free(fBlocks[i].bitmap);
	}
	fBlockCount = 0;
	fCursorBlock = fCursorUnit = 0;
	fUsed = fMapped = 0;
	fObjects = 0;
	fGarbageCount = 0;
	fGarbageBytes = 0;
}


status_t
GpuHeap::_AddBlock(size_t size)
{
	if (fBlockCount == kMaxBlocks)
		return B_NO_MEMORY;
	size_t blockSize = ROUNDUP(size > fBlockSize ? size : fBlockSize,
		AGX_UAT_PAGE_SIZE);
	// blocks start at the granule (a tiler heap's 32 KiB pages)
	uint64 gpu = ROUNDUP(fNext, (uint64)max_c(fGranule, AGX_UAT_PAGE_SIZE));
	if (gpu + blockSize > fEnd)
		return B_NO_MEMORY;

	uint32 units = blockSize / fGranule;
	uint32* bitmap = (uint32*)calloc((units + 31) / 32, sizeof(uint32));
	if (bitmap == NULL)
		return B_NO_MEMORY;
	void* address;
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = AGX_UAT_PAGE_SIZE;
	area_id area = create_area_etc(B_SYSTEM_TEAM, "apple_agx heap",
		blockSize, B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		0, 0, &virtualRestrictions, &physicalRestrictions, &address);
	if (area < 0) {
		free(bitmap);
		return area;
	}
	memset(address, 0, blockSize);
	physical_entry entry;
	status_t status = get_memory_map(address, B_PAGE_SIZE, &entry, 1);
	if (status == B_OK)
		status = fTable->Map(gpu, entry.address, blockSize, fProt);
	if (status != B_OK) {
		delete_area(area);
		free(bitmap);
		return status;
	}
	Block& block = fBlocks[fBlockCount++];
	block.area = area;
	block.address = (uint8*)address;
	block.gpu_address = gpu;
	block.size = blockSize;
	block.bitmap = bitmap;
	block.units = units;
	// a guard page of nothing between blocks
	fNext = gpu + blockSize + AGX_UAT_PAGE_SIZE;
	fMapped += blockSize;
	return B_OK;
}


status_t
GpuHeap::Allocate(size_t size, void** _address, uint64* _gpuAddress,
	size_t alignment)
{
	if (size == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0)
		return B_BAD_VALUE;
	if (alignment < fGranule)
		alignment = fGranule;
	uint32 count = (size + fGranule - 1) / fGranule;
	uint32 step = alignment / fGranule;

	// Next fit: the search goes on where the last object was cut. Objects
	// are mostly freed in the order they were made (jobs retire in order,
	// the garbage goes all at once), so what lies just after the last one
	// is usually free, and the objects in use and the garbage before it
	// are not walked through again at every allocation (first fit spent
	// some 40 us of every submission there with a full garbage list).
	for (int pass = 0; pass < 2; pass++) {
		if (fCursorBlock >= fBlockCount) {
			fCursorBlock = 0;
			fCursorUnit = 0;
		}
		// the cursor's block from the cursor on, the other blocks, then
		// runs that start before the cursor in its block
		for (uint32 i = 0; fBlockCount > 0 && i <= fBlockCount; i++) {
			uint32 b = (fCursorBlock + i) % fBlockCount;
			Block& block = fBlocks[b];
			uint32 from = 0, to = block.units;
			if (i == 0)
				from = fCursorUnit;
			else if (i == fBlockCount)
				to = fCursorUnit;
			uint32 unit;
			if (!_FindFree(block, from, to, count, step, unit))
				continue;
			for (uint32 j = unit; j < unit + count; j++)
				block.bitmap[j / 32] |= 1u << (j % 32);
			uint8* address = block.address + (size_t)unit * fGranule;
			memset(address, 0, (size_t)count * fGranule);
			*_address = address;
			*_gpuAddress = block.gpu_address + (size_t)unit * fGranule;
			fUsed += (size_t)count * fGranule;
			fObjects++;
			fCursorBlock = b;
			fCursorUnit = unit + count;
			return B_OK;
		}
		if (pass == 0) {
			status_t status = _AddBlock(size);
			if (status != B_OK)
				return status;
			// the new block first
			fCursorBlock = fBlockCount - 1;
			fCursorUnit = 0;
		}
	}
	return B_NO_MEMORY;
}


/*!	The first run of \a count free units of the block that starts in
	[\a from, \a to) at a multiple of \a step (it may end past \a to).
	Whole words in use are skipped at once, whole free words taken at once.
*/
bool
GpuHeap::_FindFree(const Block& block, uint32 from, uint32 to, uint32 count,
	uint32 step, uint32& _unit)
{
	uint32 unit = ROUNDUP(from, step);
	while (unit < to && unit + count <= block.units) {
		uint32 bit = unit % 32;
		uint32 word = block.bitmap[unit / 32] >> bit;
		if (word == (0xffffffffu >> bit)) {
			// the rest of this word is in use
			unit = ROUNDUP(unit - bit + 32, step);
			continue;
		}
		uint32 run = 0;
		while (run < count) {
			uint32 at = unit + run;
			if (at % 32 == 0 && count - run >= 32
				&& block.bitmap[at / 32] == 0) {
				run += 32;
				continue;
			}
			if ((block.bitmap[at / 32] & (1u << (at % 32))) != 0)
				break;
			run++;
		}
		if (run >= count) {
			_unit = unit;
			return true;
		}
		// the next aligned unit past the one in use
		unit = ROUNDDOWN(unit + run, step) + step;
	}
	return false;
}


void
GpuHeap::_Release(uint64 gpuAddress, size_t size)
{
	for (uint32 b = 0; b < fBlockCount; b++) {
		Block& block = fBlocks[b];
		if (gpuAddress < block.gpu_address
			|| gpuAddress >= block.gpu_address + block.size)
			continue;
		uint32 unit = (gpuAddress - block.gpu_address) / fGranule;
		uint32 count = (size + fGranule - 1) / fGranule;
		for (uint32 i = unit; i < unit + count && i < block.units; i++)
			block.bitmap[i / 32] &= ~(1u << (i % 32));
		fUsed -= (size_t)count * fGranule;
		fObjects--;
		return;
	}
	dprintf("apple_agx: %s heap: free of %#" B_PRIx64 " outside it\n", fName,
		gpuAddress);
}


void
GpuHeap::Free(uint64 gpuAddress, size_t size)
{
	if (gpuAddress == 0 || size == 0)
		return;
	if (!fDeferFree) {
		_Release(gpuAddress, size);
		return;
	}
	if (fGarbageCount == fGarbageCapacity) {
		uint32 capacity = fGarbageCapacity == 0 ? 64 : fGarbageCapacity * 2;
		Garbage* garbage = (Garbage*)realloc(fGarbage,
			capacity * sizeof(Garbage));
		if (garbage == NULL) {
			// leaked rather than handed out too early
			return;
		}
		fGarbage = garbage;
		fGarbageCapacity = capacity;
	}
	fGarbage[fGarbageCount].gpu_address = gpuAddress;
	fGarbage[fGarbageCount].size = size;
	fGarbageCount++;
	fGarbageBytes += size;
}


uint32
GpuHeap::CollectGarbage()
{
	uint32 count = fGarbageCount;
	for (uint32 i = 0; i < count; i++)
		_Release(fGarbage[i].gpu_address, fGarbage[i].size);
	fGarbageCount = 0;
	fGarbageBytes = 0;
	return count;
}


//	#pragma mark - GpuRTKitMemory


GpuRTKitMemory::GpuRTKitMemory()
	:
	fTable(NULL),
	fNext(kIovaRTKit)
{
	memset(fMappings, 0, sizeof(fMappings));
}


void
GpuRTKitMemory::Init(UatPageTable* table)
{
	fTable = table;
}


status_t
GpuRTKitMemory::Map(phys_addr_t address, size_t size, uint64* _deviceAddress)
{
	size = ROUNDUP(size, AGX_UAT_PAGE_SIZE);
	for (size_t i = 0; i < B_COUNT_OF(fMappings); i++) {
		if (fMappings[i].size != 0)
			continue;
		if (fNext + size > kIovaRTKitEnd)
			return B_NO_MEMORY;
		status_t status = fTable->Map(fNext, address, size,
			AGX_PROT_FW_SHARED_RW);
		if (status != B_OK)
			return status;
		fMappings[i].address = address;
		fMappings[i].device_address = fNext;
		fMappings[i].size = size;
		*_deviceAddress = fNext;
		fNext += size + AGX_UAT_PAGE_SIZE;
		return B_OK;
	}
	return B_NO_MEMORY;
}


void
GpuRTKitMemory::Unmap(phys_addr_t address, size_t size)
{
	// RTKit gives its buffers back only when the coprocessor sleeps, which
	// this driver never asks for: the firmware could still use them.
	(void)address;
	(void)size;
}


status_t
GpuRTKitMemory::Lookup(uint64 deviceAddress, size_t size,
	phys_addr_t* _address)
{
	// A buffer of the firmware's own, at an address of its part of the
	// kernel half: the tables say where.
	uint64 pte = fTable->Lookup(deviceAddress & ~AGX_UAT_PAGE_MASK);
	if (pte == 0)
		return B_ENTRY_NOT_FOUND;
	*_address = UatPageTable::OutputAddress(pte, AGX_T8103_UAT_OAS)
		+ (deviceAddress & AGX_UAT_PAGE_MASK);
	(void)size;
	return B_OK;
}


//	#pragma mark - AppleAGX




AppleAGX::AppleAGX(int node)
	:
	fNode(node),
	fThread(-1),
	fQuit(false),
	fStartFirmware(true),
	fTrace(false),
	fIdleTimestamp(true),
	fCrashTest(false),
	fFaultControl(0xb),
	fLabFaults(false),
	fWatchdog(30000000),
	fASC(0),
	fSGX(0),
	fMailbox(0),
	fMailboxVector(-1),
	fCPUControlFound(0),
	fKernelTable(NULL),
	fLowerTable(NULL),
	fHandoffArea(-1),
	fHandoff(NULL),
	fTTBSArea(-1),
	fTTBS(NULL),
	fMarkerArea(-1),
	fRTKit("apple_agx"),
	fRTKitUp(false),
	fBufferManagerArea(-1),
	fNextMMIO(kIovaMMIO),
	fInitData(NULL),
	fInitDataGpu(0),
	fRuntimePointers(NULL),
	fHwDataA(NULL),
	fHwDataB(NULL),
	fGlobals(NULL),
	fFwStatus(NULL),
	fFwLogPayload(NULL),
	fFwLogPayloadGpu(0),
	fState(STATE_OFF),
	fStartTime(0),
	fHandoffTime(0),
	fRTKitTime(0),
	fInitializedTime(0),
	fDeviceControlSent(0),
	fDeviceControlTaken(0),
	fRxDoorbells(0),
	fUnknownMessages(0),
	fLogErrors(0),
	fKTraceMessages(0),
	fKicks(0),
	fLastPowerOn(0),
	fLastPowerOff(0),
	fPoweredOn(false),
	fPowerOnAfterKick(0),
	fLastKick(0),
	fLastPwrStatus(0),
	fPwrStatusChanges(0),
	fLastGpuIdle(0),
	fGpuIdleChanges(0),
	fCrashes(0),
	fNextQueueId(0),
	fStatsVtxGpu(0),
	fStatsFragGpu(0),
	fStatsCompGpu(0),
	fFaults(0),
	fLastFaultInfo(0),
	fEventFlags(0),
	fSGXFaultArea(-1),
	fSGXFaultInfo(NULL),
	fReplayBusy(false),
	fFiles(NULL),
	fNextFileId(0),
	fJobsSubmitted(0),
	fJobsCompleted(0),
	fJobsInFlight(0),
	fTvbGrows(0),
	fTimestampsWritten(0),
	fBindOps(0),
	fBindTime(0),
	fRetiredSinceFlush(0),
	fPendingGrowCount(0),
	fWatched(NULL),
	fObjectFds(0),
	fSharedBos(0),
	fNextFenceContext(0),
	fNextBoId(0),
	fTimeouts(0),
	fLostQueues(0),
	fRefusedSubmissions(0),
	fLastProgress(0),
	fStallSeen(0),
	fStalls(0),
	fRenotifies(0),
	fHaltsWithoutEvent(0),
	fInjectKind(APPLE_AGX_INJECT_NONE),
	fInjectAtJob(0),
	fInjectTeam(-1),
	fInjected(0)
{
	fInjectAfter[0] = fInjectAfter[1] = 0;
	mutex_init(&fLock, "apple_agx");
	fChanged.Init(this, "apple_agx changed");
	memset(&fStamps, 0, sizeof(fStamps));
	memset(&fFwStamps, 0, sizeof(fFwStamps));
	memset(fEventSlotsUsed, 0, sizeof(fEventSlotsUsed));
	memset(fBufferSlotsUsed, 0, sizeof(fBufferSlotsUsed));
	memset(fVmSlotsUsed, 0, sizeof(fVmSlotsUsed));
	// TTB slot 0 is the kernel's
	fVmSlotsUsed[0] = 1;
	memset(fRegions, 0, sizeof(fRegions));
	memset(fRegionSizes, 0, sizeof(fRegionSizes));
	memset(fBlobSizes, 0, sizeof(fBlobSizes));
	memset(fM1n1Blobs, 0, sizeof(fM1n1Blobs));
	memset(fFirmware, 0, sizeof(fFirmware));
	memset(&fId, 0, sizeof(fId));
	strcpy(fProbeResult, "not probed");
	fReservedResult[0] = '\0';
	strcpy(fBlobResult, "not compared");
	fFailure[0] = '\0';
	memset(fDeviceControlLatency, 0, sizeof(fDeviceControlLatency));
	memset(fLogMessages, 0, sizeof(fLogMessages));
	memset(fStatsMessages, 0, sizeof(fStatsMessages));
	memset(fEventMessages, 0, sizeof(fEventMessages));
	memset(&fDeviceControl, 0, sizeof(fDeviceControl));
	memset(&fFwCtl, 0, sizeof(fFwCtl));
	memset(fPipes, 0, sizeof(fPipes));
	memset(&fEvents, 0, sizeof(fEvents));
	memset(&fFwLog, 0, sizeof(fFwLog));
	memset(&fKTrace, 0, sizeof(fKTrace));
	memset(&fStats, 0, sizeof(fStats));
}


AppleAGX::~AppleAGX()
{
	for (int i = 0; i < 3; i++)
		free(fM1n1Blobs[i]);
	if (fState == STATE_HANDOFF || fState == STATE_INITIALIZED
		|| fState == STATE_CRASHED || fRTKitUp) {
		// The firmware runs (or ran) and may read any of it: everything
		// stays, the memory is leaked on purpose.
		return;
	}
	delete fKernelTable;
	delete fLowerTable;
	if (fHandoffArea >= 0)
		delete_area(fHandoffArea);
	if (fTTBSArea >= 0)
		delete_area(fTTBSArea);
	mutex_destroy(&fLock);
}


status_t
AppleAGX::_ReadSettings()
{
	void* settings = load_driver_settings(APPLE_AGX_SETTINGS);
	bool enabled = get_driver_boolean_parameter(settings, "enable", true,
		true);
	fStartFirmware = get_driver_boolean_parameter(settings, "start", true,
		true);
	fTrace = get_driver_boolean_parameter(settings, "trace", false, true);
	fIdleTimestamp = get_driver_boolean_parameter(settings, "idle_timestamp",
		true, true);
#ifdef AGX_CRASH_TEST
	fCrashTest = get_driver_boolean_parameter(settings, "crash_test", false,
		true);
#endif
	// the lab's failures (docs/apple-silicon/LAB.md, "Failures while
	// programs draw"): hard faults instead of soft ones, deliberate GPU
	// timeouts and a firmware crash, by agx_tool or after n submissions
	const char* value = get_driver_parameter(settings, "fault_control", NULL,
		NULL);
	if (value != NULL)
		fFaultControl = strtoul(value, NULL, 0);
	fLabFaults = get_driver_boolean_parameter(settings, "lab_faults", false,
		true);
	value = get_driver_parameter(settings, "inject_timeout_after", NULL, NULL);
	if (value != NULL)
		fInjectAfter[0] = strtoull(value, NULL, 0);
	value = get_driver_parameter(settings, "inject_crash_after", NULL, NULL);
	if (value != NULL)
		fInjectAfter[1] = strtoull(value, NULL, 0);
	// the largest run of a buffer's memory (agx_memory.h); 16: every
	// buffer in runs of 16 KiB, as on a machine whose memory is fragmented
	value = get_driver_parameter(settings, "bo_run_kib", NULL, NULL);
	agx_memory_init(value != NULL ? strtoull(value, NULL, 0) * 1024
		: 2 * 1024 * 1024);
	if (value != NULL)
		TRACE_ALWAYS("lab settings: buffers in runs of %s KiB at most\n", value);
	value = get_driver_parameter(settings, "watchdog", NULL, NULL);
	if (value != NULL) {
		// seconds; 0: none
		fWatchdog = (bigtime_t)strtoul(value, NULL, 0) * 1000000;
	}
	unload_driver_settings(settings);
	if (fFaultControl != 0xb || fInjectAfter[0] != 0 || fInjectAfter[1] != 0
		|| fLabFaults) {
		TRACE_ALWAYS("lab settings: fault control %#" B_PRIx32 "%s, a "
			"timeout after %" B_PRIu64 " jobs, a crash after %" B_PRIu64
			" (0: none), agx_tool inject %s\n", fFaultControl,
			fFaultControl == 0xb ? " (soft faults)" : "", fInjectAfter[0],
			fInjectAfter[1], fLabFaults ? "allowed" : "not allowed");
	}
	if (!enabled) {
		TRACE_ALWAYS("off (\"enable false\" in its settings)\n");
		return B_DEVICE_NOT_FOUND;
	}
	return B_OK;
}


static bool
fdt_reg_of(int node, int index, phys_addr_t* _base, size_t* _size)
{
	return apple_fdt_node_reg(node, index, _base, _size);
}


status_t
AppleAGX::_FindDevice()
{
	int length;
	const fdt32_t* compat = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"apple,firmware-compat", &length);
	if (compat == NULL || length != 12) {
		snprintf(fProbeResult, sizeof(fProbeResult),
			"no apple,firmware-compat");
		return B_NOT_SUPPORTED;
	}
	for (int i = 0; i < 3; i++)
		fFirmware[i] = fdt32_to_cpu(compat[i]);
	if (((fFirmware[0] << 16) | (fFirmware[1] << 8) | fFirmware[2])
			!= AGX_FIRMWARE_13_5) {
		snprintf(fProbeResult, sizeof(fProbeResult), "firmware %" B_PRIu32
			".%" B_PRIu32 ".%" B_PRIu32 ": only 13.5.0 is known", fFirmware[0],
			fFirmware[1], fFirmware[2]);
		return B_NOT_SUPPORTED;
	}

	size_t size;
	if (!fdt_reg_of(fNode, 0, &fASC, &size) || !fdt_reg_of(fNode, 1, &fSGX,
			&size)) {
		snprintf(fProbeResult, sizeof(fProbeResult), "no asc/sgx registers");
		return B_BAD_DATA;
	}

	// the mailbox, and its "recv-not-empty" interrupt
	const fdt32_t* mboxes = (const fdt32_t*)fdt_getprop(gFDT, fNode, "mboxes",
		&length);
	int mailbox = mboxes != NULL && length >= 4
		? fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(mboxes[0])) : -1;
	if (mailbox < 0 || !fdt_reg_of(mailbox, 0, &fMailbox, &size)) {
		snprintf(fProbeResult, sizeof(fProbeResult), "no mailbox");
		return B_BAD_DATA;
	}
	int index = fdt_stringlist_search(gFDT, mailbox, "interrupt-names",
		"recv-not-empty");
	const fdt32_t* interrupts = (const fdt32_t*)fdt_getprop(gFDT, mailbox,
		"interrupts", &length);
	if (index >= 0 && interrupts != NULL && length >= (index + 1) * 12
		&& fdt32_to_cpu(interrupts[index * 3]) == 0)
		fMailboxVector = 32 + fdt32_to_cpu(interrupts[index * 3 + 1]);

	// reserved memory: ttbs, pagetables, handoff, hw-cal-a, hw-cal-b,
	// globals (in the order the node names them)
	static const char* kNames[6] = { "ttbs", "pagetables", "handoff",
		"hw-cal-a", "hw-cal-b", "globals" };
	int regionsLength;
	const fdt32_t* regions = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"memory-region", &regionsLength);
	for (int i = 0; i < 6; i++) {
		int nameIndex = fdt_stringlist_search(gFDT, fNode,
			"memory-region-names", kNames[i]);
		if (regions == NULL || nameIndex < 0
			|| regionsLength < (nameIndex + 1) * 4) {
			snprintf(fProbeResult, sizeof(fProbeResult),
				"no reserved memory \"%s\"", kNames[i]);
			return B_BAD_DATA;
		}
		int region = fdt_node_offset_by_phandle(gFDT,
			fdt32_to_cpu(regions[nameIndex]));
		const fdt32_t* reg = region >= 0 ? (const fdt32_t*)fdt_getprop(gFDT,
			region, "reg", &length) : NULL;
		if (reg == NULL || length != 16) {
			snprintf(fProbeResult, sizeof(fProbeResult),
				"reserved memory \"%s\" has no reg", kNames[i]);
			return B_BAD_DATA;
		}
		fRegions[i] = ((uint64)fdt32_to_cpu(reg[0]) << 32)
			| fdt32_to_cpu(reg[1]);
		fRegionSizes[i] = ((uint64)fdt32_to_cpu(reg[2]) << 32)
			| fdt32_to_cpu(reg[3]);
	}

	static const char* kSizes[3] = { "debug,hw-cal-a-size",
		"debug,hw-cal-b-size", "debug,globals-size" };
	for (int i = 0; i < 3; i++) {
		const fdt32_t* value = (const fdt32_t*)fdt_getprop(gFDT, fNode,
			kSizes[i], &length);
		fBlobSizes[i] = value != NULL && length == 4
			? fdt32_to_cpu(*value) : 0;
	}

	char error[128];
	status_t status = read_power_config(gFDT, fNode, fPower, error,
		sizeof(error));
	if (status != B_OK) {
		snprintf(fProbeResult, sizeof(fProbeResult), "power configuration: "
			"%s", error);
		return status;
	}
	return B_OK;
}


status_t
AppleAGX::_ReadIdRegisters()
{
	void* address;
	area_id area = map_physical_memory("apple_agx sgx id", fSGX + 0xd00000,
		0x8000, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &address);
	if (area < 0)
		return area;
	volatile uint8* sgx = (volatile uint8*)address - 0xd00000;
	fId.id_version = *(volatile uint32*)(sgx + kSGXIdVersion);
	fId.id_unk08 = *(volatile uint32*)(sgx + kSGXIdVersion + 0x8);
	fId.id_counts_1 = *(volatile uint32*)(sgx + kSGXIdVersion + 0x10);
	fId.id_counts_2 = *(volatile uint32*)(sgx + kSGXIdVersion + 0x14);
	fId.id_unk18 = *(volatile uint32*)(sgx + kSGXIdVersion + 0x18);
	fId.id_clusters = *(volatile uint32*)(sgx + kSGXIdVersion + 0x1c);
	fId.core_mask_0 = *(volatile uint32*)(sgx + kSGXCoreMask0);
	fId.core_mask_1 = *(volatile uint32*)(sgx + kSGXCoreMask1);
	delete_area(area);

	TRACE_ALWAYS("GPU ID registers: %#" B_PRIx32 " %#" B_PRIx32 " %#"
		B_PRIx32 " %#" B_PRIx32 " %#" B_PRIx32 " %#" B_PRIx32 ", core masks %#"
		B_PRIx32 " %#" B_PRIx32 "\n", fId.id_version, fId.id_unk08,
		fId.id_counts_1, fId.id_counts_2, fId.id_unk18, fId.id_clusters,
		fId.core_mask_0, fId.core_mask_1);

	char error[128];
	status_t status = decode_gpu_id(fId, error, sizeof(error));
	if (status != B_OK) {
		snprintf(fProbeResult, sizeof(fProbeResult), "%s", error);
		return status;
	}
	return B_OK;
}


status_t
AppleAGX::_ReadM1n1Blobs()
{
	// regions 3, 4, 5: hw-cal-a, hw-cal-b, globals
	for (int i = 0; i < 3; i++) {
		phys_addr_t base = fRegions[3 + i];
		size_t size = fRegionSizes[3 + i];
		if (fBlobSizes[i] == 0 || fBlobSizes[i] > size)
			continue;
		void* address;
		area_id area = map_physical_memory("apple_agx m1n1 blob",
			ROUNDDOWN(base, B_PAGE_SIZE), ROUNDUP(size, B_PAGE_SIZE),
			B_ANY_KERNEL_ADDRESS | B_WRITE_BACK_MEMORY, B_KERNEL_READ_AREA,
			&address);
		if (area < 0)
			return area;
		fM1n1Blobs[i] = (uint8*)malloc(fBlobSizes[i]);
		if (fM1n1Blobs[i] != NULL) {
			memcpy(fM1n1Blobs[i], (uint8*)address + (base & (B_PAGE_SIZE - 1)),
				fBlobSizes[i]);
		}
		delete_area(area);
	}
	return B_OK;
}


void
AppleAGX::_CheckReservedMemory()
{
	static const char* kNames[6] = { "ttbs", "pagetables", "handoff",
		"hw-cal-a", "hw-cal-b", "globals" };
	size_t length = 0;
	fReservedResult[0] = '\0';
	for (int i = 0; i < 6; i++) {
		uint32 unmanaged = 0, free = 0, used = 0;
		for (phys_addr_t page = ROUNDDOWN(fRegions[i], B_PAGE_SIZE);
				page < fRegions[i] + fRegionSizes[i]; page += B_PAGE_SIZE) {
			vm_page* vmPage = vm_lookup_page(page / B_PAGE_SIZE);
			if (vmPage == NULL)
				unmanaged++;
			else if (vmPage->State() == PAGE_STATE_FREE
				|| vmPage->State() == PAGE_STATE_CLEAR)
				free++;
			else
				used++;
		}
		length += snprintf(fReservedResult + length,
			sizeof(fReservedResult) - length, "%s%s %#" B_PRIxPHYSADDR
			"+%#" B_PRIxSIZE ": %" B_PRIu32 " pages not the kernel's, %"
			B_PRIu32 " free, %" B_PRIu32 " in use", i > 0 ? "; " : "",
			kNames[i], fRegions[i], fRegionSizes[i], unmanaged, free, used);
		if (length >= sizeof(fReservedResult))
			break;
	}
	TRACE_ALWAYS("reserved memory: %s\n", fReservedResult);
}


static void
first_difference(const uint8* a, const uint8* b, size_t size,
	ssize_t* _first, uint32* _count)
{
	*_first = -1;
	*_count = 0;
	for (size_t i = 0; i < size; i++) {
		if (a[i] != b[i]) {
			if (*_first < 0)
				*_first = i;
			(*_count)++;
		}
	}
}


void
AppleAGX::_CompareBlobs()
{
	// ours, with the device tree's base P-state (as Linux), compared with
	// m1n1's; then with every other base P-state, to see whether m1n1's
	// differs from ours in that alone
	HwDataA* a = (HwDataA*)malloc(sizeof(HwDataA));
	HwDataB* b = (HwDataB*)malloc(sizeof(HwDataB));
	Globals* g = (Globals*)malloc(sizeof(Globals));
	if (a == NULL || b == NULL || g == NULL) {
		free(a);
		free(b);
		free(g);
		return;
	}
	const size_t sizes[3] = { sizeof(HwDataA), sizeof(HwDataB),
		sizeof(Globals) };
	const void* ours[3] = { a, b, g };
	static const char* kNames[3] = { "HwDataA", "HwDataB", "Globals" };

	build_hwdata_a(*a, fPower, fId);
	build_hwdata_b(*b, fPower, fId, fRegions[0]);
	build_globals(*g, fPower);

	size_t length = 0;
	for (int i = 0; i < 3; i++) {
		const char* separator = i > 0 ? "; " : "";
		if (fM1n1Blobs[i] == NULL) {
			length += snprintf(fBlobResult + length,
				sizeof(fBlobResult) - length, "%s%s: m1n1 left none",
				separator, kNames[i]);
			continue;
		}
		if (fBlobSizes[i] != sizes[i]) {
			length += snprintf(fBlobResult + length,
				sizeof(fBlobResult) - length, "%s%s: m1n1's has %" B_PRIu32
				" bytes, ours %" B_PRIuSIZE, separator, kNames[i],
				fBlobSizes[i], sizes[i]);
			continue;
		}
		ssize_t first;
		uint32 count;
		first_difference((const uint8*)ours[i], fM1n1Blobs[i], sizes[i],
			&first, &count);
		if (first < 0) {
			length += snprintf(fBlobResult + length,
				sizeof(fBlobResult) - length, "%s%s: match (%" B_PRIuSIZE
				" bytes)", separator, kNames[i], sizes[i]);
			continue;
		}
		length += snprintf(fBlobResult + length, sizeof(fBlobResult) - length,
			"%s%s: first mismatch at %" B_PRIdSSIZE ", %" B_PRIu32 " bytes "
			"differ", separator, kNames[i], first, count);
		if (i == 2)
			continue;
		// the same with m1n1's choice of base P-state?
		PowerConfig other = fPower;
		for (uint32 base = 1; base < fPower.perf_max_pstate; base++) {
			if (base == fPower.perf_base_pstate)
				continue;
			other.perf_base_pstate = base;
			if (i == 0)
				build_hwdata_a(*a, other, fId);
			else
				build_hwdata_b(*b, other, fId, fRegions[0]);
			first_difference((const uint8*)ours[i], fM1n1Blobs[i], sizes[i],
				&first, &count);
			if (first < 0) {
				length += snprintf(fBlobResult + length,
					sizeof(fBlobResult) - length, " (equal with base P-state "
					"%" B_PRIu32 " where the device tree has %" B_PRIu32 ")",
					base, fPower.perf_base_pstate);
				break;
			}
		}
		if (i == 0)
			build_hwdata_a(*a, fPower, fId);
		else
			build_hwdata_b(*b, fPower, fId, fRegions[0]);
	}
	TRACE_ALWAYS("blobs: %s\n", fBlobResult);
	free(a);
	free(b);
	free(g);
}


status_t
AppleAGX::_Probe()
{
	// (_FindDevice() ran in Init())
	status_t status = apple_pmgr_power_on(fNode, "apple_agx");
	if (status != B_OK) {
		snprintf(fProbeResult, sizeof(fProbeResult), "power domain: %s",
			strerror(status));
		return status;
	}

	status = _ReadIdRegisters();
	if (status != B_OK)
		return status;

	// the coprocessor's CPU as the boot loaders left it
	void* address;
	area_id area = map_physical_memory("apple_agx asc", fASC, B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &address);
	if (area >= 0) {
		fCPUControlFound = ((volatile uint32*)address)[kASCCPUControl / 4];
		delete_area(area);
	}

	_ReadM1n1Blobs();
	_CheckReservedMemory();
	_CompareBlobs();

	snprintf(fProbeResult, sizeof(fProbeResult), "G%" B_PRIu32 "%c rev %#"
		B_PRIx32 ", %" B_PRIu32 " cluster, %" B_PRIu32 " cores (mask %#"
		B_PRIx32 ", %" B_PRIu32 " active), %" B_PRIu32 " GPs; firmware %"
		B_PRIu32 ".%" B_PRIu32 ".%" B_PRIu32 "; ASC CPU control %#" B_PRIx32,
		fId.gpu_gen, fId.gpu_variant, (fId.id_version >> 8) & 0xff,
		fId.num_clusters, fId.num_cores, fId.core_mask, fId.total_active_cores,
		fId.num_gps, fFirmware[0], fFirmware[1], fFirmware[2],
		fCPUControlFound);
	TRACE_ALWAYS("%s\n", fProbeResult);
	TRACE_ALWAYS("power: %" B_PRIu32 " P-states up to %" B_PRIu32 " MHz and %"
		B_PRIu32 " mW, base P-state %" B_PRIu32 ", leakage %#" B_PRIx32 "/%#"
		B_PRIx32 "\n", fPower.perf_state_count, fPower.max_freq_mhz,
		fPower.max_power_mw, fPower.perf_base_pstate,
		fPower.core_leak_coef.Bits(), fPower.sram_leak_coef.Bits());
	fState = STATE_PROBED;
	return B_OK;
}


//	#pragma mark - UAT, handoff


status_t
AppleAGX::_InitUat()
{
	status_t status = fUatMemory.Init(fRegions[1], fRegionSizes[1]);
	if (status != B_OK)
		return status;

	void* address;
	fHandoffArea = map_physical_memory("apple_agx handoff", fRegions[2],
		ROUNDUP(fRegionSizes[2], B_PAGE_SIZE),
		B_ANY_KERNEL_ADDRESS | B_WRITE_BACK_MEMORY,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fHandoffArea < 0)
		return fHandoffArea;
	fHandoff = (Handoff*)address;
	fTTBSArea = map_physical_memory("apple_agx ttbs", fRegions[0],
		ROUNDUP(fRegionSizes[0], B_PAGE_SIZE),
		B_ANY_KERNEL_ADDRESS | B_WRITE_BACK_MEMORY,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fTTBSArea < 0)
		return fTTBSArea;
	fTTBS = (TTBSlot*)address;

	// what the boot loaders left: the kernel half's top table and slot 0
	uint64* top = fUatMemory.TablePage(fRegions[1]);
	char entries[160];
	size_t length = 0;
	for (int i = 0; i < 8; i++) {
		length += snprintf(entries + length, sizeof(entries) - length, " %#"
			B_PRIx64, top[i]);
		if (length >= sizeof(entries))
			break;
	}
	TRACE_ALWAYS("UAT: kernel half's top table at %#" B_PRIxPHYSADDR
		":%s; slot 0 %#" B_PRIx64 "/%#" B_PRIx64 "; handoff magic %#" B_PRIx64
		"/%#" B_PRIx64 "\n", fRegions[1], entries, fTTBS[0].ttb0,
		fTTBS[0].ttb1, fHandoff->magic_ap, fHandoff->magic_fw);
	if ((top[2] & 3) == 3
		&& fUatMemory.TablePage(UatPageTable::OutputAddress(top[2],
			AGX_T8103_UAT_OAS)) == NULL) {
		// a table of our range we cannot reach
		snprintf(fFailure, sizeof(fFailure), "the kernel half's entry 2 "
			"(%#" B_PRIx64 ") points outside the pagetables region", top[2]);
		return B_BAD_DATA;
	}

	fKernelTable = new(std::nothrow) UatPageTable(fUatMemory, fRegions[1],
		false, AGX_IOVA_KERN_BASE, AGX_IOVA_KERN_TOP, AGX_T8103_UAT_OAS);
	phys_addr_t lowerTTB;
	if (fKernelTable == NULL || fUatMemory.AllocateTable(&lowerTTB) != B_OK)
		return B_NO_MEMORY;
	fLowerTable = new(std::nothrow) UatPageTable(fUatMemory, lowerTTB, true,
		AGX_UAT_PAGE_SIZE, AGX_IOVA_USER_TOP, AGX_T8103_UAT_OAS);
	if (fLowerTable == NULL)
		return B_NO_MEMORY;

	// the firmware caches "private" and "gpu-ro": their frees wait for a
	// cache flush
	fPrivate.Init("private", fKernelTable, kIovaPrivate, kIovaGpuRO,
		AGX_PROT_FW_PRIV_RW, 1024 * 1024, 0x80, true);
	fGpuRO.Init("gpu-ro", fKernelTable, kIovaGpuRO, kIovaShared,
		AGX_PROT_GPU_RO_FW_PRIV_RW, 1024 * 1024, 0x80, true);
	fShared.Init("shared", fKernelTable, kIovaShared, kIovaSharedRO,
		AGX_PROT_FW_SHARED_RW, 1024 * 1024);
	fSharedRO.Init("shared-ro", fKernelTable, kIovaSharedRO, kIovaGpu,
		AGX_PROT_FW_SHARED_RO, 64 * 1024);
	fGpu.Init("gpu", fKernelTable, kIovaGpu, kIovaRTKit,
		AGX_PROT_GPU_FW_SHARED_RW, 64 * 1024);
	// the firmware writes user time stamps only into its window for them
	// (gpu.rs, IOVA_KERN_TIMESTAMP_RANGE): elsewhere it leaves them alone
	fTimestamps.Init("timestamps", fKernelTable, kIovaTimestamps,
		kIovaTimestampsEnd, AGX_PROT_FW_SHARED_RW, 64 * 1024);
	fRTKitMemory.Init(fKernelTable);
	return B_OK;
}


bool
AppleAGX::_HandoffLock()
{
	// Dekker's algorithm with the firmware (mmu.rs, Handoff::lock()); the
	// firmware holds it for microseconds, a second is a firmware that hangs
	bigtime_t start = system_time();
	store(&fHandoff->lock_ap, 1);
	memory_sync();
	while (load(&fHandoff->lock_fw) != 0) {
		if (load(&fHandoff->turn) != 0) {
			store(&fHandoff->lock_ap, 0);
			while (load(&fHandoff->turn) != 0) {
				if (system_time() - start > 1000000)
					return false;
			}
			store(&fHandoff->lock_ap, 1);
			memory_sync();
		}
		if (system_time() - start > 1000000) {
			store(&fHandoff->lock_ap, 0);
			return false;
		}
	}
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	return true;
}


void
AppleAGX::_HandoffUnlock()
{
	store(&fHandoff->turn, (uint32)1);
	store(&fHandoff->lock_ap, (uint8)0);
}


status_t
AppleAGX::_HandoffInit()
{
	store(&fHandoff->magic_ap, kPPLMagic);
	store(&fHandoff->cur_slot, (uint32)0);
	store(&fHandoff->unk3, (uint64)0);
	memory_sync();

	bigtime_t start = system_time();
	if (!_HandoffLock()) {
		snprintf(fFailure, sizeof(fFailure), "handoff: its lock is held "
			"(lock_fw %u, turn %" B_PRIu32 ")", fHandoff->lock_fw,
			fHandoff->turn);
		return B_TIMED_OUT;
	}
	while (system_time() - start < 1000000) {
		if (load(&fHandoff->magic_fw) == kPPLMagic)
			break;
		_HandoffUnlock();
		snooze(1000);
		if (!_HandoffLock()) {
			snprintf(fFailure, sizeof(fFailure), "handoff: the firmware "
				"holds its lock");
			return B_TIMED_OUT;
		}
	}
	uint64 magic = load(&fHandoff->magic_fw);
	_HandoffUnlock();
	if (magic != kPPLMagic) {
		snprintf(fFailure, sizeof(fFailure), "handoff: the firmware did not "
			"answer in 1 s (its magic %#" B_PRIx64 ")", magic);
		return B_TIMED_OUT;
	}
	fHandoffTime = system_time() - start;

	for (uint32 i = 0; i <= AGX_UAT_NUM_CONTEXTS; i++) {
		store(&fHandoff->flush[i].state, (uint64)0);
		store(&fHandoff->flush[i].address, (uint64)0);
		store(&fHandoff->flush[i].size, (uint64)0);
	}
	memory_sync();

	// TTB slot 0: our lower half, the boot loader's kernel half; the others
	// empty
	if (!_HandoffLock()) {
		snprintf(fFailure, sizeof(fFailure), "handoff: the firmware holds "
			"its lock");
		return B_TIMED_OUT;
	}
	store(&fTTBS[0].ttb0, fLowerTable->TTB() | AGX_TTBR_VALID);
	store(&fTTBS[0].ttb1, (uint64)fRegions[1] | AGX_TTBR_VALID);
	for (uint32 i = 1; i < AGX_UAT_NUM_CONTEXTS; i++) {
		store(&fTTBS[i].ttb0, (uint64)0);
		store(&fTTBS[i].ttb1, (uint64)0);
	}
	memory_sync();
	_HandoffUnlock();
	return B_OK;
}


//	#pragma mark - init data, channels


status_t
AppleAGX::_MakeTx(TxChannel& channel, GpuHeap& ringHeap, uint32 count,
	uint32 messageSize, bool fwctl)
{
	void* state;
	uint64 stateGpu;
	status_t status = fShared.Allocate(fwctl ? sizeof(FwCtlChannelState)
		: sizeof(ChannelState), &state, &stateGpu);
	if (status != B_OK)
		return status;
	void* ring;
	uint64 ringGpu;
	status = ringHeap.Allocate(count * messageSize, &ring, &ringGpu);
	if (status != B_OK)
		return status;
	if (fwctl) {
		FwCtlChannelState* s = (FwCtlChannelState*)state;
		channel.read_ptr = &s->read_ptr;
		channel.write_ptr = &s->write_ptr;
	} else {
		ChannelState* s = (ChannelState*)state;
		channel.read_ptr = &s->read_ptr;
		channel.write_ptr = &s->write_ptr;
	}
	channel.ring = (uint8*)ring;
	channel.count = count;
	channel.message_size = messageSize;
	channel.wptr = 0;
	channel.raw.state = gpu_pointer(stateGpu);
	channel.raw.ring = gpu_pointer(ringGpu);
	return B_OK;
}


status_t
AppleAGX::_MakeRx(RxChannel& channel, uint32 count, uint32 messageSize,
	uint32 subChannels)
{
	void* state;
	uint64 stateGpu;
	status_t status = fShared.Allocate(subChannels * sizeof(ChannelState),
		&state, &stateGpu);
	if (status != B_OK)
		return status;
	void* ring;
	uint64 ringGpu;
	status = fShared.Allocate(subChannels * count * messageSize, &ring,
		&ringGpu);
	if (status != B_OK)
		return status;
	channel.state = (ChannelState*)state;
	channel.ring = (uint8*)ring;
	channel.count = count;
	channel.message_size = messageSize;
	channel.sub_channels = subChannels;
	channel.raw.state = gpu_pointer(stateGpu);
	channel.raw.ring = gpu_pointer(ringGpu);
	return B_OK;
}


status_t
AppleAGX::_BuildInitData()
{
#define ALLOCATE(heap, type, pointer, gpu) \
	do { \
		void* _address; \
		status_t _status = (heap).Allocate(sizeof(type), &_address, &(gpu)); \
		if (_status != B_OK) \
			return _status; \
		pointer = (type*)_address; \
	} while (false)
#define ALLOCATE_ARRAY(heap, size, gpu) \
	do { \
		void* _address; \
		status_t _status = (heap).Allocate((size), &_address, &(gpu)); \
		if (_status != B_OK) \
			return _status; \
	} while (false)

	uint64 hwdataA, hwdataB, globals, fwStatus, runtimePointers;
	ALLOCATE(fPrivate, HwDataA, fHwDataA, hwdataA);
	ALLOCATE(fPrivate, HwDataB, fHwDataB, hwdataB);
	build_hwdata_a(*fHwDataA, fPower, fId);
	build_hwdata_b(*fHwDataB, fPower, fId, fRegions[0]);

	// RuntimePointers' own objects (initdata.rs, runtime_pointers())
	GpuGlobalStatsVtx* statsVtx;
	GpuGlobalStatsFrag* statsFrag;
	GpuStatsComp* statsComp;
	uint64 statsVtxGpu, statsFragGpu, statsCompGpu;
	ALLOCATE(fPrivate, GpuGlobalStatsVtx, statsVtx, statsVtxGpu);
	ALLOCATE(fPrivate, GpuGlobalStatsFrag, statsFrag, statsFragGpu);
	ALLOCATE(fPrivate, GpuStatsComp, statsComp, statsCompGpu);
	fStatsVtxGpu = statsVtxGpu;
	fStatsFragGpu = statsFragGpu;
	fStatsCompGpu = statsCompGpu;
	statsFrag->stats.cur_stamp_id = -1;
	statsFrag->stats.unk_id = -1;
	(void)statsVtx;
	(void)statsComp;
	uint64 unk190, unk198, unk1b8, unk1c0, unk1c8;
	ALLOCATE_ARRAY(fPrivate, 0x80, unk190);
	ALLOCATE_ARRAY(fPrivate, 0xc0, unk198);
	ALLOCATE_ARRAY(fPrivate, 0x1000, unk1b8);
	ALLOCATE_ARRAY(fPrivate, 0x300, unk1c0);
	ALLOCATE_ARRAY(fPrivate, 0x1000, unk1c8);

	// the buffer manager's control page, mapped twice (gpu.rs)
	{
		void* address;
		virtual_address_restrictions virtualRestrictions = {};
		virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
		physical_address_restrictions physicalRestrictions = {};
		physicalRestrictions.alignment = AGX_UAT_PAGE_SIZE;
		fBufferManagerArea = create_area_etc(B_SYSTEM_TEAM,
			"apple_agx buffer manager control", AGX_UAT_PAGE_SIZE,
			B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0,
			&virtualRestrictions, &physicalRestrictions, &address);
		if (fBufferManagerArea < 0)
			return fBufferManagerArea;
		memset(address, 0, AGX_UAT_PAGE_SIZE);
		physical_entry entry;
		status_t status = get_memory_map(address, B_PAGE_SIZE, &entry, 1);
		if (status == B_OK) {
			status = fLowerTable->Map(AGX_IOVA_KERN_GPU_BUFMGR_LOW,
				entry.address, AGX_UAT_PAGE_SIZE, AGX_PROT_GPU_SHARED_RW);
		}
		if (status == B_OK) {
			status = fKernelTable->Map(AGX_IOVA_KERN_GPU_BUFMGR_HIGH,
				entry.address, AGX_UAT_PAGE_SIZE, AGX_PROT_FW_SHARED_RW);
		}
		if (status != B_OK)
			return status;
	}

	ALLOCATE(fPrivate, RuntimePointers, fRuntimePointers, runtimePointers);
	RuntimePointers& rp = *fRuntimePointers;
	rp.stats_vtx = gpu_pointer(statsVtxGpu);
	rp.stats_frag = gpu_pointer(statsFragGpu);
	rp.stats_comp = gpu_pointer(statsCompGpu);
	rp.hwdata_a = gpu_pointer(hwdataA);
	rp.unkptr_190 = gpu_pointer(unk190);
	rp.unkptr_198 = gpu_pointer(unk198);
	rp.hwdata_b = gpu_pointer(hwdataB);
	rp.hwdata_b_2 = gpu_pointer(hwdataB);
	rp.unkptr_1b8 = gpu_pointer(unk1b8);
	rp.unkptr_1c0 = gpu_pointer(unk1c0);
	rp.unkptr_1c8 = gpu_pointer(unk1c8);
	rp.buffer_mgr_ctl_gpu_addr = gpu_pointer(AGX_IOVA_KERN_GPU_BUFMGR_LOW);
	rp.buffer_mgr_ctl_fw_addr = gpu_pointer(AGX_IOVA_KERN_GPU_BUFMGR_HIGH);
	rp.gpu_scratch.unk_6b38 = 0xff;

	ALLOCATE(fPrivate, Globals, fGlobals, globals);
	build_globals(*fGlobals, fPower);
	// 0xb (soft faults) unless the lab's settings say otherwise
	fGlobals->fault_control = fFaultControl;
	ALLOCATE(fShared, FwStatus, fFwStatus, fwStatus);

	uint64 unkBuf;
	ALLOCATE_ARRAY(fSharedRO, 0x4000, unkBuf);

	ALLOCATE(fPrivate, InitData, fInitData, fInitDataGpu);
	InitData& init = *fInitData;
	init.ver_info[0] = 0x6ba0;
	init.ver_info[1] = 0x1f28;
	init.ver_info[2] = 0x601;
	init.ver_info[3] = 0xb0;
	init.unk_buf = gpu_pointer(unkBuf);
	init.runtime_pointers = gpu_pointer(runtimePointers);
	init.globals = gpu_pointer(globals);
	init.fw_status = gpu_pointer(fwStatus);
	init.uat_page_size = 0x4000;
	init.uat_page_bits = 14;
	init.uat_num_levels = 3;
	init.uat_level_info[0] = uat_level_info(36, 8);
	init.uat_level_info[1] = uat_level_info(25, 2048);
	init.uat_level_info[2] = uat_level_info(14, 2048);
	init.host_mapped_fw_allocations = 1;

	// the channels (gpu.rs, make_mgr())
	for (uint32 i = 0; i < kPipes; i++) {
		for (uint32 type = 0; type < 3; type++) {
			status_t status = _MakeTx(fPipes[type][i], fPrivate, kTxRingSize,
				sizeof(PipeMsg), false);
			if (status != B_OK)
				return status;
		}
		rp.pipes[i].vtx = fPipes[AGX_PIPE_VERTEX][i].raw;
		rp.pipes[i].frag = fPipes[AGX_PIPE_FRAGMENT][i].raw;
		rp.pipes[i].comp = fPipes[AGX_PIPE_COMPUTE][i].raw;
	}
	status_t status = _MakeTx(fFwCtl, fShared, kTxRingSize, sizeof(FwCtlMsg),
		true);
	if (status == B_OK) {
		status = _MakeTx(fDeviceControl, fPrivate, kTxRingSize,
			sizeof(DeviceControlMsg), false);
	}
	if (status == B_OK)
		status = _MakeRx(fEvents, kEventRingSize, sizeof(EventMsg), 1);
	if (status == B_OK) {
		status = _MakeRx(fFwLog, AGX_FWLOG_RING_SIZE, sizeof(RawFwLogMsg),
			AGX_FWLOG_LEVELS);
	}
	if (status == B_OK)
		status = _MakeRx(fKTrace, kKTraceRingSize, sizeof(RawKTraceMsg), 1);
	if (status == B_OK)
		status = _MakeRx(fStats, kStatsRingSize, sizeof(StatsMsg), 1);
	if (status != B_OK)
		return status;
	void* payload;
	status = fShared.Allocate(AGX_FWLOG_BUFFER_SIZE * AGX_FWLOG_LEVELS
		* sizeof(RawFwLogPayloadMsg), &payload, &fFwLogPayloadGpu);
	if (status != B_OK)
		return status;
	fFwLogPayload = (RawFwLogPayloadMsg*)payload;

	fFwStatus->fwctl_channel = fFwCtl.raw;
	rp.device_control = fDeviceControl.raw;
	rp.event = fEvents.raw;
	rp.fw_log = fFwLog.raw;
	rp.ktrace = fKTrace.raw;
	rp.stats = fStats.raw;
	rp.fwlog_buf = gpu_pointer(fFwLogPayloadGpu);

#ifdef AGX_CRASH_TEST
	if (fCrashTest) {
		// a pointer to nothing: the firmware's first look at HwDataB faults
		TRACE_ALWAYS("crash test: HwDataB points to unmapped memory\n");
		rp.hwdata_b = gpu_pointer(kIovaPrivate + 0x5000000000ULL);
		rp.hwdata_b_2 = rp.hwdata_b;
	}
#endif

#undef ALLOCATE
#undef ALLOCATE_ARRAY
	return B_OK;
}


status_t
AppleAGX::_MapIO()
{
	for (uint32 i = 0; i < AGX_IO_MAPPING_SLOTS; i++) {
		const IOMappingConfig& map = kT8103IOMappings[i];
		if (map.size == 0)
			continue;
		uint64 offset = map.base & AGX_UAT_PAGE_MASK;
		uint64 base = map.base - offset;
		uint64 end = ROUNDUP(map.base + map.size, AGX_UAT_PAGE_SIZE);
		uint64 size = end - base;
		uint64 iova = fNextMMIO;
		if (iova + size > kIovaMMIOEnd)
			return B_NO_MEMORY;
		fNextMMIO += size + AGX_UAT_PAGE_SIZE;
		status_t status = fKernelTable->Map(iova, base, size, map.writable
			? AGX_PROT_FW_MMIO_RW : AGX_PROT_FW_MMIO_RO);
		if (status != B_OK)
			return status;
		if (fTrace) {
			TRACE_ALWAYS("I/O mapping %" B_PRIu32 " (%s): %#" B_PRIx64 ":%#"
				B_PRIx64 " -> %#" B_PRIx64 "\n", i, map.name, base, size, iova);
		}
		IOMapping& out = fHwDataB->io_mappings[i];
		out.phys_addr = gpu_pointer(map.base);
		out.virt_addr = gpu_pointer(iova + offset);
		out.total_size = map.size;
		out.element_size = map.size;
		out.readwrite = gpu_pointer(map.writable ? 1 : 0);
	}
	return B_OK;
}


status_t
AppleAGX::_Doorbell(uint64 message)
{
	return fRTKit.Send(kEndpointDoorbell, message);
}


status_t
AppleAGX::_SendDeviceControl(uint32 type, const void* payload,
	size_t payloadSize, bigtime_t* _latency)
{
	TxChannel& ch = fDeviceControl;
	uint32 next = (ch.wptr + 1) % ch.count;
	if (next == load(ch.read_ptr))
		return B_BUSY;
	DeviceControlMsg* message = (DeviceControlMsg*)(ch.ring
		+ ch.wptr * ch.message_size);
	memset(message, 0, sizeof(*message));
	message->type = type;
	if (payload != NULL)
		memcpy(message->raw, payload, payloadSize);
	memory_sync();
	store(ch.write_ptr, next);
	ch.wptr = next;
	fDeviceControlSent++;
	if (!fRTKitUp) {
		// before the boot: the firmware finds it with the init data
		return B_OK;
	}

	bigtime_t start = system_time();
	status_t status = _Doorbell(kMessageTxDoorbell | kDoorbellDeviceControl);
	if (status != B_OK)
		return status;
	while (load(ch.read_ptr) != next) {
		if (system_time() - start > 1000000)
			return B_TIMED_OUT;
		if (fRTKit.HasCrashed())
			return B_DEV_NOT_READY;
		spin(10);
	}
	fDeviceControlTaken++;
	if (_latency != NULL)
		*_latency = system_time() - start;
	return B_OK;
}


status_t
AppleAGX::_Start()
{
	// Not a second time in one boot: the firmware cannot be started again.
	if (find_area(APPLE_AGX_MARKER_AREA) >= 0) {
		snprintf(fFailure, sizeof(fFailure), "the firmware was started "
			"earlier in this boot (driver reloaded?): left alone");
		return B_BUSY;
	}

	fStartTime = system_time();
	status_t status = _InitUat();
	if (status != B_OK) {
		if (fFailure[0] == '\0')
			snprintf(fFailure, sizeof(fFailure), "UAT: %s", strerror(status));
		return status;
	}
	status = fRTKit.Init(fASC, fMailbox, &fRTKitMemory);
	if (status != B_OK) {
		snprintf(fFailure, sizeof(fFailure), "RTKit: %s", strerror(status));
		return status;
	}

	// The coprocessor's CPU first, so that its firmware sets up the
	// handoff (driver.rs: "Start the coprocessor CPU, so UAT can initialize
	// the handoff").
	void* marker;
	fMarkerArea = create_area(APPLE_AGX_MARKER_AREA, &marker,
		B_ANY_KERNEL_ADDRESS, B_PAGE_SIZE, B_FULL_LOCK,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	void* address;
	area_id area = map_physical_memory("apple_agx asc", fASC, B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&address);
	if (area < 0)
		return area;
	volatile uint32* control = (volatile uint32*)address
		+ kASCCPUControl / 4;
	*control = *control | kASCCPURun;
	delete_area(area);
	fState = STATE_HANDOFF;

	// the GPU's fault register (regs.rs, FAULT_INFO), read on a fault event
	void* sgx;
	fSGXFaultArea = map_physical_memory("apple_agx sgx fault",
		fSGX + ROUNDDOWN(kSGXFaultInfo, B_PAGE_SIZE), B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &sgx);
	if (fSGXFaultArea >= 0) {
		fSGXFaultInfo = (volatile uint64*)((uint8*)sgx
			+ (kSGXFaultInfo & (B_PAGE_SIZE - 1)));
	}

	status = _HandoffInit();
	if (status != B_OK)
		return status;
	TRACE_ALWAYS("handoff: the firmware answered after %" B_PRId64 " us; TTB "
		"slot 0 set\n", fHandoffTime);

	status = _BuildInitData();
	if (status == B_OK)
		status = _MapIO();
	if (status != B_OK) {
		snprintf(fFailure, sizeof(fFailure), "init data: %s",
			strerror(status));
		return status;
	}
	TRACE_ALWAYS("init data at %#" B_PRIx64 ": private %" B_PRIuSIZE
		", shared %" B_PRIuSIZE ", shared RO %" B_PRIuSIZE " bytes; %"
		B_PRIu32 " table pages\n", fInitDataGpu, fPrivate.Used(),
		fShared.Used(), fSharedRO.Used(), fUatMemory.UsedTables());

	// gpu.rs, init()
	status = _SendDeviceControl(AGX_DC_INITIALIZE, NULL, 0, NULL);
	if (status != B_OK)
		return status;

	fRTKit.SetHandler(&_HandleMessage, this);
	fRTKit.SetTrace(fTrace);
	if (fMailboxVector >= 0) {
		status = fRTKit.EnableInterrupt(fMailboxVector);
		if (status != B_OK) {
			TRACE_ALWAYS("no mailbox interrupt (%s): polled\n",
				strerror(status));
		}
	}
	bigtime_t rtkitStart = system_time();
	status = fRTKit.BootStarted();
	if (status != B_OK) {
		snprintf(fFailure, sizeof(fFailure), "RTKit boot: %s",
			strerror(status));
		return status;
	}
	fRTKitUp = true;
	fRTKitTime = system_time() - rtkitStart;
	status = fRTKit.StartEndpoint(kEndpointFirmware);
	if (status == B_OK)
		status = fRTKit.StartEndpoint(kEndpointDoorbell);
	if (status == B_OK) {
		status = fRTKit.Send(kEndpointFirmware,
			kMessageInit | (fInitDataGpu & kInitDataMask));
	}
	bigtime_t initSent = system_time();
	if (status == B_OK)
		status = _Doorbell(kMessageTxDoorbell | kDoorbellDeviceControl);
	if (status == B_OK)
		status = _Doorbell(kMessageTxDoorbell | kDoorbellKick);
	if (status != B_OK) {
		snprintf(fFailure, sizeof(fFailure), "init message: %s",
			strerror(status));
		return status;
	}

	// "Initialize" taken off the ring: the firmware accepted the init data
	while (load(fDeviceControl.read_ptr) != fDeviceControl.wptr) {
		fRTKit.Poll();
		if (fRTKit.HasCrashed()) {
			snprintf(fFailure, sizeof(fFailure), "the firmware crashed while "
				"taking the init data");
			fState = STATE_CRASHED;
			fCrashes++;
			return B_DEV_NOT_READY;
		}
		if (system_time() - initSent > 2000000) {
			snprintf(fFailure, sizeof(fFailure), "the firmware did not take "
				"\"Initialize\" in 2 s (read pointer %" B_PRIu32 ")",
				load(fDeviceControl.read_ptr));
			return B_TIMED_OUT;
		}
		snooze(100);
	}
	fDeviceControlTaken++;
	fDeviceControlLatency[0] = system_time() - initSent;
	fInitializedTime = system_time() - fStartTime;
	fState = STATE_INITIALIZED;
	TRACE_ALWAYS("initialized: RTKit up in %" B_PRId64 " us, \"Initialize\" "
		"taken %" B_PRId64 " us after the init message, %" B_PRId64 " us from "
		"the start\n", fRTKitTime, fDeviceControlLatency[0],
		fInitializedTime);

	// A second command: the cache flush Linux uses ("DestroyContext" of no
	// context), then the idle time stamp update m1n1 sends after its init.
	DeviceControlDestroyContext flush = {};
	flush.ctx_0 = 0xff;
	flush.ctx_1 = 0xff;
	status = _SendDeviceControl(AGX_DC_DESTROY_CONTEXT, &flush, sizeof(flush),
		&fDeviceControlLatency[1]);
	TRACE_ALWAYS("cache flush (DestroyContext, no context): %s, %" B_PRId64
		" us\n", strerror(status), fDeviceControlLatency[1]);
	if (status == B_OK && fIdleTimestamp) {
		status = _SendDeviceControl(AGX_DC_UPDATE_IDLE_TS, NULL, 0,
			&fDeviceControlLatency[2]);
		TRACE_ALWAYS("idle time stamp update: %s, %" B_PRId64 " us\n",
			strerror(status), fDeviceControlLatency[2]);
	}
	if (status != B_OK) {
		snprintf(fFailure, sizeof(fFailure), "device control after the "
			"init: %s", strerror(status));
	}
	return B_OK;
}


//	#pragma mark - what the firmware sends


/*static*/ void
AppleAGX::_HandleMessage(void* cookie, uint32 endpoint, uint64 message)
{
	AppleAGX* self = (AppleAGX*)cookie;
	if (endpoint == kEndpointFirmware && message == kMessageRxDoorbell) {
		self->fRxDoorbells++;
		self->_PollChannels();
		return;
	}
	if (self->fUnknownMessages++ < 8) {
		TRACE_ALWAYS("unknown message %#" B_PRIx64 " on endpoint %#" B_PRIx32
			"\n", message, endpoint);
	}
}


void
AppleAGX::_PollChannels()
{
	if (fState != STATE_INITIALIZED)
		return;
	_PollFwLog();
	_PollKTrace();
	_PollStats();
	_PollEvents();
}


void
AppleAGX::_PollFwLog()
{
	RxChannel& ch = fFwLog;
	for (uint32 level = 0; level < AGX_FWLOG_LEVELS; level++) {
		uint32 wptr = load(&ch.state[level].write_ptr);
		if (wptr >= ch.count) {
			fLogErrors++;
			continue;
		}
		while (ch.rptr[level] != wptr) {
			const RawFwLogMsg* message = (const RawFwLogMsg*)(ch.ring
				+ (level * ch.count + ch.rptr[level]) * ch.message_size);
			uint64 index = message->msg_index.value;
			if (message->msg_type != 2 || index >= AGX_FWLOG_BUFFER_SIZE) {
				fLogErrors++;
			} else {
				const RawFwLogPayloadMsg& payload = fFwLogPayload[
					level * AGX_FWLOG_BUFFER_SIZE + index];
				if (payload.msg_type != 3) {
					fLogErrors++;
				} else {
					char text[sizeof(payload.msg) + 1];
					memcpy(text, payload.msg, sizeof(payload.msg));
					text[sizeof(payload.msg)] = '\0';
					fLogMessages[level]++;
					// levels 0 and 1 are chatty (debug, info)
					if (level >= 2 || fTrace || fLogMessages[level] <= 20) {
						TRACE_ALWAYS("firmware log %" B_PRIu32 ": %s\n", level,
							text);
					}
				}
			}
			ch.rptr[level] = (ch.rptr[level] + 1) % ch.count;
			store(&ch.state[level].read_ptr, ch.rptr[level]);
		}
	}
}


void
AppleAGX::_PollKTrace()
{
	RxChannel& ch = fKTrace;
	uint32 wptr = load(&ch.state[0].write_ptr);
	while (wptr < ch.count && ch.rptr[0] != wptr) {
		fKTraceMessages++;
		ch.rptr[0] = (ch.rptr[0] + 1) % ch.count;
		store(&ch.state[0].read_ptr, ch.rptr[0]);
	}
}


void
AppleAGX::_PollStats()
{
	RxChannel& ch = fStats;
	uint32 wptr = load(&ch.state[0].write_ptr);
	while (wptr < ch.count && ch.rptr[0] != wptr) {
		const StatsMsg* message = (const StatsMsg*)(ch.ring
			+ ch.rptr[0] * ch.message_size);
		uint32 type = message->type;
		fStatsMessages[type < 16 ? type : 15]++;
		bigtime_t now = system_time();
		if (type == AGX_STATS_POWER_ON) {
			fPoweredOn = true;
			fLastPowerOn = now;
			if (fLastKick != 0 && now - fLastKick < 100000)
				fPowerOnAfterKick++;
			if (fTrace) {
				TRACE_ALWAYS("GPU on, after %" B_PRIu64 " ticks off\n",
					message->power_on.off_time.value);
			}
		} else if (type == AGX_STATS_POWER_OFF) {
			fPoweredOn = false;
			fLastPowerOff = now;
			if (fTrace) {
				TRACE_ALWAYS("GPU off, after %" B_PRIu64 " ticks on\n",
					message->power_off.on_time.value);
			}
		}
		ch.rptr[0] = (ch.rptr[0] + 1) % ch.count;
		store(&ch.state[0].read_ptr, ch.rptr[0]);
	}
}


void
AppleAGX::_PollEvents()
{
	RxChannel& ch = fEvents;
	uint32 wptr = load(&ch.state[0].write_ptr);
	while (wptr < ch.count && ch.rptr[0] != wptr) {
		const EventMsg* message = (const EventMsg*)(ch.ring
			+ ch.rptr[0] * ch.message_size);
		uint32 type = message->type;
		fEventMessages[type < 16 ? type : 15]++;
		switch (type) {
			case AGX_EVENT_FLAG:
				// stamps were written: the waiters look at them themselves
				fEventFlags++;
				break;
			case AGX_EVENT_FAULT:
				_HandleFault(-1, false);
				break;
			case AGX_EVENT_TIMEOUT:
				// gpu.rs, handle_timeout(): a fault if the register has one,
				// and the halted firmware resumed either way
				TRACE_ALWAYS("event: timeout, counter %" B_PRIu32 ", slot %"
					B_PRId32 "\n", message->timeout.counter,
					message->timeout.event_slot);
				fTimeouts++;
				_HandleFault(message->timeout.event_slot, true);
				break;
			case AGX_EVENT_CHANNEL_ERROR:
				TRACE_ALWAYS("event: channel error %" B_PRIu32 ", pipe %"
					B_PRIu32 ", slot %" B_PRIu32 ", value %#" B_PRIx32 "\n",
					message->channel_error.error_type,
					message->channel_error.pipe_type,
					message->channel_error.event_slot,
					message->channel_error.event_value);
				break;
			case AGX_EVENT_GROW_TVB:
				// answered by the thread, outside of RTKit's message handler
				TRACE_ALWAYS("event: the tiler heap of VM slot %" B_PRIu32
					", buffer slot %" B_PRIu32 " wants to grow now\n",
					message->grow_tvb.vm_slot, message->grow_tvb.buffer_slot);
				if (fPendingGrowCount < B_COUNT_OF(fPendingGrows)) {
					fPendingGrows[fPendingGrowCount].vm_slot
						= message->grow_tvb.vm_slot;
					fPendingGrows[fPendingGrowCount].buffer_slot
						= message->grow_tvb.buffer_slot;
					fPendingGrows[fPendingGrowCount].counter
						= message->grow_tvb.counter;
					fPendingGrowCount++;
				}
				break;
			default:
				TRACE_ALWAYS("event %" B_PRIu32 " from the firmware\n", type);
				break;
		}
		ch.rptr[0] = (ch.rptr[0] + 1) % ch.count;
		store(&ch.state[0].read_ptr, ch.rptr[0]);
	}
}


void
AppleAGX::_SamplePower()
{
	if (fState != STATE_INITIALIZED)
		return;
	uint32 status = load(&fHwDataA->pwr_status);
	if (status != fLastPwrStatus) {
		fPwrStatusChanges++;
		fLastPwrStatus = status;
	}
	uint32 idle = load(&fRuntimePointers->gpu_scratch.gpu_idle);
	if (idle != fLastGpuIdle) {
		fGpuIdleChanges++;
		fLastGpuIdle = idle;
	}
}


//	#pragma mark - the thread


/*static*/ status_t
AppleAGX::_ThreadEntry(void* data)
{
	((AppleAGX*)data)->_Run();
	return B_OK;
}


void
AppleAGX::_Run()
{
	MutexLocker locker(fLock);
	status_t status = _Probe();
	if (status != B_OK) {
		TRACE_ALWAYS("not used: %s\n", fProbeResult);
		fState = STATE_FAILED;
		return;
	}
	if (!fStartFirmware) {
		TRACE_ALWAYS("probe only (\"start false\"): the firmware is not "
			"contacted\n");
		return;
	}
	status = _Start();
	if (status != B_OK) {
		if (fRTKit.HasCrashed()) {
			fState = STATE_CRASHED;
			if (fCrashes == 0)
				fCrashes++;
		} else if (fState != STATE_CRASHED)
			fState = STATE_FAILED;
		TRACE_ALWAYS("not started: %s (%s)\n", fFailure, strerror(status));
		if (!fRTKitUp)
			return;
	}

	bigtime_t lastSample = 0;
	while (!fQuit) {
		locker.Unlock();
		fRTKit.WaitForMessage(100000);
		locker.Lock();
		if (fQuit)
			break;
		if (fState == STATE_CRASHED)
			continue;
		if (fRTKit.Poll() != B_OK && fRTKit.HasCrashed()) {
			fCrashes++;
			_DeviceLost("the firmware crashed");
			continue;
		}
		_PollChannels();
		if (fState == STATE_INITIALIZED) {
			for (uint32 i = 0; i < fPendingGrowCount; i++) {
				_GrowTvbNow(fPendingGrows[i].vm_slot,
					fPendingGrows[i].buffer_slot, fPendingGrows[i].counter);
			}
			fPendingGrowCount = 0;
			_RetireJobs();
			_CheckProgress();
		}
		if (system_time() - lastSample > 100000) {
			_SamplePower();
			lastSample = system_time();
			// buffers no team maps any more (agx_memory.h)
			agx_memory_collect();
		}
	}
}


status_t
AppleAGX::Init()
{
	status_t status = _ReadSettings();
	if (status != B_OK)
		return status;
	// What the device tree says is checked before anything is touched: on
	// anything but the firmware this driver knows (and the memory and
	// registers it needs), no device is published, and Mesa's asahi vendor
	// leaves the screen to the next one.
	status = _FindDevice();
	if (status != B_OK) {
		TRACE_ALWAYS("not used: %s\n", fProbeResult);
		return status == B_NOT_SUPPORTED ? B_DEVICE_NOT_FOUND : status;
	}
	fThread = spawn_kernel_thread(&_ThreadEntry, "apple_agx",
		B_NORMAL_PRIORITY, this);
	if (fThread < 0)
		return fThread;
	resume_thread(fThread);
	return B_OK;
}


void
AppleAGX::Uninit()
{
	fQuit = true;
	fRTKit.Wake();
	if (fThread >= 0) {
		status_t result;
		wait_for_thread(fThread, &result);
		fThread = -1;
	}
}


status_t
AppleAGX::ReadStatus(char* buffer, size_t* _length, off_t position)
{
	static const char* kStates[] = { "off", "probed", "handoff",
		"initialized", "failed", "crashed" };
	char* report = (char*)malloc(4096);
	if (report == NULL)
		return B_NO_MEMORY;
	MutexLocker locker(fLock);
	_SamplePower();
	size_t length = snprintf(report, 4096,
		"state: %s%s%s\n"
		"probe: %s\n"
		"reserved memory: %s\n"
		"blobs: %s\n",
		kStates[fState], fFailure[0] != '\0' ? "; " : "", fFailure,
		fProbeResult, fReservedResult, fBlobResult);
	if (fState == STATE_INITIALIZED || fState == STATE_CRASHED) {
		bigtime_t now = system_time();
		length += snprintf(report + length, 4096 - length,
			"handoff: %" B_PRId64 " us; RTKit: %" B_PRId64 " us; initialized "
			"%" B_PRId64 " us after the start\n"
			"device control: %" B_PRIu32 " sent, %" B_PRIu32 " taken (%"
			B_PRId64 ", %" B_PRId64 ", %" B_PRId64 " us)\n"
			"firmware: %" B_PRIu32 " doorbells, %" B_PRIu32 " unknown "
			"messages, crashed %" B_PRIu32 "\n"
			"log: %" B_PRIu32 " %" B_PRIu32 " %" B_PRIu32 " %" B_PRIu32 " %"
			B_PRIu32 " %" B_PRIu32 " (levels 0 to 5), %" B_PRIu32 " bad\n"
			"stats: power %" B_PRIu32 ", on %" B_PRIu32 ", off %" B_PRIu32
			", utilization %" B_PRIu32 ", average power %" B_PRIu32 ", power "
			"state %" B_PRIu32 ", busy %" B_PRIu32 ", other %" B_PRIu32 "\n"
			"events: %" B_PRIu32 "; ktrace %" B_PRIu32 "\n"
			"power: GPU %s, last on %" B_PRId64 " ms ago, last off %" B_PRId64
			" ms ago; kicks %" B_PRIu32 ", on after a kick %" B_PRIu32 "\n"
			"hwdata_a.pwr_status %" B_PRIu32 " (%" B_PRIu32 " changes), "
			"gpu_idle %" B_PRIu32 " (%" B_PRIu32 " changes), pending "
			"submissions %" B_PRIu32 "\n",
			fHandoffTime, fRTKitTime, fInitializedTime,
			fDeviceControlSent, fDeviceControlTaken,
			fDeviceControlLatency[0], fDeviceControlLatency[1],
			fDeviceControlLatency[2],
			fRxDoorbells, fUnknownMessages, fCrashes,
			fLogMessages[0], fLogMessages[1], fLogMessages[2],
			fLogMessages[3], fLogMessages[4], fLogMessages[5], fLogErrors,
			fStatsMessages[AGX_STATS_POWER],
			fStatsMessages[AGX_STATS_POWER_ON],
			fStatsMessages[AGX_STATS_POWER_OFF],
			fStatsMessages[AGX_STATS_UTILIZATION],
			fStatsMessages[AGX_STATS_AVG_POWER],
			fStatsMessages[AGX_STATS_POWER_STATE],
			fStatsMessages[AGX_STATS_FW_BUSY],
			fStatsMessages[1] + fStatsMessages[5] + fStatsMessages[6]
				+ fStatsMessages[7] + fStatsMessages[8]
				+ fStatsMessages[AGX_STATS_TEMPERATURE]
				+ fStatsMessages[AGX_STATS_PSTATE]
				+ fStatsMessages[AGX_STATS_TEMP_SENSOR] + fStatsMessages[15],
			fEventMessages[0] + fEventMessages[1] + fEventMessages[4]
				+ fEventMessages[7] + fEventMessages[8], fKTraceMessages,
			fPoweredOn ? "on" : "off",
			fLastPowerOn ? (now - fLastPowerOn) / 1000 : -1,
			fLastPowerOff ? (now - fLastPowerOff) / 1000 : -1,
			fKicks, fPowerOnAfterKick,
			fLastPwrStatus, fPwrStatusChanges, fLastGpuIdle, fGpuIdleChanges,
			fGlobals != NULL ? load(&fGlobals->pending_submissions) : 0);
		uint32 files = 0;
		for (AgxFile* file = fFiles; file != NULL; file = file->next)
			files++;
		AgxMemoryStats memory;
		agx_memory_get_stats(memory);
		length += snprintf(report + length, 4096 - length,
			"buffers: %" B_PRIu64 " (%" B_PRIu64 " MiB) in %" B_PRIu64 " runs,"
			" %" B_PRIu64 " of one run; %" B_PRIu64 " freed and still mapped "
			"(%" B_PRIu64 " MiB); %" B_PRIu64 " allocations, %" B_PRIu64
			" failed, %" B_PRIu64 " runs of 16 KiB, %" B_PRIu64 " smaller "
			"runs taken\n", memory.buffers, memory.bytes >> 20, memory.pieces,
			memory.single, memory.waiting, memory.waiting_bytes >> 20,
			memory.allocations, memory.failures, memory.smallest_runs,
			memory.run_failures);
		length += snprintf(report + length, 4096 - length,
			"clients: %" B_PRIu32 " open; jobs %" B_PRIu64 " submitted, %"
			B_PRIu64 " completed, %" B_PRIu32 " in flight; tiler heaps "
			"grown %" B_PRIu32 " times; GPU objects %" B_PRIu32 ", UAT "
			"tables %" B_PRIu32 ", faults %" B_PRIu32 "\n"
			"failures: %" B_PRIu32 " timeouts, %" B_PRIu32 " queues lost, %"
			B_PRIu32 " submissions refused; stalls %" B_PRIu32 " (%" B_PRIu32
			" announced again, %" B_PRIu32 " halts without an event); fault "
			"control %#" B_PRIx32 ", %"
			B_PRIu32 " injected; %" B_PRIu32 " user time stamps written\n"
			"binds: %" B_PRIu64 " binds and unbinds, %" B_PRIu64 " us in all\n",
			files,
			fJobsSubmitted, fJobsCompleted, fJobsInFlight, fTvbGrows,
			_LiveObjects(),
			fUatMemory.UsedTables(), fFaults, fTimeouts, fLostQueues,
			fRefusedSubmissions, fStalls, fRenotifies, fHaltsWithoutEvent,
			fFaultControl, fInjected,
			fTimestampsWritten, fBindOps, (uint64)fBindTime);
	}
	locker.Unlock();
	if (length > 4096)
		length = 4096;
	if (position >= (off_t)length) {
		*_length = 0;
	} else {
		size_t count = min_c(*_length, length - (size_t)position);
		if (user_memcpy(buffer, report + position, count) != B_OK) {
			free(report);
			return B_BAD_ADDRESS;
		}
		*_length = count;
	}
	free(report);
	return B_OK;
}


/*!	The memory scheme the driver uses for everything the GPU maps: one
	physically contiguous, 16 KiB aligned run per object (agx-gpu-plan.md,
	4.3, option 2), under load. Sizes from 16 KiB to 8 MiB, most of them
	small, as a GL program's buffers; up to \a test.live_bytes allocated at
	once, a random one freed when that is reached or an allocation fails.
*/
static status_t
allocation_test(apple_agx_allocation_test& test)
{
	struct Run {
		area_id	area;
		AgxMemory* memory;
		size_t	size;
	};
	// APPLE_AGX_ALLOCATION_RUNS: what buffer objects are made of
	// (agx_memory.h), with buffers of up to 64 MiB too
	bool runsMode = test.mode == APPLE_AGX_ALLOCATION_RUNS;
	const uint32 kMaxRuns = 65536;
	Run* runs = (Run*)malloc(kMaxRuns * sizeof(Run));
	if (runs == NULL)
		return B_NO_MEMORY;
	uint32 count = 0;
	uint64 live = 0;
	uint64 random = test.seed != 0 ? test.seed : 1;
	bigtime_t totalTime = 0;
	bigtime_t end = system_time() + (bigtime_t)test.seconds * 1000000;
	test.allocations = test.frees = test.failures = test.misaligned = 0;
	test.bytes = test.peak_bytes = 0;
	test.max_us = test.over_1ms = test.largest = 0;

	while (system_time() < end) {
		random = random * 6364136223846793005ULL + 1442695040888963407ULL;
		uint32 r = (uint32)(random >> 33);
		// 16 KiB * 2^k: 60 % up to 64 KiB, 30 % up to 1 MiB, 10 % up to 8 MiB
		uint32 bucket = r % 10;
		uint32 shift = bucket < 6 ? (r >> 8) % 3 : bucket < 9
			? 2 + (r >> 8) % 5 : 6 + (r >> 8) % (runsMode ? 7 : 4);
		size_t size = (size_t)AGX_UAT_PAGE_SIZE << shift;
		size += ((r >> 16) % 4) * AGX_UAT_PAGE_SIZE;
		if (size > test.largest)
			test.largest = size;

		bool full = count == kMaxRuns || live + size > test.live_bytes;
		if (!full && runsMode) {
			bigtime_t start = system_time();
			AgxMemory* memory;
			status_t status = agx_memory_allocate(size, &memory);
			bigtime_t took = system_time() - start;
			if (status != B_OK) {
				test.failures++;
				full = true;
			} else {
				totalTime += took;
				if (took > test.max_us)
					test.max_us = took;
				if (took >= 1000)
					test.over_1ms++;
				// every run 16 KiB aligned, all of them the size, cleared
				uint64 total = 0;
				bool bad = false;
				for (uint32 i = 0; i < memory->piece_count; i++) {
					const AgxPiece& piece = memory->pieces[i];
					if (((piece.physical | piece.size) & AGX_UAT_PAGE_MASK) != 0
						|| piece.size == 0)
						bad = true;
					total += piece.size;
				}
				const uint64* words = (const uint64*)memory->address;
				if (total != size || words[0] != 0
					|| words[size / sizeof(uint64) - 1] != 0)
					bad = true;
				if (bad)
					test.misaligned++;
				// dirty it, so that a run handed out again shows uncleared
				memset(memory->address, 0xa5, B_PAGE_SIZE);
				memset(memory->address + size - B_PAGE_SIZE, 0xa5, B_PAGE_SIZE);
				test.pieces += memory->piece_count;
				runs[count].area = -1;
				runs[count].memory = memory;
				runs[count].size = size;
				count++;
				live += size;
				test.allocations++;
				test.bytes += size;
				if (live > test.peak_bytes)
					test.peak_bytes = live;
			}
		} else if (!full) {
			void* address;
			virtual_address_restrictions virtualRestrictions = {};
			virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
			physical_address_restrictions physicalRestrictions = {};
			physicalRestrictions.alignment = AGX_UAT_PAGE_SIZE;
			bigtime_t start = system_time();
			area_id area = create_area_etc(B_SYSTEM_TEAM, "apple_agx test",
				size, B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
				0, 0, &virtualRestrictions, &physicalRestrictions, &address);
			bigtime_t took = system_time() - start;
			if (area < 0) {
				test.failures++;
				full = true;
			} else {
				totalTime += took;
				if (took > test.max_us)
					test.max_us = took;
				if (took >= 1000)
					test.over_1ms++;
				physical_entry entries[2];
				uint32 entryCount = 2;
				if (get_memory_map_etc(B_SYSTEM_TEAM, address, size, entries,
						&entryCount) != B_OK || entryCount != 1
					|| entries[0].size != size
					|| (entries[0].address & AGX_UAT_PAGE_MASK) != 0)
					test.misaligned++;
				runs[count].area = area;
				runs[count].memory = NULL;
				runs[count].size = size;
				count++;
				live += size;
				test.allocations++;
				test.bytes += size;
				if (live > test.peak_bytes)
					test.peak_bytes = live;
			}
		}
		if (full && count > 0) {
			// free a random third of what is there
			for (uint32 i = 0; i < count / 3 + 1 && count > 0; i++) {
				random = random * 6364136223846793005ULL
					+ 1442695040888963407ULL;
				uint32 index = (uint32)(random >> 33) % count;
				if (runs[index].memory != NULL)
					agx_memory_free(runs[index].memory);
				else
					delete_area(runs[index].area);
				live -= runs[index].size;
				runs[index] = runs[--count];
				test.frees++;
			}
		}
	}
	for (uint32 i = 0; i < count; i++) {
		if (runs[i].memory != NULL)
			agx_memory_free(runs[i].memory);
		else
			delete_area(runs[i].area);
		test.frees++;
	}
	free(runs);
	test.mean_us = test.allocations > 0 ? totalTime / test.allocations : 0;
	return B_OK;
}


status_t
AppleAGX::Control(uint32 op, void* buffer, size_t length)
{
	switch (op) {
		case APPLE_AGX_GET_BLOB:
		{
			apple_agx_blob blob;
			if (length < sizeof(blob) || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&blob, buffer, sizeof(blob)) != B_OK)
				return B_BAD_ADDRESS;
			MutexLocker locker(fLock);
			const void* data = NULL;
			uint32 size = 0;
			void* built = NULL;
			if (blob.which < 3) {
				data = fM1n1Blobs[blob.which];
				size = fBlobSizes[blob.which];
			} else if (blob.which < APPLE_AGX_BLOB_COUNT
				&& fState >= STATE_PROBED && fState != STATE_FAILED) {
				// built anew from what the probe read: the init data's own
				// copies may have been changed by the firmware
				if (blob.which == APPLE_AGX_BLOB_HWDATA_A) {
					size = sizeof(HwDataA);
					built = malloc(size);
					if (built != NULL)
						build_hwdata_a(*(HwDataA*)built, fPower, fId);
				} else if (blob.which == APPLE_AGX_BLOB_HWDATA_B) {
					size = sizeof(HwDataB);
					built = malloc(size);
					if (built != NULL) {
						build_hwdata_b(*(HwDataB*)built, fPower, fId,
							fRegions[0]);
					}
				} else {
					size = sizeof(Globals);
					built = malloc(size);
					if (built != NULL)
						build_globals(*(Globals*)built, fPower);
				}
				data = built;
			}
			if (data == NULL) {
				free(built);
				return B_ENTRY_NOT_FOUND;
			}
			status_t status = B_OK;
			if (blob.size < size || !IS_USER_ADDRESS(blob.buffer))
				status = B_BUFFER_OVERFLOW;
			else
				status = user_memcpy(blob.buffer, data, size);
			blob.size = size;
			free(built);
			if (user_memcpy(buffer, &blob, sizeof(blob)) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}

		case APPLE_AGX_KICK:
		{
			MutexLocker locker(fLock);
			if (fState != STATE_INITIALIZED)
				return B_DEV_NOT_READY;
			fKicks++;
			fLastKick = system_time();
			return _Doorbell(kMessageTxDoorbell | kDoorbellKick);
		}

		case APPLE_AGX_ALLOCATION_TEST:
		{
			apple_agx_allocation_test test;
			if (length < sizeof(test) || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&test, buffer, sizeof(test)) != B_OK)
				return B_BAD_ADDRESS;
			if (test.seconds > 3600 || test.live_bytes > (8ULL << 30))
				return B_BAD_VALUE;
			status_t status = allocation_test(test);
			TRACE_ALWAYS("allocation test: %" B_PRIu64 " allocations (%"
				B_PRIu64 " MiB), %" B_PRIu64 " failed, %" B_PRIu64 " not "
				"aligned or contiguous; peak %" B_PRIu64 " MiB; %" B_PRIu32
				" us mean, %" B_PRIu32 " us at most, %" B_PRIu32 " of 1 ms or "
				"more\n", test.allocations, test.bytes >> 20, test.failures,
				test.misaligned, test.peak_bytes >> 20, test.mean_us,
				test.max_us, test.over_1ms);
			if (user_memcpy(buffer, &test, sizeof(test)) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}

		case APPLE_AGX_REPLAY:
		{
			apple_agx_replay replay;
			if (length < sizeof(replay) || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&replay, buffer, sizeof(replay)) != B_OK)
				return B_BAD_ADDRESS;
			replay.error[0] = '\0';
			MutexLocker locker(fLock);
			if (fReplayBusy)
				return B_BUSY;
			fReplayBusy = true;
			status_t status = _Replay(replay);
			fReplayBusy = false;
			locker.Unlock();
			if (user_memcpy(buffer, &replay, sizeof(replay)) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}

		case APPLE_AGX_FRAGMENT:
		{
			apple_agx_fragment request;
			if (length < sizeof(request) || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&request, buffer, sizeof(request)) != B_OK)
				return B_BAD_ADDRESS;
			if (!fLabFaults)
				return B_NOT_ALLOWED;
			status_t status = agx_memory_fragment(request.bytes,
				&request.held);
			if (user_memcpy(buffer, &request, sizeof(request)) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}

		case APPLE_AGX_INJECT:
		{
			apple_agx_inject request;
			if (length < sizeof(request) || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&request, buffer, sizeof(request)) != B_OK)
				return B_BAD_ADDRESS;
			MutexLocker locker(fLock);
			if (!fLabFaults)
				return B_NOT_ALLOWED;
			if (request.kind > APPLE_AGX_INJECT_CRASH)
				return B_BAD_VALUE;
			fInjectKind = request.kind;
			fInjectAtJob = fJobsSubmitted + request.delay_jobs;
			fInjectTeam = request.team;
			TRACE_ALWAYS("lab: a %s armed for submission %" B_PRIu64 " (team %"
				B_PRId32 ")\n", request.kind == APPLE_AGX_INJECT_CRASH
					? "firmware crash" : request.kind == APPLE_AGX_INJECT_TIMEOUT
					? "GPU timeout" : "nothing", fInjectAtJob, fInjectTeam);
			request.injected = fInjected;
			if (user_memcpy(buffer, &request, sizeof(request)) != B_OK)
				return B_BAD_ADDRESS;
			return B_OK;
		}

		case APPLE_AGX_DEVICE_CONTROL:
		{
			apple_agx_device_control request;
			if (length < sizeof(request) || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&request, buffer, sizeof(request)) != B_OK)
				return B_BAD_ADDRESS;
			MutexLocker locker(fLock);
			if (fState != STATE_INITIALIZED)
				return B_DEV_NOT_READY;
			// only what is known to do no harm
			status_t status;
			bigtime_t latency = 0;
			if (request.type == AGX_DC_DESTROY_CONTEXT) {
				DeviceControlDestroyContext flush = {};
				flush.ctx_0 = 0xff;
				flush.ctx_1 = 0xff;
				status = _SendDeviceControl(request.type, &flush,
					sizeof(flush), &latency);
			} else if (request.type == AGX_DC_UPDATE_IDLE_TS) {
				status = _SendDeviceControl(request.type, NULL, 0, &latency);
			} else
				return B_NOT_ALLOWED;
			request.result = (uint32)latency;
			if (user_memcpy(buffer, &request, sizeof(request)) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}
	}
	return B_DEV_INVALID_IOCTL;
}


}	// namespace agx


using namespace agx;


//	#pragma mark - device manager


static device_manager_info* sDeviceManager;


struct agx_driver_info {
	device_node*	node;
	AppleAGX*		agx;
	module_info*	device_module;
};

struct agx_file_cookie {
	agx_driver_info* info;
	AgxFile*		file;
};


static float
agx_supports_device(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		return 0.0f;
	}
	const char* compatible;
	if (sDeviceManager->get_attr_string(parent, "fdt/compatible", &compatible,
			false) != B_OK || strcmp(compatible, "apple,agx-t8103") != 0) {
		return 0.0f;
	}
	return 1.0f;
}


static status_t
agx_register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Apple AGX G13G GPU" } },
		{ B_DEVICE_FLAGS, B_UINT32_TYPE, { .ui32 = B_KEEP_DRIVER_LOADED } },
		{}
	};
	return sDeviceManager->register_node(parent, APPLE_AGX_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
agx_init_driver(device_node* node, void** _cookie)
{
	device_node* parent = sDeviceManager->get_parent_node(node);
	fdt_device_module_info* fdt;
	fdt_device* device;
	status_t status = sDeviceManager->get_driver(parent,
		(driver_module_info**)&fdt, (void**)&device);
	sDeviceManager->put_node(parent);
	if (status != B_OK)
		return status;

	uint64 base, size;
	if (gFDT == NULL || !fdt->get_reg(device, 0, &base, &size))
		return B_BAD_DATA;
	int fdtNode = apple_fdt_node_at("apple,agx-t8103", base);
	if (fdtNode < 0)
		return B_DEVICE_NOT_FOUND;

	agx_driver_info* info = new(std::nothrow) agx_driver_info;
	if (info == NULL)
		return B_NO_MEMORY;
	info->node = node;
	info->agx = new(std::nothrow) AppleAGX(fdtNode);
	if (info->agx == NULL) {
		delete info;
		return B_NO_MEMORY;
	}
	status = info->agx->Init();
	if (status != B_OK) {
		delete info->agx;
		delete info;
		return status;
	}
	// The device module stays the one of this image: loaded on its own at
	// the first open, it could come from another file than the driver
	// (a lab's boot archive and the system's copy), with code that does not
	// match the object it is given.
	if (get_module(APPLE_AGX_DEVICE_MODULE_NAME, &info->device_module)
			!= B_OK)
		info->device_module = NULL;
	*_cookie = info;
	return B_OK;
}


static void
agx_uninit_driver(void* cookie)
{
	agx_driver_info* info = (agx_driver_info*)cookie;
	if (info->device_module != NULL)
		put_module(APPLE_AGX_DEVICE_MODULE_NAME);
	info->agx->Uninit();
	delete info->agx;
	delete info;
}


static status_t
agx_register_child_devices(void* cookie)
{
	agx_driver_info* info = (agx_driver_info*)cookie;
	return sDeviceManager->publish_device(info->node,
		"graphics/apple_agx/0", APPLE_AGX_DEVICE_MODULE_NAME);
}


static status_t
agx_init_device(void* driverCookie, void** _deviceCookie)
{
	*_deviceCookie = driverCookie;
	return B_OK;
}


static status_t
agx_open(void* deviceCookie, const char* path, int openMode, void** _cookie)
{
	agx_file_cookie* cookie = new(std::nothrow) agx_file_cookie;
	if (cookie == NULL)
		return B_NO_MEMORY;
	cookie->info = (agx_driver_info*)deviceCookie;
	status_t status = cookie->info->agx->OpenFile(&cookie->file);
	if (status != B_OK) {
		delete cookie;
		return status;
	}
	*_cookie = cookie;
	return B_OK;
}


static status_t
agx_close(void* cookie)
{
	return B_OK;
}


static status_t
agx_free(void* _cookie)
{
	// no request of this file runs any more: what it made goes
	agx_file_cookie* cookie = (agx_file_cookie*)_cookie;
	cookie->info->agx->CloseFile(cookie->file);
	delete cookie;
	return B_OK;
}


static status_t
agx_read(void* _cookie, off_t position, void* buffer, size_t* _length)
{
	agx_file_cookie* cookie = (agx_file_cookie*)_cookie;
	return cookie->info->agx->ReadStatus((char*)buffer, _length, position);
}


static status_t
agx_control(void* _cookie, uint32 op, void* buffer, size_t length)
{
	agx_file_cookie* cookie = (agx_file_cookie*)_cookie;
	return cookie->info->agx->FileControl(cookie->file, op, buffer, length);
}


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};

static device_module_info sAgxDevice = {
	{
		APPLE_AGX_DEVICE_MODULE_NAME,
		0,
		NULL
	},
	agx_init_device,
	NULL,	// uninit_device
	NULL,	// removed
	agx_open,
	agx_close,
	agx_free,
	agx_read,
	NULL,	// write
	NULL,	// io
	agx_control,
	NULL,	// select
	NULL,	// deselect
};

static driver_module_info sAgxDriver = {
	{
		APPLE_AGX_DRIVER_MODULE_NAME,
		0,
		NULL
	},
	agx_supports_device,
	agx_register_device,
	agx_init_driver,
	agx_uninit_driver,
	agx_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};

module_info* modules[] = {
	(module_info*)&sAgxDriver,
	(module_info*)&sAgxDevice,
	NULL
};
