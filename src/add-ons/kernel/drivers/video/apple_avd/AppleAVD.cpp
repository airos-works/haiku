/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The register facts are from MIT-licensed sources: m1n1's
 * proxyclient/m1n1/fw/avd (Eileen Yoon, 2023), Asahi Linux' avd-fw
 * (src/hw/tunables/tunables_v2.h, "Copyright The Asahi Linux
 * Contributors") and the MIT avd-hw.c of the Asahi Linux driver. The
 * sequence was tried from m1n1's proxy on the lab's M1 iMac first
 * (m1imac/tools/pi/avd_probe.py, 2026-12-04).
 */


#include "AppleAVD.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include <KernelExport.h>
#include <kernel.h>
#include <cpu.h>
#include <team.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include <arch/arm64/cache_poc.h>

extern "C" {
#include <libfdt.h>
}

#include "agx_memory.h"
#include "apple_soc.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_avd: " x)

extern void* gFDT;

using agx::AgxMemory;


// the decode block ("ctrl" in the device tree)
#define AVD_CTRL_SIZE				0x10000
#define AVD_VP_SLOT(vp)				(0x4004 + 4 * (vp))
#define AVD_SUBMIT					0x4014
#define AVD_VP_CTRL(vp)				(0x4040 + 4 * (vp))
#define AVD_CM3_IRQ_MASK			0x405c
#define AVD_STATUS					0x4060
#define AVD_FIFO_ADDRESS(f)			(0x4068 + 4 * (f))
#define AVD_FIFO_MASK(f)			(0x4084 + 4 * (f))
#define AVD_FIFO_CACHE(f)			(0x40a0 + 4 * (f))
#define AVD_FIFO_XFER(f)			(0x40bc + 4 * (f))

// the start word: "exec", start flag (revision 3), the FIFO, all of its
// four parts
#define AVD_EXEC_START				0x2b000100
#define AVD_EXEC_VP9_MASK			0x00fff000
// status: five bits per VP (unknown, error, done, full), the
// post-processing pipe's from bit 20; bits 22 and 23 when a picture is
// through
#define AVD_STATUS_THROUGH			0x00c00000
#define AVD_STATUS_PP_DONE			0x00400000
#define AVD_STATUS_FIFO_MASK		0x00003000
#define AVD_STATUS_FIFO_IDLE		0x00002000

#define AVD_FIFO_SIZE				(1024 * 1024)
#define AVD_DEFAULT_TIMEOUT			200000


struct avd_tunable {
	uint32	offset;
	uint32	mask;
	uint32	value;
};

/*! avd-fw's tunables_v2.h (MIT): what Apple's kext sets for this revision
	after every power-on, as offsets from the decode block. */
static const avd_tunable kTunables[] = {
	{0x0000, 0xc0000000, 0xc0000000}, {0x1000, 0xc0000000, 0xc0000000},
	{0x2000, 0xc0000000, 0xc0000000}, {0x3000, 0xc0000000, 0xc0000000},
	{0x4000, 0xc0000000, 0xc0000000}, {0x5000, 0xc0000000, 0xc0000000},
	{0x6000, 0xc0000000, 0xc0000000}, {0x7000, 0xc0000000, 0xc0000000},
	{0x8000, 0xc0000000, 0xc0000000}, {0x9000, 0xc0000000, 0xc0000000},
	{0xa000, 0xc0000000, 0xc0000000}, {0xb000, 0xc0000000, 0xc0000000},
	{0xc010, 0x00000001, 0x00000001}, {0xc018, 0x00000001, 0x00000001},
	{0xc040, 0xc0000000, 0xc0000000}, {0xc044, 0xffffffff, 0x00000040},
	{0xc080, 0xc0000000, 0xc0000000}, {0xc084, 0xffffffff, 0x00400040},
	{0xc0c0, 0xc0000000, 0xc0000000}, {0xc100, 0xc0000000, 0xc0000000},
	{0xc140, 0xc0000000, 0xc0000000}, {0xc180, 0xc0000000, 0xc0000000},
	{0xc1c0, 0xc0000000, 0xc0000000}, {0xc1c4, 0xffffffff, 0x006c0048},
	{0xc200, 0xc0000000, 0xc0000000}, {0xc204, 0xffffffff, 0x00b40048},
	{0xc240, 0xc0000000, 0xc0000000}, {0xc244, 0xffffffff, 0x00800034},
	{0xc280, 0xc0000000, 0xc0000000}, {0xc284, 0xffffffff, 0x00000018},
	{0xc2c0, 0xc0000000, 0xc0000000}, {0xc2c4, 0xffffffff, 0x00b40020},
	{0xc300, 0xc0000000, 0xc0000000}, {0xc340, 0xc0000000, 0xc0000000},
	{0xc380, 0xc0000000, 0xc0000000}, {0xc384, 0xffffffff, 0x00fc0038},
	{0xc3c0, 0xc0000000, 0xc0000000}, {0xc3c4, 0xffffffff, 0x00d40030},
	{0xc400, 0xc0000000, 0xc0000000}, {0xc404, 0xffffffff, 0x00180014},
	{0xc440, 0xc0000000, 0xc0000000}, {0xc444, 0xffffffff, 0x0104001c},
	{0xc480, 0xc0000000, 0xc0000000}, {0xc484, 0xffffffff, 0x002c0014},
	{0xc4c0, 0xc0000000, 0xc0000000}, {0xc4c4, 0xffffffff, 0x01200014},
	{0xc500, 0xc0000000, 0xc0000000}, {0xc504, 0xffffffff, 0x00400018},
	{0xc540, 0xc0000000, 0xc0000000}, {0xc544, 0xffffffff, 0x01340024},
	{0xc580, 0xc0000000, 0xc0000000}, {0xc584, 0xffffffff, 0x00580014},
	{0xc5c0, 0xc0000000, 0xc0000000}, {0xc5c4, 0xffffffff, 0x01580014},
	{0xc600, 0xc0000000, 0xc0000000}, {0xc604, 0xffffffff, 0x01340030},
	{0xc640, 0xc0000000, 0xc0000000}, {0xc644, 0xffffffff, 0x016c00b0},
	{0xc680, 0xc0000000, 0xc0000000}, {0xc684, 0xffffffff, 0x021c00b0},
	{0xc6c0, 0xc0000000, 0xc0000000}, {0xc700, 0xc0000000, 0xc0000000},
	{0xc740, 0xc0000000, 0xc0000000}, {0xc744, 0xffffffff, 0x01800018},
	{0xc780, 0xc0000000, 0xc0000000}, {0xc784, 0xffffffff, 0x02f40020},
	{0xc7c0, 0xc0000000, 0xc0000000}, {0xc7c4, 0xffffffff, 0x01980018},
	{0xc800, 0xc0000000, 0xc0000000}, {0xc804, 0xffffffff, 0x0314001c},
	{0xc840, 0xc0000000, 0xc0000000}, {0xc844, 0xffffffff, 0x0164001c},
	{0xc880, 0xc0000000, 0xc0000000}, {0xc884, 0xffffffff, 0x02cc0028},
	{0xc8c0, 0xc0000000, 0xc0000000}, {0xc8c4, 0xffffffff, 0x01b00024},
	{0xc900, 0xc0000000, 0xc0000000}, {0xc904, 0xffffffff, 0x03300040},
	{0xc940, 0xc0000000, 0xc0000000}, {0xc944, 0xffffffff, 0x01d4001c},
	{0xc980, 0xc0000000, 0xc0000000}, {0xc984, 0xffffffff, 0x0370002c},
	{0xc9c0, 0xc0000000, 0xc0000000}, {0xc9c4, 0xffffffff, 0x01f00030},
	{0xca00, 0xc0000000, 0xc0000000}, {0xca04, 0xffffffff, 0x039c003c},
	{0xca40, 0xc0000000, 0xc0000000}, {0xca44, 0xffffffff, 0x02200014},
	{0xca80, 0xc0000000, 0xc0000000}, {0xca84, 0xffffffff, 0x03d80014},
	{0xcac0, 0xc0000000, 0xc0000000}, {0xcac4, 0xffffffff, 0x02480080},
	{0xcb00, 0xc0000000, 0xc0000000}, {0xcb04, 0xffffffff, 0x02340014},
	{0xcb40, 0xc0000000, 0xc0000000}, {0xcb44, 0xffffffff, 0x03ec0014},
	{0xcb80, 0xc0000000, 0xc0000000}, {0xcb84, 0xffffffff, 0x03a4001c},
	{0xcbc0, 0xc0000000, 0xc0000000}, {0xcbc4, 0xffffffff, 0x04000040},
	{0xcc00, 0xc0000000, 0xc0000000}, {0xcc04, 0xffffffff, 0x03c00040},
	{0xcc40, 0xc0000000, 0xc0000000}, {0xcc44, 0xffffffff, 0x044000c0},
	{0xcc80, 0xc0000000, 0xc0000000},	// write zip
	{0xcc88, 0x0fff0fff, 0x02f00060}, {0xcc8c, 0x0fff0fff, 0x02c80014},
	{0xccc0, 0xc0000000, 0xc0000000},
	{0xccc8, 0x0fff0fff, 0x03500054}, {0xcccc, 0x0fff0fff, 0x02dc0014},
	{0xcd00, 0xc0000003, 0xc0000003},	// read zip
};


struct pipe_info {
	uint32	vp;				// its instruction register
	uint32	irqMask;		// its bits of the CM3 interrupt mask
	uint32	done;			// its "done" in the status register
	uint32	execMask;
};

// HEVC has two VPs (0, 1), H.264 one (2), VP9 one (3)
static const pipe_info kPipes[] = {
	{ 0, 0x7, 0x4, 0 },
	{ 2, 0x7 << 10, 0x1000, 0 },
	{ 3, 0x7 << 15, 0x20000, AVD_EXEC_VP9_MASK },
};


AppleAVD::AppleAVD(int node)
	:
	fNode(node),
	fDartNode(-1),
	fStream(0),
	fCtrlArea(-1),
	fCtrl(NULL),
	fDart(NULL),
	fPowered(false),
	fClients(0),
	fNextClient(1),
	fCacheLine(64),
	fFifo(NULL),
	fFifoAddress(0),
	fDecodes(0),
	fTimeouts(0),
	fResets(0),
	fBusyTime(0)
{
	mutex_init(&fLock, "apple_avd");
	memset(fBuffers, 0, sizeof(fBuffers));
}


AppleAVD::~AppleAVD()
{
	_PowerDown();
	_FreeBuffers(0);
	if (fFifo != NULL)
		agx::agx_memory_free(fFifo);
	if (fCtrlArea >= 0)
		delete_area(fCtrlArea);
	mutex_destroy(&fLock);
}


status_t
AppleAVD::Init()
{
	// "ctrl" is the decode block; the others (the Cortex-M3's memories and
	// mailbox) are not used
	int index = -1;
	int length;
	const char* names = (const char*)fdt_getprop(gFDT, fNode, "reg-names",
		&length);
	for (int i = 0, offset = 0; names != NULL && offset < length; i++) {
		if (strcmp(names + offset, "ctrl") == 0) {
			index = i;
			break;
		}
		offset += strlen(names + offset) + 1;
	}
	phys_addr_t base;
	size_t size;
	if (index < 0 || !apple_fdt_node_reg(fNode, index, &base, &size)
		|| size < AVD_CTRL_SIZE) {
		TRACE_ALWAYS("no \"ctrl\" registers in the device tree\n");
		return B_BAD_DATA;
	}

	const fdt32_t* iommus = (const fdt32_t*)fdt_getprop(gFDT, fNode, "iommus",
		&length);
	if (iommus == NULL || length != 8)
		return B_BAD_DATA;
	fDartNode = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(iommus[0]));
	fStream = fdt32_to_cpu(iommus[1]);
	if (fDartNode < 0 || fStream >= 16)
		return B_BAD_DATA;

	void* address;
	fCtrlArea = map_physical_memory("apple_avd registers", base, AVD_CTRL_SIZE,
		B_ANY_KERNEL_ADDRESS | B_UNCACHED_MEMORY,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fCtrlArea < 0)
		return fCtrlArea;
	fCtrl = (volatile uint32*)address;

	agx::agx_memory_init(2 * 1024 * 1024);
	fCacheLine = arm64_current_data_cache_line_size();
	TRACE_ALWAYS("decode block at %#" B_PRIxPHYSADDR ", IOMMU stream %" B_PRIu32
		"\n", base, fStream);
	return B_OK;
}


status_t
AppleAVD::Open(uint32* _client)
{
	MutexLocker locker(fLock);
	if (fClients > 0) {
		fClients++;
		*_client = fNextClient++;
		return B_OK;
	}
	agx::agx_memory_collect();
	status_t status = _PowerUp();
	if (status != B_OK) {
		_PowerDown();
		return status;
	}
	status = agx::agx_memory_allocate(AVD_FIFO_SIZE, &fFifo);
	if (status == B_OK) {
		uint64 contiguous;
		phys_addr_t pages[AVD_FIFO_SIZE / APPLE_DART_PAGE_SIZE];
		for (uint32 i = 0; i < AVD_FIFO_SIZE / APPLE_DART_PAGE_SIZE; i++) {
			pages[i] = agx::agx_memory_physical(fFifo,
				(uint64)i * APPLE_DART_PAGE_SIZE, &contiguous);
		}
		for (addr_t line = (addr_t)fFifo->address;
				line < (addr_t)fFifo->address + AVD_FIFO_SIZE;
				line += fCacheLine) {
			arm64_clean_invalidate_data_cache_line_poc(line);
		}
		asm volatile("dsb sy" ::: "memory");
		uint64 deviceAddress;
		status = fDart->MapPages(fStream, pages,
			AVD_FIFO_SIZE / APPLE_DART_PAGE_SIZE, &deviceAddress);
		fFifoAddress = (uint32)deviceAddress;
	}
	if (status != B_OK) {
		if (fFifo != NULL)
			agx::agx_memory_free(fFifo);
		fFifo = NULL;
		_PowerDown();
		return status;
	}
	fClients = 1;
	*_client = fNextClient++;
	fDecodes = fTimeouts = fResets = 0;
	fBusyTime = 0;
	TRACE_ALWAYS("open: status %#" B_PRIx32 ", instruction FIFO at %#" B_PRIx32
		"\n", _Read(AVD_STATUS), fFifoAddress);
	return B_OK;
}


/*!	The client's buffers go; the last client's close powers the block
	down. The pipes are idle (Decode() returns only then, or after a
	reset): nothing walks the client's pages any more.
*/
void
AppleAVD::Close(uint32 client)
{
	MutexLocker locker(fLock);
	if (fClients <= 0)
		return;
	for (int32 i = 0; i < APPLE_AVD_MAX_BUFFERS; i++) {
		Buffer& buffer = fBuffers[i];
		if (buffer.memory != NULL && buffer.client == client
			&& fDart != NULL) {
			fDart->Unmap(fStream, buffer.device_address,
				buffer.memory->size);
		}
	}
	_FreeBuffers(client);
	if (--fClients > 0) {
		agx::agx_memory_collect();
		return;
	}
	TRACE_ALWAYS("closed: %" B_PRIu32 " pictures, %" B_PRIu32 " timeouts, %"
		B_PRIu32 " resets, pipe time %" B_PRId64 " ms\n", fDecodes, fTimeouts,
		fResets, fBusyTime / 1000);
	_PowerDown();
	_FreeBuffers(0);
	if (fFifo != NULL)
		agx::agx_memory_free(fFifo);
	fFifo = NULL;
	agx::agx_memory_collect();
}


void
AppleAVD::Shutdown()
{
	MutexLocker locker(fLock);
	_PowerDown();
}


/*!	A power cycle of the block's domain is its reset: switched on, its
	pipes and its DART are as new. Then the DART's stream and the
	tunables.
*/
status_t
AppleAVD::_PowerUp()
{
	apple_pmgr_power_off_index(fNode, 0, "apple_avd");
	status_t status = apple_pmgr_power_on_index(fNode, 0, "apple_avd");
	if (status != B_OK)
		return status;
	fPowered = true;

	fDart = new(std::nothrow) AppleDart;
	if (fDart == NULL)
		return B_NO_MEMORY;
	status = fDart->Init(fDartNode);
	if (status == B_OK)
		status = fDart->AttachStream(fStream);
	if (status != B_OK) {
		TRACE_ALWAYS("DART: %s\n", strerror(status));
		return status;
	}
	_Tunables();
	return B_OK;
}


void
AppleAVD::_PowerDown()
{
	if (fDart != NULL) {
		if (fDart->IsAttached(fStream))
			fDart->DetachStream(fStream);
		delete fDart;
		fDart = NULL;
	}
	if (fPowered)
		apple_pmgr_power_off_index(fNode, 0, "apple_avd");
	fPowered = false;
}


void
AppleAVD::_Tunables()
{
	for (size_t i = 0; i < B_COUNT_OF(kTunables); i++) {
		const avd_tunable& tunable = kTunables[i];
		uint32 value = _Read(tunable.offset);
		_Write(tunable.offset, (value & ~tunable.mask) | tunable.value);
	}
}


//!	After a reset: every buffer back at its device address.
status_t
AppleAVD::_MapAll()
{
	for (int32 i = -1; i < APPLE_AVD_MAX_BUFFERS; i++) {
		AgxMemory* memory = i < 0 ? fFifo : fBuffers[i].memory;
		uint32 deviceAddress = i < 0 ? fFifoAddress
			: fBuffers[i].device_address;
		if (memory == NULL)
			continue;
		uint64 offset = 0;
		for (uint32 p = 0; p < memory->piece_count; p++) {
			status_t status = fDart->MapAt(fStream, deviceAddress + offset,
				memory->pieces[p].physical, memory->pieces[p].size);
			if (status != B_OK)
				return status;
			offset += memory->pieces[p].size;
		}
	}
	return B_OK;
}


status_t
AppleAVD::_Reset(const char* why)
{
	fResets++;
	TRACE_ALWAYS("reset (%s): status %#" B_PRIx32 "\n", why,
		_Read(AVD_STATUS));
	_PowerDown();
	status_t status = _PowerUp();
	if (status == B_OK)
		status = _MapAll();
	if (status != B_OK)
		TRACE_ALWAYS("reset failed: %s\n", strerror(status));
	return status;
}


//!	\a client 0: everyone's.
void
AppleAVD::_FreeBuffers(uint32 client)
{
	for (int32 i = 0; i < APPLE_AVD_MAX_BUFFERS; i++) {
		if (fBuffers[i].memory == NULL
			|| (client != 0 && fBuffers[i].client != client)) {
			continue;
		}
		agx::agx_memory_free(fBuffers[i].memory);
		fBuffers[i].memory = NULL;
	}
}


AppleAVD::Buffer*
AppleAVD::_Buffer(uint32 client, uint32 index)
{
	if (index >= APPLE_AVD_MAX_BUFFERS || fBuffers[index].memory == NULL
		|| fBuffers[index].client != client) {
		return NULL;
	}
	return &fBuffers[index];
}


status_t
AppleAVD::GetInfo(uint32 client, apple_avd_info* info)
{
	MutexLocker locker(fLock);
	memset(info, 0, sizeof(*info));
	info->revision = 3;
	info->status = fPowered ? _Read(AVD_STATUS) : 0;
	info->decodes = fDecodes;
	info->timeouts = fTimeouts;
	info->resets = fResets;
	for (int32 i = 0; i < APPLE_AVD_MAX_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL && fBuffers[i].client == client) {
			info->buffers++;
			info->buffer_bytes += fBuffers[i].memory->size;
		}
	}
	info->busy_time = fBusyTime;
	return B_OK;
}


status_t
AppleAVD::Allocate(uint32 client, apple_avd_allocate* request)
{
	MutexLocker locker(fLock);
	if (fClients <= 0 || fDart == NULL)
		return B_NO_INIT;
	if (request->size == 0 || request->size > 512 * 1024 * 1024)
		return B_BAD_VALUE;
	int32 index = -1;
	for (int32 i = 0; i < APPLE_AVD_MAX_BUFFERS; i++) {
		if (fBuffers[i].memory == NULL) {
			index = i;
			break;
		}
	}
	if (index < 0)
		return B_NO_MORE_FDS;

	agx::agx_memory_collect();
	AgxMemory* memory;
	status_t status = agx::agx_memory_allocate(request->size, &memory);
	if (status != B_OK)
		return status;
	// no dirty line may be written back over what the block writes
	for (addr_t line = (addr_t)memory->address;
			line < (addr_t)memory->address + memory->size; line += fCacheLine)
		arm64_clean_invalidate_data_cache_line_poc(line);
	asm volatile("dsb sy" ::: "memory");

	uint32 pageCount = memory->size / APPLE_DART_PAGE_SIZE;
	phys_addr_t* pages = (phys_addr_t*)malloc(pageCount * sizeof(phys_addr_t));
	if (pages == NULL) {
		agx::agx_memory_free(memory);
		return B_NO_MEMORY;
	}
	for (uint32 i = 0; i < pageCount; i++) {
		pages[i] = agx::agx_memory_physical(memory,
			(uint64)i * APPLE_DART_PAGE_SIZE, NULL);
	}
	uint64 deviceAddress = 0;
	status = fDart->MapPages(fStream, pages, pageCount, &deviceAddress);
	free(pages);
	if (status == B_OK && deviceAddress + memory->size > 0x100000000ULL) {
		fDart->Unmap(fStream, deviceAddress, memory->size);
		status = B_NO_MEMORY;
	}
	if (status != B_OK) {
		agx::agx_memory_free(memory);
		return status;
	}

	void* address = NULL;
	area_id area = vm_clone_area(team_get_current_team_id(), "apple_avd buffer",
		&address, B_RANDOMIZED_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA,
		REGION_NO_PRIVATE_MAP, memory->area, true);
	if (area < 0) {
		fDart->Unmap(fStream, deviceAddress, memory->size);
		agx::agx_memory_free(memory);
		return area;
	}
	fBuffers[index].memory = memory;
	fBuffers[index].device_address = (uint32)deviceAddress;
	fBuffers[index].client = client;
	request->size = memory->size;
	request->buffer = index;
	request->area = area;
	request->address = address;
	request->device_address = (uint32)deviceAddress;
	return B_OK;
}


status_t
AppleAVD::Free(uint32 client, uint32 index)
{
	MutexLocker locker(fLock);
	Buffer* found = _Buffer(client, index);
	if (found == NULL)
		return B_BAD_VALUE;
	Buffer& buffer = *found;
	// the pipes are idle between Decode()s
	if (fDart != NULL)
		fDart->Unmap(fStream, buffer.device_address, buffer.memory->size);
	agx::agx_memory_free(buffer.memory);
	buffer.memory = NULL;
	agx::agx_memory_collect();
	return B_OK;
}


status_t
AppleAVD::Sync(uint32 client, const apple_avd_sync& request)
{
	MutexLocker locker(fLock);
	Buffer* buffer = _Buffer(client, request.buffer);
	if (buffer == NULL)
		return B_BAD_VALUE;
	AgxMemory* memory = buffer->memory;
	if (request.offset > memory->size
		|| request.size > memory->size - request.offset) {
		return B_BAD_VALUE;
	}
	addr_t start = ROUNDDOWN((addr_t)memory->address + request.offset,
		fCacheLine);
	addr_t end = ROUNDUP((addr_t)memory->address + request.offset
		+ request.size, fCacheLine);
	if (request.direction == APPLE_AVD_SYNC_FOR_DEVICE) {
		for (addr_t line = start; line < end; line += fCacheLine)
			arm64_clean_data_cache_line_poc(line);
	} else if (request.direction == APPLE_AVD_SYNC_FOR_CPU) {
		for (addr_t line = start; line < end; line += fCacheLine)
			arm64_invalidate_data_cache_line_poc(line);
	} else
		return B_BAD_VALUE;
	asm volatile("dsb sy" ::: "memory");
	return B_OK;
}


status_t
AppleAVD::_WaitStatus(uint32 mask, uint32 value, bigtime_t deadline,
	uint32* _status)
{
	bigtime_t start = system_time();
	while (true) {
		uint32 status = _Read(AVD_STATUS);
		*_status = status;
		if ((status & mask) == value)
			return B_OK;
		bigtime_t now = system_time();
		if (now >= deadline)
			return B_TIMED_OUT;
		// a picture takes milliseconds: spin briefly, then sleep in small
		// steps
		if (now - start > 50)
			snooze(50);
		else
			cpu_pause();
	}
}


status_t
AppleAVD::Decode(uint32 client, uint32 pipeIndex, const uint32* userWords, uint32 count,
	bigtime_t timeout, uint32* _status, uint32* _pipeTime)
{
	if (pipeIndex != APPLE_AVD_PIPE_H264)
		return B_NOT_SUPPORTED;
	if (count == 0 || count > APPLE_AVD_MAX_WORDS
		|| !IS_USER_ADDRESS(userWords)) {
		return B_BAD_VALUE;
	}
	if (timeout <= 0)
		timeout = AVD_DEFAULT_TIMEOUT;
	const pipe_info& pipe = kPipes[pipeIndex];

	MutexLocker locker(fLock);
	if (fClients <= 0 || fDart == NULL)
		return B_NO_INIT;

	const uint32 fifo = 0;
	_Write(AVD_FIFO_ADDRESS(fifo), fFifoAddress >> 8);
	_Write(AVD_FIFO_MASK(fifo), AVD_FIFO_SIZE);
	_Write(AVD_FIFO_CACHE(fifo), 0);
	_Write(AVD_FIFO_XFER(fifo), 0);
	_Write(AVD_VP_CTRL(pipe.vp), 0);
	_Write(AVD_CM3_IRQ_MASK, _Read(AVD_CM3_IRQ_MASK) | pipe.irqMask);

	bigtime_t start = system_time();
	uint32 chunk[256];
	for (uint32 done = 0; done < count; ) {
		uint32 n = min_c(count - done, (uint32)B_COUNT_OF(chunk));
		if (user_memcpy(chunk, userWords + done, n * 4) != B_OK) {
			// half a picture is in the pipe: start over
			_Reset("bad word address");
			return B_BAD_ADDRESS;
		}
		for (uint32 i = 0; i < n; i++)
			_Write(AVD_VP_SLOT(pipe.vp), chunk[i]);
		done += n;
	}
	_Write(AVD_SUBMIT, AVD_EXEC_START | pipe.execMask | (fifo << 4) | 7);

	uint32 status;
	bigtime_t deadline = start + timeout;
	status_t result = _WaitStatus(AVD_STATUS_THROUGH, AVD_STATUS_THROUGH,
		deadline, &status);
	uint32 through = status;
	if (result == B_OK) {
		_Write(AVD_STATUS, pipe.done);
		result = _WaitStatus(AVD_STATUS_FIFO_MASK, AVD_STATUS_FIFO_IDLE,
			deadline, &status);
		_Write(AVD_STATUS, AVD_STATUS_PP_DONE);
	}
	bigtime_t pipeTime = system_time() - start;
	fBusyTime += pipeTime;
	fDecodes++;
	*_status = through;
	*_pipeTime = (uint32)min_c(pipeTime, (bigtime_t)UINT32_MAX);
	if (result != B_OK) {
		fTimeouts++;
		TRACE_ALWAYS("picture %" B_PRIu32 " timed out (%" B_PRIu32 " words, "
			"status %#" B_PRIx32 ")\n", fDecodes, count, status);
		_Reset("timeout");
		return B_TIMED_OUT;
	}
	return B_OK;
}
