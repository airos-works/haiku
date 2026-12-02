/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The image signal processor (ISP) of Apple's M1 and the camera behind it
 * (the M1 iMac's: a Sony IMX364, 1920x1080). The ISP is a coprocessor with
 * a firmware of its own, loaded by Apple's boot loader ("pre-loaded"), but
 * not an RTKit one: it is started through a few registers ("GPIO" words
 * the two sides write in turn) and then talks through rings of messages in
 * memory both see. It asks for memory as it goes (some 150 MB for 1080p),
 * all of which it reaches through three DARTs that share one address
 * space. Frames come out as NV12 into buffers the host hands over.
 *
 * The coprocessor is powered and running only while frames are wanted:
 * Start() powers it, boots the firmware, configures the channel and starts
 * it; Stop() undoes all of that. Its firmware's code and data stay where
 * the boot loader put them (reserved, "no-map"), and m1n1 has set up the
 * DART's address filter (DAPF) for it at its kernel boot; without that the
 * firmware never reaches its first handshake (seen from m1n1's proxy).
 *
 * References: m1n1 (proxyclient/m1n1/fw/isp, hw/isp.py, src/isp.c; MIT),
 * and Linux' pmgr-pwrstate.c ("GPL-2.0-only OR MIT", used under MIT) for
 * the power domains. Linux' ISP driver (GPL) was read to understand the
 * order of things, nothing of it copied; every step was tried first from
 * m1n1's proxy on the M1 iMac (the lab's tools/pi/isp_probe.py), and the
 * firmware's answers compared with what Linux logs on the same Mac.
 */


#include "AppleISP.h"

#include <fcntl.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ByteOrder.h>
#include <FindDirectory.h>
#include <KernelExport.h>
#include <kernel.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_soc.h"

#include <arch/arm64/cache_poc.h>


#define TRACE_ALWAYS(x...)	dprintf("apple_isp: " x)
#define TRACE(x...)			do { if (fTrace) dprintf("apple_isp: " x); } \
								while (0)

extern void* gFDT;

static const bigtime_t kHandshakeTimeout = 1000000;
static const bigtime_t kCommandTimeout = 3000000;
static const uint32 kListSlotSize = 0x800;
static const uint32 kMaxPieceSize = 1024 * 1024;
static const int32 kMaxLoggedErrors = 32;

#define CALIBRATION_DIRECTORY	"/firmware/apple_isp/"


static uint64
fdt_cells(const fdt32_t* cells, int count)
{
	uint64 value = 0;
	for (int i = 0; i < count; i++)
		value = (value << 32) | fdt32_to_cpu(cells[i]);
	return value;
}


// #pragma mark -


AppleISP::AppleISP(int node)
	:
	fNode(node),
	fTrace(false),
	fBufferCount(4),
	fCoprocArea(-1),
	fCoproc(NULL),
	fMboxArea(-1),
	fMboxPage(NULL),
	fMbox(NULL),
	fGpio(NULL),
	fMbox2(NULL),
	fVector(0),
	fInterruptInstalled(false),
	fPowered(false),
	fBooted(false),
	fHeapTop(0),
	fPlatform(0),
	fCacheLine(64),
	fSurfaces(NULL),
	fIpc(NULL),
	fData(NULL),
	fLists(NULL),
	fCommandBuffer(NULL),
	fCommandAddress(0),
	fFirmwareMemory(0),
	fChannelCount(0),
	fChannelIO(NULL),
	fChannelLog(NULL),
	fChannelToFirmware(NULL),
	fChannelFromFirmware(NULL),
	fChannelMemory(NULL),
	fInterruptSem(-1),
	fServiceThread(-1),
	fServiceQuit(false),
	fLogSurface(NULL),
	fLogLines(0),
	fDetected(false),
	fStreaming(false),
	fWidth(0),
	fHeight(0),
	fStride(0),
	fFrameSize(0),
	fListSlot(0),
	fSequence(0),
	fLastRead(0)
{
	mutex_init(&fLock, "apple_isp");
	mutex_init(&fCommandLock, "apple_isp commands");
	mutex_init(&fBufferLock, "apple_isp buffers");
	memset(fDarts, 0, sizeof(fDarts));
	memset(fChannels, 0, sizeof(fChannels));
	memset(&fInfo, 0, sizeof(fInfo));
	memset(fMeta, 0, sizeof(fMeta));
	memset(fMetaQueued, 0, sizeof(fMetaQueued));
	memset(fFrames, 0, sizeof(fFrames));
	memset(&fStats, 0, sizeof(fStats));
	fReplyCondition.Init(this, "apple_isp reply");
	fFrameCondition.Init(this, "apple_isp frame");
}


AppleISP::~AppleISP()
{
	Shutdown();
	if (fCoprocArea >= 0)
		delete_area(fCoprocArea);
	if (fMboxArea >= 0)
		delete_area(fMboxArea);
	mutex_destroy(&fLock);
	mutex_destroy(&fCommandLock);
	mutex_destroy(&fBufferLock);
}


status_t
AppleISP::Init(bool trace, uint32 buffers)
{
	fTrace = trace;
	fCacheLine = arm64_current_data_cache_line_size();
	if (fCacheLine < 16)
		fCacheLine = 64;
	if (buffers >= 2 && buffers <= ISP_MAX_FRAME_BUFFERS)
		fBufferCount = buffers;

	const fdt32_t* platform = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"apple,platform-id", NULL);
	fPlatform = platform != NULL ? fdt32_to_cpu(*platform) : 0;

	// the camera's sizes, the largest first
	int presets = fdt_subnode_offset(gFDT, fNode, "sensor-presets");
	int preset;
	fdt_for_each_subnode(preset, gFDT, presets) {
		if (fInfo.preset_count >= APPLE_ISP_MAX_PRESETS)
			break;
		int length;
		const fdt32_t* index = (const fdt32_t*)fdt_getprop(gFDT, preset,
			"apple,config-index", NULL);
		const fdt32_t* output = (const fdt32_t*)fdt_getprop(gFDT, preset,
			"apple,output-size", &length);
		if (index == NULL || output == NULL || length != 8)
			continue;
		const fdt32_t* crop = (const fdt32_t*)fdt_getprop(gFDT, preset,
			"apple,crop", &length);
		if (crop == NULL || length != 16)
			continue;
		apple_isp_preset& entry = fInfo.presets[fInfo.preset_count];
		entry.width = fdt32_to_cpu(output[0]);
		entry.height = fdt32_to_cpu(output[1]);
		entry.crop_left = fdt32_to_cpu(crop[0]);
		entry.crop_top = fdt32_to_cpu(crop[1]);
		entry.crop_width = fdt32_to_cpu(crop[2]);
		entry.crop_height = fdt32_to_cpu(crop[3]);
		fPresetIndex[fInfo.preset_count] = fdt32_to_cpu(*index);
		fInfo.preset_count++;
	}
	if (fInfo.preset_count == 0) {
		TRACE_ALWAYS("no sensor presets in the device tree\n");
		return B_BAD_DATA;
	}
	fInfo.firmware = ISP_FIRMWARE_13_5;
	fInfo.frame_rate = ISP_FRAME_RATE_MAX;

	const fdt32_t* interrupts = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"interrupts", NULL);
	if (interrupts == NULL || fdt32_to_cpu(interrupts[0]) != 0)
		return B_BAD_DATA;
	fVector = 32 + fdt32_to_cpu(interrupts[1]);

	status_t status = _MapRegisters();
	if (status != B_OK)
		return status;

	TRACE_ALWAYS("platform %" B_PRIu32 ", %" B_PRIu32 " presets up to %ux%u, "
		"interrupt %" B_PRIu32 ", %" B_PRIu32 " frame buffers, cache lines of %"
		B_PRIu32 " bytes\n", fPlatform, fInfo.preset_count,
		fInfo.presets[0].width, fInfo.presets[0].height, fVector, fBufferCount,
		fCacheLine);
	return B_OK;
}


/*!	The four register ranges, by "reg-names": coproc, mbox, gpio, mbox2.
	The last three share one page. Nothing is read here: the registers are
	in a power domain that is off until Start().
*/
status_t
AppleISP::_MapRegisters()
{
	phys_addr_t base[4];
	size_t size[4];
	for (int i = 0; i < 4; i++) {
		if (!apple_fdt_node_reg(fNode, i, &base[i], &size[i]))
			return B_BAD_DATA;
	}
	if (size[0] < ISP_COPROC_MAP_SIZE)
		return B_BAD_DATA;

	void* mapped;
	fCoprocArea = map_physical_memory("apple_isp coprocessor", base[0],
		ISP_COPROC_MAP_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &mapped);
	if (fCoprocArea < 0)
		return fCoprocArea;
	fCoproc = (volatile uint32*)mapped;

	phys_addr_t page = base[1] & ~(phys_addr_t)(B_PAGE_SIZE - 1);
	for (int i = 2; i < 4; i++) {
		if (base[i] < page || base[i] + 0x100 > page + B_PAGE_SIZE)
			return B_BAD_DATA;
	}
	fMboxArea = map_physical_memory("apple_isp mailbox", page, B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (fMboxArea < 0)
		return fMboxArea;
	fMboxPage = (volatile uint8*)mapped;
	fMbox = (volatile uint32*)(fMboxPage + (base[1] - page));
	fGpio = (volatile uint32*)(fMboxPage + (base[2] - page));
	fMbox2 = (volatile uint32*)(fMboxPage + (base[3] - page));
	return B_OK;
}


// #pragma mark - power and memory


status_t
AppleISP::_PowerUp()
{
	int length;
	const fdt32_t* domains = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"power-domains", &length);
	int domainCount = domains != NULL ? length / 4 : 0;
	if (domainCount < 2)
		return B_BAD_DATA;

	// the main domain first: the DARTs are in it
	status_t status = apple_pmgr_power_on_index(fNode, 0, "apple_isp");
	if (status != B_OK)
		return status;
	fPowered = true;

	const fdt32_t* iommus = (const fdt32_t*)fdt_getprop(gFDT, fNode, "iommus",
		&length);
	if (iommus == NULL || length != ISP_DART_COUNT * 8)
		return B_BAD_DATA;
	for (int i = 0; i < ISP_DART_COUNT; i++) {
		int dart = fdt_node_offset_by_phandle(gFDT,
			fdt32_to_cpu(iommus[2 * i]));
		if (dart < 0 || fdt32_to_cpu(iommus[2 * i + 1]) != 0)
			return B_BAD_DATA;
		fDarts[i] = new(std::nothrow) AppleDart;
		if (fDarts[i] == NULL)
			return B_NO_MEMORY;
		status = fDarts[i]->Init(dart);
		if (status != B_OK) {
			TRACE_ALWAYS("DART %d: %s\n", i, strerror(status));
			return status;
		}
	}
	// one address space from device address 0, where the firmware is
	status = fDarts[0]->AttachStream(0, 0);
	for (int i = 1; i < ISP_DART_COUNT && status == B_OK; i++)
		status = fDarts[i]->MirrorStream(0, *fDarts[0]);
	if (status != B_OK)
		return status;
	status = _MapFirmware();
	if (status != B_OK)
		return status;

	// the rest of the domains; any left on (a start that went wrong) are
	// switched off first, which stops the coprocessor
	for (int i = domainCount - 1; i >= 1; i--)
		apple_pmgr_power_off_index(fNode, i, "apple_isp");
	for (int i = 1; i < domainCount; i++) {
		status = apple_pmgr_power_on_index(fNode, i, "apple_isp");
		if (status != B_OK)
			return status;
	}
	_Write(fGpio, ISP_GPIO_CLOCK_ENABLE, 1);
	return B_OK;
}


void
AppleISP::_PowerDown()
{
	if (!fPowered)
		return;
	int length;
	const fdt32_t* domains = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"power-domains", &length);
	int domainCount = domains != NULL ? length / 4 : 0;
	for (int i = domainCount - 1; i >= 1; i--)
		apple_pmgr_power_off_index(fNode, i, "apple_isp");

	// the coprocessor is stopped: nothing walks the tables any more
	for (int i = ISP_DART_COUNT - 1; i >= 0; i--) {
		if (fDarts[i] != NULL)
			fDarts[i]->DetachStream(0);
	}
	for (int i = 0; i < ISP_DART_COUNT; i++) {
		delete fDarts[i];
		fDarts[i] = NULL;
	}
	_FreeSurfaces();
	apple_pmgr_power_off_index(fNode, 0, "apple_isp");
	fPowered = false;
}


/*!	The firmware's code and data where the boot loader put them, and its
	heap where m1n1 put it: the node's "memory-region"s, at the device
	addresses their "iommu-addresses" name.
*/
status_t
AppleISP::_MapFirmware()
{
	int length;
	const fdt32_t* regions = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"memory-region", &length);
	if (regions == NULL || length < 4)
		return B_BAD_DATA;
	int heapIndex = fdt_stringlist_search(gFDT, fNode, "memory-region-names",
		"heap");

	uint32 phandle = fdt_get_phandle(gFDT, fNode);
	for (int i = 0; i < length / 4; i++) {
		int region = fdt_node_offset_by_phandle(gFDT,
			fdt32_to_cpu(regions[i]));
		int regLength, mapLength;
		const fdt32_t* reg = (const fdt32_t*)fdt_getprop(gFDT, region, "reg",
			&regLength);
		const fdt32_t* map = (const fdt32_t*)fdt_getprop(gFDT, region,
			"iommu-addresses", &mapLength);
		// <phandle address(2) size(2)> on this bus, <address(2) size(2)>
		if (region < 0 || reg == NULL || regLength != 16 || map == NULL
			|| mapLength < 20) {
			return B_BAD_DATA;
		}
		phys_addr_t physical = fdt_cells(reg, 2);
		bool found = false;
		for (int j = 0; j + 5 <= mapLength / 4; j += 5) {
			if (fdt32_to_cpu(map[j]) != phandle)
				continue;
			uint64 address = fdt_cells(map + j + 1, 2);
			uint64 size = fdt_cells(map + j + 3, 2);
			size = (size + APPLE_DART_PAGE_SIZE - 1)
				& ~(uint64)(APPLE_DART_PAGE_SIZE - 1);
			status_t status = fDarts[0]->MapAt(0, address, physical, size);
			TRACE("%s %#" B_PRIx64 " (%#" B_PRIx64 " bytes) at %#"
				B_PRIxPHYSADDR ": %s\n", i == heapIndex ? "heap" : "firmware",
				address, size, physical, strerror(status));
			if (status != B_OK)
				return status;
			if (i == heapIndex)
				fHeapTop = address + size;
			found = true;
		}
		if (!found)
			return B_BAD_DATA;
	}
	if (fHeapTop == 0)
		return B_BAD_DATA;
	return B_OK;
}


/*!	\a cpu: the CPU reads or writes it, so it has to be one piece.
	\a cached: the CPU's mapping is cached (only the frames, which the CPU
	only reads, invalidating them first): written back and invalidated
	here, so that no line of it is dirty when the coprocessor writes.
*/
IspSurface*
AppleISP::_Allocate(size_t size, uint32 tag, bool cpu, bool cached)
{
	size = (size + APPLE_DART_PAGE_SIZE - 1)
		& ~(size_t)(APPLE_DART_PAGE_SIZE - 1);
	if (size == 0)
		return NULL;
	uint32 pageCount = size / APPLE_DART_PAGE_SIZE;
	phys_addr_t* pages = (phys_addr_t*)malloc(pageCount * sizeof(phys_addr_t));
	IspSurface* surface = (IspSurface*)malloc(sizeof(IspSurface)
		+ pageCount * sizeof(area_id));
	if (pages == NULL || surface == NULL) {
		free(pages);
		free(surface);
		return NULL;
	}
	memset(surface, 0, sizeof(IspSurface));
	surface->size = size;
	surface->tag = tag;

	size_t done = 0;
	size_t piece = cpu ? size : min_c(size, (size_t)kMaxPieceSize);
	status_t status = B_OK;
	while (done < size) {
		piece = min_c(piece, size - done);
		virtual_address_restrictions virtualRestrictions = {};
		virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
		physical_address_restrictions physicalRestrictions = {};
		physicalRestrictions.alignment = APPLE_DART_PAGE_SIZE;
		void* address;
		area_id area = create_area_etc(B_SYSTEM_TEAM, "apple_isp memory",
			piece, B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0,
			0, &virtualRestrictions, &physicalRestrictions, &address);
		if (area < 0) {
			if (cpu || piece <= APPLE_DART_PAGE_SIZE) {
				status = area;
				break;
			}
			piece /= 2;
			continue;
		}
		physical_entry entry;
		status = get_memory_map(address, piece, &entry, 1);
		if (status == B_OK && entry.size < piece)
			status = B_ERROR;
		if (status == B_OK && !cached) {
			status = vm_set_area_memory_type(area, entry.address,
				B_WRITE_COMBINING_MEMORY);
		}
		if (status != B_OK) {
			delete_area(area);
			break;
		}
		memset(address, 0, piece);
		if (cached) {
			for (addr_t line = (addr_t)address;
					line < (addr_t)address + piece; line += fCacheLine) {
				arm64_clean_invalidate_data_cache_line_poc(line);
			}
			asm volatile("dsb sy" ::: "memory");
		}
		surface->areas[surface->areaCount++] = area;
		if (cpu)
			surface->cpu = (uint8*)address;
		for (size_t offset = 0; offset < piece; offset += APPLE_DART_PAGE_SIZE)
			pages[(done + offset) / APPLE_DART_PAGE_SIZE] = entry.address + offset;
		done += piece;
	}
	memory_write_barrier();
	if (status == B_OK)
		status = fDarts[0]->MapPages(0, pages, pageCount, &surface->address);
	free(pages);
	if (status != B_OK) {
		TRACE_ALWAYS("no memory for %#" B_PRIx32 " (%" B_PRIuSIZE " bytes): "
			"%s\n", tag, size, strerror(status));
		for (int32 i = 0; i < surface->areaCount; i++)
			delete_area(surface->areas[i]);
		free(surface);
		return NULL;
	}
	surface->next = fSurfaces;
	fSurfaces = surface;
	fFirmwareMemory += size / 1024;
	return surface;
}


/*!	Only once the DARTs no longer reach the memory. */
void
AppleISP::_FreeSurfaces()
{
	while (fSurfaces != NULL) {
		IspSurface* surface = fSurfaces;
		fSurfaces = surface->next;
		for (int32 i = 0; i < surface->areaCount; i++)
			delete_area(surface->areas[i]);
		free(surface);
	}
	fIpc = fData = fLists = fLogSurface = NULL;
	fCommandBuffer = NULL;
	memset(fMeta, 0, sizeof(fMeta));
	memset(fFrames, 0, sizeof(fFrames));
	fFirmwareMemory = 0;
}


void*
AppleISP::_Translate(uint64 address, size_t size)
{
	for (IspSurface* surface = fSurfaces; surface != NULL;
			surface = surface->next) {
		if (surface->cpu != NULL && address >= surface->address
			&& address + size <= surface->address + surface->size
			&& address + size >= address) {
			return surface->cpu + (address - surface->address);
		}
	}
	return NULL;
}


// #pragma mark - the coprocessor


status_t
AppleISP::_WaitGpio(uint32 index, uint32 value, bigtime_t timeout,
	const char* what)
{
	bigtime_t start = system_time();
	while (_Read(fGpio, ISP_GPIO(index)) != value) {
		if (system_time() - start > timeout) {
			TRACE_ALWAYS("%s: no answer (GPIO %" B_PRIu32 " %#" B_PRIx32
				", coprocessor status %#" B_PRIx32 ")\n", what, index,
				_Read(fGpio, ISP_GPIO(index)), _Read(fCoproc, ISP_CPU_STATUS));
			return B_TIMED_OUT;
		}
		snooze(100);
	}
	TRACE("%s after %" B_PRId64 " us\n", what, system_time() - start);
	return B_OK;
}


status_t
AppleISP::_ResetCoprocessor()
{
	_Write(fCoproc, ISP_CPU_EDPRCR, 2);
	_Write(fCoproc, ISP_FABRIC_0, 0xff00ff);
	_Write(fCoproc, ISP_FABRIC_1, 0xff00ff);
	_Write(fCoproc, ISP_FABRIC_2, 0xff00ff);
	_Write(fCoproc, ISP_FABRIC_3, 0xff00ff);
	for (int i = 0; i < ISP_CPU_IRQ_MASK_COUNT; i++)
		_Write(fCoproc, ISP_CPU_IRQ_MASK(i), 0xffffffff);
	for (int i = 0; i < 128 && _Read(fCoproc, ISP_FABRIC_BUSY_0) != 0; i++)
		;
	for (int i = 0; i < 128 && _Read(fCoproc, ISP_FABRIC_BUSY_1) != 0; i++)
		;

	bigtime_t start = system_time();
	uint32 status;
	while (((status = _Read(fCoproc, ISP_CPU_STATUS)) & ISP_CPU_STATUS_WFI)
			== 0) {
		if (system_time() - start > kHandshakeTimeout) {
			TRACE_ALWAYS("the coprocessor does not stop (status %#" B_PRIx32
				")\n", status);
			return B_TIMED_OUT;
		}
		snooze(100);
	}
	TRACE_ALWAYS("coprocessor version %#" B_PRIx32 ", status %#" B_PRIx32 "\n",
		_Read(fCoproc, ISP_VERSION), status);
	return B_OK;
}


status_t
AppleISP::_Boot()
{
	bigtime_t start = system_time();
	fLogLines = 0;
	fChannelCount = 0;
	status_t status = _PowerUp();
	if (status != B_OK) {
		TRACE_ALWAYS("power up: %s\n", strerror(status));
		return status;
	}
	status = _ResetCoprocessor();
	if (status != B_OK)
		return status;

	// first handshake: the firmware runs and says what it needs
	for (int i = 0; i < 8; i++)
		_Write(fGpio, ISP_GPIO(i), 0);
	_Write(fMbox, ISP_MBOX_IRQ_ENABLE, 0);
	_Write(fCoproc, ISP_CPU_CONTROL, 0);
	_Write(fCoproc, ISP_CPU_CONTROL, ISP_CPU_CONTROL_RUN);
	status = _WaitGpio(7, ISP_MAGIC_READY, kHandshakeTimeout, "first handshake");
	if (status != B_OK) {
		TRACE_ALWAYS("the firmware did not start (has m1n1 set up the DART's "
			"address filter?)\n");
		return status;
	}
	uint32 channelCount = _Read(fGpio, ISP_GPIO(0));
	uint32 argumentsOffset = _Read(fGpio, ISP_GPIO(1));
	uint32 extraSize = _Read(fGpio, ISP_GPIO(3));
	if (channelCount == 0 || channelCount > ISP_MAX_CHANNELS
		|| argumentsOffset + 0x40 + sizeof(isp_boot_args) + 0x40 + 0x200
			> ISP_IPC_SIZE
		|| extraSize == 0 || extraSize > 256 * 1024 * 1024) {
		TRACE_ALWAYS("unexpected: %" B_PRIu32 " channels, arguments at %#"
			B_PRIx32 ", heap of %#" B_PRIx32 " bytes\n", channelCount,
			argumentsOffset, extraSize);
		return B_BAD_DATA;
	}

	fIpc = _Allocate(ISP_IPC_SIZE, 'IPC', true);
	fData = _Allocate(ISP_DATA_SIZE, 'DATA', true);
	IspSurface* extra = _Allocate(extraSize, 'HEAP', false);
	// a list of buffers for each slot of the channel BUF_H2T (64)
	fLists = _Allocate(64 * kListSlotSize, 'BUFL', true);
	if (fIpc == NULL || fData == NULL || extra == NULL || fLists == NULL)
		return B_NO_MEMORY;

	// second: the boot arguments
	uint64 argumentsAddress = fIpc->address + argumentsOffset + 0x40;
	isp_boot_args* arguments
		= (isp_boot_args*)(fIpc->cpu + argumentsOffset + 0x40);
	memset(arguments, 0, sizeof(isp_boot_args));
	arguments->ipc_address = fIpc->address;
	arguments->ipc_size = fIpc->size;
	arguments->shared_base = fHeapTop;
	arguments->shared_size = 0x10000000 - fHeapTop;
	arguments->extra_address = extra->address;
	arguments->extra_size = extra->size;
	arguments->platform = fPlatform;
	arguments->unknown68 = 0x40;
	arguments->unknowna4 = 1;
	arguments->unknownbc = argumentsAddress + sizeof(isp_boot_args) - 0xc;
	arguments->unknown17c = 3;
	fCommandAddress = argumentsAddress + sizeof(isp_boot_args) + 0x40;
	fCommandBuffer = fIpc->cpu + (fCommandAddress - fIpc->address);
	memory_write_barrier();
	_Write(fGpio, ISP_GPIO(0), (uint32)argumentsAddress);
	_Write(fGpio, ISP_GPIO(1), (uint32)(argumentsAddress >> 32));
	_Write(fGpio, ISP_GPIO(7), ISP_MAGIC_GO);
	status = _WaitGpio(7, ISP_MAGIC_READY, kHandshakeTimeout,
		"second handshake");
	if (status != B_OK)
		return status;

	// third: the channels
	uint64 table = _Read(fGpio, ISP_GPIO(0))
		| ((uint64)_Read(fGpio, ISP_GPIO(1)) << 32);
	status = _ReadChannels(table, channelCount);
	if (status != B_OK)
		return status;
	_Write(fGpio, ISP_GPIO(3), ISP_MAGIC_READY);
	status = _WaitGpio(3, 0, kHandshakeTimeout, "third handshake");
	if (status != B_OK)
		return status;

	// from here on it talks: memory requests and its log at once
	fServiceQuit = false;
	fInterruptSem = create_sem(0, "apple_isp interrupt");
	if (fInterruptSem < 0)
		return fInterruptSem;
	fServiceThread = spawn_kernel_thread(&_ServiceThread, "apple_isp service",
		B_URGENT_DISPLAY_PRIORITY, this);
	if (fServiceThread < 0)
		return fServiceThread;
	resume_thread(fServiceThread);
	status = install_io_interrupt_handler(fVector, &_HandleInterrupt, this, 0);
	fInterruptInstalled = status == B_OK;
	if (status != B_OK)
		TRACE_ALWAYS("no interrupt (%s): looking every 5 ms\n",
			strerror(status));
	fBooted = true;
	_Write(fMbox, ISP_MBOX_IRQ_ENABLE, ISP_MBOX_IRQ_ALL);

	TRACE_ALWAYS("firmware up in %" B_PRId64 " ms: %" B_PRIu32 " channels, "
		"heap of %" B_PRIu32 " KiB\n", (system_time() - start) / 1000,
		channelCount, extraSize / 1024);
	return _StartProcessor();
}


status_t
AppleISP::_ReadChannels(uint64 table, uint32 count)
{
	const isp_channel_entry* entries = (const isp_channel_entry*)_Translate(
		table, count * sizeof(isp_channel_entry));
	if (entries == NULL) {
		TRACE_ALWAYS("the channel table (%#" B_PRIx64 ") is in no memory of "
			"ours\n", table);
		return B_BAD_DATA;
	}
	for (uint32 i = 0; i < count; i++) {
		IspChannel& channel = fChannels[i];
		strlcpy(channel.name, entries[i].name, sizeof(channel.name));
		channel.type = entries[i].type;
		channel.source = entries[i].source;
		channel.count = entries[i].count;
		channel.address = entries[i].address;
		channel.cursor = 0;
		channel.messages = (isp_message*)_Translate(channel.address,
			channel.count * sizeof(isp_message));
		TRACE("channel %s: type %" B_PRIu32 ", doorbell %" B_PRIu32 ", %"
			B_PRIu32 " messages at %#" B_PRIx64 "\n", channel.name,
			channel.type, channel.source, channel.count, channel.address);
		if (channel.messages == NULL || channel.count == 0
			|| channel.source > 31) {
			return B_BAD_DATA;
		}
		if (strcmp(channel.name, "IO") == 0)
			fChannelIO = &channel;
		else if (strcmp(channel.name, "TERMINAL") == 0)
			fChannelLog = &channel;
		else if (strcmp(channel.name, "BUF_H2T") == 0)
			fChannelToFirmware = &channel;
		else if (strcmp(channel.name, "BUF_T2H") == 0)
			fChannelFromFirmware = &channel;
		else if (strcmp(channel.name, "SHAREDMALLOC") == 0)
			fChannelMemory = &channel;

		// what we send starts out answered
		if (channel.type == ISP_CHANNEL_TO_FIRMWARE) {
			for (uint32 j = 0; j < channel.count; j++) {
				memset((void*)&channel.messages[j], 0, sizeof(isp_message));
				channel.messages[j].arg[0] = ISP_MESSAGE_DONE;
			}
		}
	}
	fChannelCount = count;
	memory_write_barrier();
	if (fChannelIO == NULL || fChannelLog == NULL || fChannelToFirmware == NULL
		|| fChannelFromFirmware == NULL || fChannelMemory == NULL) {
		TRACE_ALWAYS("a channel is missing\n");
		return B_BAD_DATA;
	}
	if (fChannelToFirmware->count > 64) {
		TRACE_ALWAYS("BUF_H2T has %" B_PRIu32 " slots, more than 64\n",
			fChannelToFirmware->count);
		return B_BAD_DATA;
	}
	return B_OK;
}


status_t
AppleISP::_StartProcessor()
{
	struct { uint64 opcode; uint32 enable; } _PACKED print
		= { CISP_OPCODE(CISP_CMD_PRINT_ENABLE), 1 };
	status_t status = _Command("print enable", &print, sizeof(print),
		sizeof(print));
	struct { uint64 opcode; uint64 base; } _PACKED pmu
		= { CISP_OPCODE(CISP_CMD_SET_ISP_PMU_BASE), T8103_ISP_PMU_BASE };
	if (status == B_OK)
		status = _Command("PMU base", &pmu, sizeof(pmu));
	struct { uint64 opcode; uint64 base[4]; uint32 range[4]; } _PACKED dsid
		= { CISP_OPCODE(CISP_CMD_SET_DSID_CLR_REG_BASE2),
			{ T8103_DSID_CLEAR_BASE(0), T8103_DSID_CLEAR_BASE(1),
				T8103_DSID_CLEAR_BASE(2), T8103_DSID_CLEAR_BASE(3) },
			{ T8103_DSID_CLEAR_RANGE, T8103_DSID_CLEAR_RANGE,
				T8103_DSID_CLEAR_RANGE, T8103_DSID_CLEAR_RANGE } };
	if (status == B_OK)
		status = _Command("DSID clear", &dsid, sizeof(dsid));
	struct {
		uint64 opcode;
		uint64 clockScratch;
		uint64 clockDoorbell;
		uint8 clockBit;
		uint8 clockSize;
		uint16 clockReserved;
		uint64 bandwidthScratch;
		uint64 bandwidthDoorbell;
		uint8 bandwidthBit;
		uint8 bandwidthSize;
		uint16 bandwidthReserved;
	} _PACKED pmp = { CISP_OPCODE(CISP_CMD_PMP_CTRL_SET), T8103_CLOCK_SCRATCH,
		T8103_PMP_DOORBELL, 1, 4, 0, T8103_BANDWIDTH_SCRATCH,
		T8103_PMP_DOORBELL, 0, 4, 0 };
	if (status == B_OK)
		status = _Command("power manager", &pmp, sizeof(pmp));
	struct { uint64 opcode; uint32 mode; } _PACKED startCommand
		= { CISP_OPCODE(CISP_CMD_START), 0 };
	if (status == B_OK)
		status = _Command("start", &startCommand, sizeof(startCommand));
	return status;
}


void
AppleISP::_ShutdownFirmware()
{
	if (fBooted) {
		// it acknowledges a suspend in GPIO 0, which it is told to watch
		_Write(fGpio, ISP_GPIO(0), ISP_MAGIC_GO);
		struct { uint64 opcode; } _PACKED suspend
			= { CISP_OPCODE(CISP_CMD_SUSPEND) };
		if (_Command("suspend", &suspend, sizeof(suspend)) == B_OK)
			_WaitGpio(0, ISP_MAGIC_READY, kHandshakeTimeout, "suspend");
	}
	if (fPowered) {
		_Write(fMbox, ISP_MBOX_IRQ_ENABLE, 0);
		_Write(fGpio, ISP_GPIO(1), ISP_MAGIC_SHUT_DOWN);
		_Write(fCoproc, ISP_CPU_CONTROL, 0);
	}
	if (fInterruptInstalled) {
		remove_io_interrupt_handler(fVector, &_HandleInterrupt, this);
		fInterruptInstalled = false;
	}
	if (fServiceThread >= 0) {
		fServiceQuit = true;
		release_sem(fInterruptSem);
		status_t result;
		wait_for_thread(fServiceThread, &result);
		fServiceThread = -1;
	}
	if (fInterruptSem >= 0) {
		delete_sem(fInterruptSem);
		fInterruptSem = -1;
	}
	fBooted = false;
	fChannelIO = fChannelLog = fChannelToFirmware = fChannelFromFirmware
		= fChannelMemory = NULL;
	fChannelCount = 0;
}


// #pragma mark - channels


int32
AppleISP::_HandleInterrupt(void* data)
{
	AppleISP* isp = (AppleISP*)data;
	if (!isp->fBooted)
		return B_UNHANDLED_INTERRUPT;
	uint32 status = isp->_Read(isp->fMbox, ISP_MBOX_INTERRUPT);
	if (status == 0)
		return B_UNHANDLED_INTERRUPT;
	isp->_Write(isp->fMbox2, ISP_MBOX2_ACK, status);
	isp->fStats.interrupts++;
	release_sem_etc(isp->fInterruptSem, 1, B_DO_NOT_RESCHEDULE);
	return B_INVOKE_SCHEDULER;
}


status_t
AppleISP::_ServiceThread(void* data)
{
	((AppleISP*)data)->_Service();
	return B_OK;
}


void
AppleISP::_Service()
{
	while (!fServiceQuit) {
		acquire_sem_etc(fInterruptSem, 1, B_RELATIVE_TIMEOUT,
			fInterruptInstalled ? 100000 : 5000);
		if (fServiceQuit)
			break;
		_HandleIncoming(fChannelMemory);
		_HandleIncoming(fChannelLog);
		_HandleIncoming(fChannelFromFirmware);
		fReplyCondition.NotifyAll();
	}
}


void
AppleISP::_WriteMessage(IspChannel* channel, uint32 index,
	const isp_message& message)
{
	volatile uint64* slot = (volatile uint64*)&channel->messages[index];
	for (int i = 1; i < 8; i++)
		slot[i] = message.arg[i];
	memory_write_barrier();
	// the first word says that the rest is there
	slot[0] = message.arg[0];
	memory_write_barrier();
}


void
AppleISP::_Ring(IspChannel* channel)
{
	_Write(fMbox2, ISP_MBOX2_DOORBELL, 1u << channel->source);
}


void
AppleISP::_HandleIncoming(IspChannel* channel)
{
	if (channel == NULL)
		return;
	for (uint32 n = 0; n < channel->count; n++) {
		isp_message message;
		volatile uint64* slot
			= (volatile uint64*)&channel->messages[channel->cursor];
		message.arg[0] = slot[0];
		uint32 flag = message.arg[0] & 0xf;
		if (flag == ISP_MESSAGE_DONE || flag == ISP_MESSAGE_LOG_DONE)
			return;
		memory_read_barrier();
		for (int i = 1; i < 8; i++)
			message.arg[i] = slot[i];

		if (channel == fChannelMemory)
			_HandleMemoryRequest(message);
		else if (channel == fChannelLog)
			_HandleLog(message);
		else
			_HandleBuffers(message);

		_WriteMessage(channel, channel->cursor, message);
		_Ring(channel);
		channel->cursor = (channel->cursor + 1) % channel->count;
	}
}


void
AppleISP::_HandleMemoryRequest(isp_message& message)
{
	if (message.arg[0] != 0) {
		// a "free": the firmware uses some of it afterwards, so it all
		// stays until the coprocessor is stopped
		TRACE("memory at %#" B_PRIx64 " given back\n", message.arg[0]);
		message.arg[0] |= ISP_MESSAGE_DONE;
		message.arg[1] = message.arg[2] = 0;
		return;
	}
	uint64 size = message.arg[1];
	uint32 tag = (uint32)message.arg[2];
	// the log and the small lists of finished buffers are read by the CPU
	bool cpu = tag == ISP_TAG_LOG || (tag == ISP_TAG_MISC && size <= 0x10000);
	IspSurface* surface = size > 0 && size <= 256 * 1024 * 1024
		? _Allocate(size, tag, cpu) : NULL;
	if (surface == NULL) {
		TRACE_ALWAYS("the firmware asked for %#" B_PRIx64 " bytes (%#" B_PRIx32
			"), which were not there\n", size, tag);
		message.arg[0] = ISP_MESSAGE_DONE;
	} else {
		message.arg[0] = surface->address | ISP_MESSAGE_DONE;
		if (tag == ISP_TAG_LOG)
			fLogSurface = surface;
		TRACE("%#" B_PRIx64 " bytes for \"%c%c%c%c\" at %#" B_PRIx64 "\n",
			size, (char)(tag >> 24), (char)(tag >> 16), (char)(tag >> 8),
			(char)tag, surface->address);
	}
	message.arg[1] = message.arg[2] = 0;
}


void
AppleISP::_HandleLog(isp_message& message)
{
	uint64 address = message.arg[0] & ~(uint64)3;
	uint32 length = (uint32)message.arg[1];
	if (length > 0 && length < 1024) {
		const char* text = (const char*)_Translate(address, length);
		if (text != NULL) {
			char line[1024];
			memcpy(line, text, length);
			line[length] = '\0';
			while (length > 0 && (line[length - 1] == '\n'
					|| line[length - 1] == '\r' || line[length - 1] == ' ')) {
				line[--length] = '\0';
			}
			bool error = strstr(line, "ERR:") != NULL;
			if (length > 0 && (fTrace || (error && fLogLines < kMaxLoggedErrors))) {
				if (!fTrace && ++fLogLines == kMaxLoggedErrors)
					TRACE_ALWAYS("firmware: %s (further errors not logged)\n", line);
				else
					TRACE_ALWAYS("firmware: %s\n", line);
			}
		}
	}
	message.arg[0] = ISP_MESSAGE_DONE;
	message.arg[1] = message.arg[2] = 0;
}


void
AppleISP::_HandleBuffers(isp_message& message)
{
	uint64 address = message.arg[0];
	uint32 size = (uint32)message.arg[1];
	bool rendered = message.arg[2] == ISP_BUFFERS_RENDERED;
	const isp_buffer_list* list = size >= sizeof(isp_buffer_list)
		? (const isp_buffer_list*)_Translate(address, size) : NULL;

	if (list != NULL) {
		MutexLocker locker(fBufferLock);
		uint64 count = min_c(list->count,
			(size - sizeof(isp_buffer_list)) / sizeof(isp_buffer_entry));
		bigtime_t now = system_time();
		for (uint64 i = 0; i < count; i++) {
			const isp_buffer_entry& entry = list->entries[i];
			if (entry.pool == ISP_POOL_META) {
				for (int j = 0; j < ISP_META_COUNT; j++) {
					if (fMeta[j] != NULL && fMeta[j]->address == entry.address[0])
						fMetaQueued[j] = false;
				}
				continue;
			}
			for (uint32 j = 0; j < fBufferCount; j++) {
				IspFrameBuffer& frame = fFrames[j];
				if (frame.surface == NULL
					|| frame.surface->address != entry.address[0]) {
					continue;
				}
				if (!rendered) {
					frame.state = IspFrameBuffer::FREE;
					fStats.errors++;
					break;
				}
				// the newest frame waits for its reader, an older one that
				// still waits goes back
				for (uint32 k = 0; k < fBufferCount; k++) {
					if (fFrames[k].state == IspFrameBuffer::READY) {
						fFrames[k].state = IspFrameBuffer::FREE;
						fStats.dropped++;
					}
				}
				frame.state = IspFrameBuffer::READY;
				frame.sequence = fSequence++;
				frame.timestamp = now;
				fStats.frames++;
				if (fStats.first_frame == 0)
					fStats.first_frame = now;
				break;
			}
		}
	} else
		TRACE_ALWAYS("finished buffers at %#" B_PRIx64 " not readable\n", address);

	message.arg[0] |= ISP_MESSAGE_DONE;
	message.arg[1] = 0;
	message.arg[2] = ISP_BUFFERS_ANSWER;

	if (fStreaming)
		_Requeue();
	fFrameCondition.NotifyAll();
}


/*!	Hands every buffer that is ours and not waiting for a reader to the
	firmware, without waiting for its answer: each slot of the channel has a
	list of its own, and a slot is only used again once it was answered.
*/
void
AppleISP::_Requeue()
{
	MutexLocker locker(fBufferLock);
	IspChannel* channel = fChannelToFirmware;
	if (channel == NULL || fLists == NULL)
		return;
	uint32 slot = channel->cursor;
	volatile uint64* message = (volatile uint64*)&channel->messages[slot];
	if ((message[0] & 0xf) != ISP_MESSAGE_DONE) {
		TRACE("buffer slot %" B_PRIu32 " not yet answered\n", slot);
		return;
	}

	isp_buffer_list* list = (isp_buffer_list*)(fLists->cpu
		+ slot * kListSlotSize);
	uint32 count = 0;
	isp_buffer_entry entries[ISP_META_COUNT + ISP_MAX_FRAME_BUFFERS];
	memset(entries, 0, sizeof(entries));
	for (int i = 0; i < ISP_META_COUNT; i++) {
		if (fMeta[i] == NULL || fMetaQueued[i])
			continue;
		isp_buffer_entry& entry = entries[count++];
		entry.address[0] = fMeta[i]->address;
		entry.flags[0] = ISP_PLANE_GIVEN;
		entry.planes = 1;
		entry.pool = ISP_POOL_META;
		fMetaQueued[i] = true;
	}
	for (uint32 i = 0; i < fBufferCount; i++) {
		IspFrameBuffer& frame = fFrames[i];
		if (frame.surface == NULL || frame.state != IspFrameBuffer::FREE)
			continue;
		isp_buffer_entry& entry = entries[count++];
		entry.address[0] = frame.surface->address;
		entry.address[1] = frame.surface->address + fStride * fHeight;
		entry.flags[0] = entry.flags[1] = ISP_PLANE_GIVEN;
		entry.planes = 2;
		entry.pool = ISP_POOL_RENDERED;
		frame.state = IspFrameBuffer::QUEUED;
	}
	if (count == 0)
		return;
	list->type = 1;
	list->count = count;
	memcpy(list->entries, entries, count * sizeof(isp_buffer_entry));
	size_t length = sizeof(isp_buffer_list) + count * sizeof(isp_buffer_entry);

	isp_message submit = {};
	submit.arg[0] = fLists->address + slot * kListSlotSize;
	submit.arg[1] = max_c(length, (size_t)ISP_BUFFERS_MIN_SIZE);
	submit.arg[2] = ISP_BUFFERS_SUBMIT;
	_WriteMessage(channel, slot, submit);
	_Ring(channel);
	channel->cursor = (slot + 1) % channel->count;
}


status_t
AppleISP::_Send(IspChannel* channel, const isp_message& message,
	bigtime_t timeout)
{
	uint32 slot = channel->cursor;
	_WriteMessage(channel, slot, message);
	_Ring(channel);

	volatile uint64* answer = (volatile uint64*)&channel->messages[slot];
	bigtime_t end = system_time() + timeout;
	while (true) {
		ConditionVariableEntry entry;
		fReplyCondition.Add(&entry);
		if (answer[0] == (message.arg[0] | ISP_MESSAGE_DONE))
			break;
		if (system_time() > end) {
			TRACE_ALWAYS("%s: no answer to %#" B_PRIx64 " %#" B_PRIx64 " %#"
				B_PRIx64 "\n", channel->name, message.arg[0], message.arg[1],
				message.arg[2]);
			return B_TIMED_OUT;
		}
		entry.Wait(B_RELATIVE_TIMEOUT, 20000);
	}
	memory_read_barrier();
	channel->cursor = (slot + 1) % channel->count;
	return B_OK;
}


/*!	\a arguments start with the opcode word; the answer replaces the first
	\a outSize bytes.
*/
status_t
AppleISP::_Command(const char* name, void* arguments, size_t inSize,
	size_t outSize)
{
	MutexLocker locker(fCommandLock);
	if (!fBooted || fChannelIO == NULL || fCommandBuffer == NULL)
		return B_NO_INIT;
	if (inSize > 0x200 || outSize > 0x200)
		return B_BAD_VALUE;

	memset(fCommandBuffer, 0, 0x200);
	memcpy(fCommandBuffer, arguments, inSize);
	isp_message message = {};
	message.arg[0] = fCommandAddress;
	message.arg[1] = inSize;
	message.arg[2] = outSize;
	bigtime_t start = system_time();
	status_t status = _Send(fChannelIO, message, kCommandTimeout);
	if (status != B_OK) {
		TRACE_ALWAYS("command \"%s\" (%#" B_PRIx64 "): %s\n", name,
			*(uint64*)arguments >> 32, strerror(status));
		return status;
	}
	if (outSize > 0)
		memcpy(arguments, fCommandBuffer, outSize);
	TRACE("command \"%s\": %" B_PRId64 " us\n", name, system_time() - start);
	return B_OK;
}


// #pragma mark - the camera


status_t
AppleISP::_Detect()
{
	struct { uint64 opcode; uint8 data[0x1c - 8]; } _PACKED config = {};
	config.opcode = CISP_OPCODE(CISP_CMD_CONFIG_GET);
	status_t status = _Command("config get", &config, sizeof(config),
		sizeof(config));
	if (status != B_OK)
		return status;
	uint32 channels = *(uint32*)((uint8*)&config + ISP_CONFIG_CHANNELS);
	if (channels == 0) {
		TRACE_ALWAYS("the firmware has no camera\n");
		return B_DEVICE_NOT_FOUND;
	}

	uint8 info[ISP_INFO_SIZE] = {};
	*(uint64*)info = CISP_OPCODE(CISP_CMD_CH_INFO_GET);
	status = _Command("channel info", info, sizeof(info), sizeof(info));
	if (status != B_OK)
		return status;
	fInfo.sensor = *(uint32*)(info + ISP_INFO_SENSOR);
	memset(fInfo.module, 0, sizeof(fInfo.module));
	memcpy(fInfo.module, info + ISP_INFO_MODULE, ISP_INFO_MODULE_LENGTH);
	uint32 presets = *(uint32*)(info + ISP_INFO_PRESETS);
	fDetected = true;
	TRACE_ALWAYS("found sensor %" B_PRIx32 " %s on channel 0 (%" B_PRIu32
		" channels, %" B_PRIu32 " sensor modes, clock %" B_PRIu32 " Hz)\n",
		fInfo.sensor, fInfo.module, channels, presets,
		*(uint32*)(info + ISP_INFO_TIMESTAMP_RATE));
	return B_OK;
}


/*!	The sensor's calibration ("setfile"), Apple's data: the importer takes
	it from the Mac's vendor firmware archive. The file of a module starts
	with its number and revision, big-endian (isp_8720_01XX.dat: 0x8720....).
	Two files fit the M1 iMac's IMX364 (8720 and 8723); the first is taken,
	as Linux does. Without one the camera runs uncalibrated.
*/
status_t
AppleISP::_LoadCalibration()
{
	static const struct { uint32 sensor; const char* file; } kFiles[] = {
		{ 0x364, "isp_8720_01XX.dat" },
		{ 0x364, "isp_8723_01XX.dat" },
		{ 0x248, "isp_1820_01XX.dat" },
		{ 0x248, "isp_1822_02XX.dat" },
		{ 0x558, "isp_1921_01XX.dat" },
		{ 0x558, "isp_1922_02XX.dat" },
	};
	static const directory_which kPlaces[] = {
		B_SYSTEM_NONPACKAGED_DATA_DIRECTORY,
		B_SYSTEM_DATA_DIRECTORY
	};

	for (size_t f = 0; f < B_COUNT_OF(kFiles); f++) {
		if (kFiles[f].sensor != fInfo.sensor)
			continue;
		for (size_t p = 0; p < B_COUNT_OF(kPlaces); p++) {
			char path[B_PATH_NAME_LENGTH];
			if (find_directory(kPlaces[p], -1, false, path, sizeof(path))
					!= B_OK) {
				continue;
			}
			strlcat(path, CALIBRATION_DIRECTORY, sizeof(path));
			strlcat(path, kFiles[f].file, sizeof(path));
			int fd = open(path, O_RDONLY);
			if (fd < 0)
				continue;
			struct stat stat;
			ssize_t bytesRead = -1;
			if (fstat(fd, &stat) == 0 && stat.st_size >= 16
				&& stat.st_size <= ISP_DATA_SIZE) {
				bytesRead = read(fd, fData->cpu, stat.st_size);
			}
			close(fd);
			uint32 module = strtoul(kFiles[f].file + 4, NULL, 16);
			uint32 magic = B_BENDIAN_TO_HOST_INT32(*(uint32*)fData->cpu);
			if (bytesRead != stat.st_size || (magic >> 16) != module) {
				TRACE_ALWAYS("%s is no calibration of module %" B_PRIx32 "\n",
					path, module);
				continue;
			}
			// the file is padded with zeros, which the firmware is not
			// given: it ends with its last word that is not 0
			uint32 length = bytesRead & ~3;
			while (length > 4 && *(uint32*)(fData->cpu + length - 4) == 0)
				length -= 4;
			memory_write_barrier();
			struct {
				uint64 opcode;
				uint32 channel;
				uint64 address;
				uint32 size;
			} _PACKED load = { CISP_OPCODE(CISP_CMD_CH_SET_FILE_LOAD), 0,
				fData->address, length };
			status_t status = _Command("calibration", &load, sizeof(load));
			TRACE_ALWAYS("calibration %s (%#" B_PRIx32 ", %" B_PRIu32 " of %"
				B_PRIdSSIZE " bytes): %s\n", kFiles[f].file, magic, length,
				bytesRead, strerror(status));
			fInfo.calibrated = status == B_OK;
			return status;
		}
	}
	TRACE_ALWAYS("no calibration for sensor %" B_PRIx32 " (data/firmware/"
		"apple_isp, from the Mac's vendor firmware: apple_firmware_import "
		"installs it): the picture is uncalibrated\n", fInfo.sensor);
	fInfo.calibrated = false;
	return B_ENTRY_NOT_FOUND;
}


status_t
AppleISP::_Configure(uint32 index)
{
	const apple_isp_preset& preset = fInfo.presets[index];
	struct { uint64 opcode; uint32 a; } _PACKED one;
	struct { uint64 opcode; uint32 a, b; } _PACKED two;
	struct { uint64 opcode; uint32 a, b, c; } _PACKED three;
	status_t status;
#define ONE(op, name, x) \
	one.opcode = CISP_OPCODE(op); one.a = (x); \
	if ((status = _Command(name, &one, sizeof(one))) != B_OK) return status
#define TWO(op, name, x, y) \
	two.opcode = CISP_OPCODE(op); two.a = (x); two.b = (y); \
	if ((status = _Command(name, &two, sizeof(two))) != B_OK) return status

	one.opcode = CISP_OPCODE(CISP_CMD_FLICKER_SENSOR_SET);
	one.a = 0;
	status = _Command("flicker sensor", &one, sizeof(one), sizeof(one));
	if (status != B_OK)
		return status;
	_LoadCalibration();

	TWO(CISP_CMD_CH_SBS_ENABLE, "SBS", 0, 1);
	TWO(CISP_CMD_CH_CAMERA_CONFIG_SELECT, "sensor mode", 0,
		fPresetIndex[index]);
	TWO(CISP_CMD_CH_BUFFER_RECYCLE_MODE_SET, "recycle mode", 0, 1);
	ONE(CISP_CMD_CH_BUFFER_RECYCLE_START, "recycle start", 0);

	struct { uint64 opcode; uint32 channel, left, top, width, height; } _PACKED
		crop = { CISP_OPCODE(CISP_CMD_CH_CROP_SET), 0, preset.crop_left,
			preset.crop_top, preset.crop_width, preset.crop_height };
	status = _Command("crop", &crop, sizeof(crop));
	if (status != B_OK)
		return status;
	struct {
		uint64 opcode;
		uint32 channel, width, height, colorSpace, format;
		uint32 strides[3];
		uint32 paddingRows, height2, compress, width2;
	} _PACKED output = { CISP_OPCODE(CISP_CMD_CH_OUTPUT_CONFIG_SET), 0,
		fWidth, fHeight, 1 /* Rec. 709 */, 0 /* two planes */,
		{ fStride, fStride, 0 }, 0, fHeight, 0, fWidth };
	status = _Command("output", &output, sizeof(output));
	if (status != B_OK)
		return status;

	TWO(CISP_CMD_CH_PREVIEW_STREAM_SET, "preview stream", 0, 1);
	ONE(CISP_CMD_CH_CNR_START, "CNR", 0);
	struct { uint64 opcode; uint32 channel, useCase, mode, chroma; } _PACKED
		mbnr = { CISP_OPCODE(CISP_CMD_CH_MBNR_ENABLE), 0, 0, 1, 1 };
	status = _Command("MBNR", &mbnr, sizeof(mbnr));
	if (status != B_OK)
		return status;
	struct { uint64 opcode; uint32 channel; uint32 values[6]; } _PACKED
		metering = { CISP_OPCODE(CISP_CMD_APPLE_CH_AE_FD_SCENE_METERING_CONFIG_SET),
			0, { 0xb8, 0x2000200, 0x280800, 0xe10028, 0xa0399, 0x3cc02cc } };
	status = _Command("scene metering", &metering, sizeof(metering),
		sizeof(metering));
	if (status != B_OK)
		return status;
	TWO(CISP_CMD_APPLE_CH_AE_METERING_MODE_SET, "metering mode", 0, 3);
	TWO(CISP_CMD_CH_AE_STABILITY_SET, "AE stability", 0, 32);
	TWO(CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET, "AE to stable", 0, 20);
	struct { uint64 opcode; uint32 channel; uint8 format, type; uint16 compress;
		uint32 reserved; } _PACKED sif
		= { CISP_OPCODE(CISP_CMD_CH_SIF_PIXEL_FORMAT_SET), 0, 3, 1, 0, 0 };
	status = _Command("sensor format", &sif, sizeof(sif));
	if (status != B_OK)
		return status;
	TWO(CISP_CMD_CH_AE_FRAME_RATE_MAX_SET, "frame rate max", 0,
		ISP_FRAME_RATE_MAX);
	TWO(CISP_CMD_CH_AE_FRAME_RATE_MIN_SET, "frame rate min", 0,
		ISP_FRAME_RATE_MIN);
	const fdt32_t* temporal = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"apple,temporal-filter", NULL);
	three.opcode = CISP_OPCODE(CISP_CMD_APPLE_CH_TEMPORAL_FILTER_START);
	three.a = 0;
	three.b = 1;
	three.c = temporal != NULL ? fdt32_to_cpu(*temporal) : 0;
	status = _Command("temporal filter", &three, sizeof(three));
	if (status != B_OK)
		return status;
	ONE(CISP_CMD_APPLE_CH_MOTION_HISTORY_START, "motion history", 0);
	ONE(CISP_CMD_APPLE_CH_TEMPORAL_FILTER_ENABLE, "temporal filter on", 0);

	uint16 pools[] = { ISP_POOL_META, ISP_POOL_META_CAPTURE };
	for (size_t i = 0; i < B_COUNT_OF(pools); i++) {
		struct {
			uint64 opcode;
			uint32 channel;
			uint16 type;
			uint16 count;
			uint32 metaSize[2];
			uint64 reserved[3];
			uint32 zero[0x19];
			uint32 dataBlocks;
			uint32 compress;
		} _PACKED pool = {};
		static_assert(sizeof(pool) == 0x9c, "pool");
		pool.opcode = CISP_OPCODE(CISP_CMD_CH_BUFFER_POOL_CONFIG_SET);
		pool.type = pools[i];
		pool.count = ISP_META_COUNT;
		pool.metaSize[0] = pool.metaSize[1] = ISP_META_SIZE;
		pool.dataBlocks = 1;
		status = _Command("buffer pool", &pool, sizeof(pool), sizeof(pool));
		if (status != B_OK)
			return status;
	}
#undef ONE
#undef TWO
	return B_OK;
}


// #pragma mark - public


status_t
AppleISP::GetInfo(apple_isp_info* info)
{
	MutexLocker locker(fLock);
	if (!fDetected && !fStreaming) {
		status_t status = _Boot();
		if (status == B_OK)
			status = _Detect();
		if (status == B_OK) {
			struct { uint64 opcode; uint32 a; } _PACKED one
				= { CISP_OPCODE(CISP_CMD_CH_STOP), 0 };
			_Command("channel stop", &one, sizeof(one));
			one.opcode = CISP_OPCODE(CISP_CMD_CH_BUFFER_RETURN);
			_Command("buffer return", &one, sizeof(one));
		}
		_ShutdownFirmware();
		_PowerDown();
		if (status != B_OK)
			return status;
	}
	*info = fInfo;
	return B_OK;
}


status_t
AppleISP::Start(uint32 preset, apple_isp_start* start)
{
	MutexLocker locker(fLock);
	if (fStreaming)
		return B_BUSY;
	if (preset >= fInfo.preset_count)
		return B_BAD_VALUE;

	fWidth = fInfo.presets[preset].width;
	fHeight = fInfo.presets[preset].height;
	fStride = (fWidth + 63) & ~63u;
	fFrameSize = fStride * fHeight * 3 / 2;
	memset(&fStats, 0, sizeof(fStats));
	fStats.started = system_time();
	fSequence = 0;
	fLastRead = 0;

	status_t status = _Boot();
	if (status == B_OK && !fDetected)
		status = _Detect();
	if (status == B_OK)
		status = _Configure(preset);
	for (int i = 0; i < ISP_META_COUNT && status == B_OK; i++) {
		fMeta[i] = _Allocate(ISP_META_SIZE, 'META', false);
		fMetaQueued[i] = false;
		if (fMeta[i] == NULL)
			status = B_NO_MEMORY;
	}
	for (uint32 i = 0; i < fBufferCount && status == B_OK; i++) {
		fFrames[i].surface = _Allocate(fFrameSize, 'FRAM', true, true);
		fFrames[i].state = IspFrameBuffer::FREE;
		if (fFrames[i].surface == NULL)
			status = B_NO_MEMORY;
	}
	if (status == B_OK) {
		fStreaming = true;
		_Requeue();
		struct { uint64 opcode; uint32 channel; } _PACKED channelStart
			= { CISP_OPCODE(CISP_CMD_CH_START), 0 };
		status = _Command("channel start", &channelStart,
			sizeof(channelStart));
	}
	if (status != B_OK) {
		TRACE_ALWAYS("start: %s\n", strerror(status));
		fStreaming = false;
		_ShutdownFirmware();
		_PowerDown();
		return status;
	}

	TRACE_ALWAYS("streaming %" B_PRIu32 "x%" B_PRIu32 " (preset %" B_PRIu32
		"), %" B_PRIu32 " buffers, the firmware has %" B_PRIu32 " KiB; started "
		"in %" B_PRId64 " ms\n", fWidth, fHeight, preset, fBufferCount,
		fFirmwareMemory, (system_time() - fStats.started) / 1000);
	if (start != NULL) {
		start->preset = preset;
		start->width = fWidth;
		start->height = fHeight;
		start->stride = fStride;
		start->frame_size = fFrameSize;
	}
	return B_OK;
}


status_t
AppleISP::Stop()
{
	MutexLocker locker(fLock);
	if (!fStreaming)
		return B_OK;
	{
		MutexLocker bufferLocker(fBufferLock);
		fStreaming = false;
	}
	struct { uint64 opcode; uint32 channel; } _PACKED one
		= { CISP_OPCODE(CISP_CMD_CH_STOP), 0 };
	_Command("channel stop", &one, sizeof(one));
	one.opcode = CISP_OPCODE(CISP_CMD_CH_BUFFER_RETURN);
	_Command("buffer return", &one, sizeof(one));
	fStats.firmware_memory = fFirmwareMemory;
	_ShutdownFirmware();
	// wake readers before the buffers go
	fFrameCondition.NotifyAll();
	while (true) {
		MutexLocker bufferLocker(fBufferLock);
		bool reading = false;
		for (uint32 i = 0; i < fBufferCount; i++)
			reading |= fFrames[i].state == IspFrameBuffer::READING;
		if (!reading)
			break;
		bufferLocker.Unlock();
		snooze(1000);
	}
	_PowerDown();

	bigtime_t span = fStats.first_frame != 0
		? system_time() - fStats.first_frame : 0;
	TRACE_ALWAYS("stopped: %" B_PRIu32 " frames (%" B_PRIu32 " read, %" B_PRIu32
		" dropped, %" B_PRIu32 " errors) in %" B_PRId64 " ms, %" B_PRIu32
		" interrupts\n", fStats.frames, fStats.read, fStats.dropped,
		fStats.errors, span / 1000, fStats.interrupts);
	return B_OK;
}


status_t
AppleISP::ReadFrame(void* buffer, size_t size, bigtime_t timeout,
	uint32* _sequence, uint32* _dropped, bigtime_t* _timestamp)
{
	if (size < fFrameSize)
		return B_BUFFER_OVERFLOW;
	bigtime_t end = system_time() + timeout;
	IspFrameBuffer* frame = NULL;
	while (true) {
		ConditionVariableEntry entry;
		fFrameCondition.Add(&entry);
		{
			MutexLocker locker(fBufferLock);
			if (!fStreaming)
				return B_NO_INIT;
			for (uint32 i = 0; i < fBufferCount; i++) {
				if (fFrames[i].state == IspFrameBuffer::READY) {
					frame = &fFrames[i];
					frame->state = IspFrameBuffer::READING;
					break;
				}
			}
		}
		if (frame != NULL)
			break;
		if (system_time() >= end)
			return B_TIMED_OUT;
		status_t status = entry.Wait(B_ABSOLUTE_TIMEOUT | B_CAN_INTERRUPT,
			end);
		if (status == B_INTERRUPTED)
			return status;
	}

	// what the coprocessor wrote, not what the caches may have fetched
	// before it was done
	_InvalidateCache(frame->surface->cpu, fFrameSize);
	status_t status = user_memcpy(buffer, frame->surface->cpu, fFrameSize);
	uint32 sequence = frame->sequence;
	bigtime_t timestamp = frame->timestamp;
	{
		MutexLocker locker(fBufferLock);
		frame->state = IspFrameBuffer::FREE;
		fStats.read++;
	}
	if (fStreaming)
		_Requeue();
	if (status != B_OK)
		return status;
	*_dropped = sequence - fLastRead;
	fLastRead = sequence + 1;
	*_sequence = sequence;
	*_timestamp = timestamp;
	return B_OK;
}


void
AppleISP::_InvalidateCache(const void* address, size_t size)
{
	addr_t end = (addr_t)address + size;
	for (addr_t line = (addr_t)address & ~(addr_t)(fCacheLine - 1);
			line < end; line += fCacheLine) {
		arm64_invalidate_data_cache_line_poc(line);
	}
	asm volatile("dsb sy" ::: "memory");
}


void
AppleISP::GetStats(apple_isp_stats* stats)
{
	*stats = fStats;
	stats->firmware_memory = fStreaming ? fFirmwareMemory
		: fStats.firmware_memory;
}


/*!	At restart, and when the driver goes: nothing may be left running that
	writes into memory the next system owns.
*/
void
AppleISP::Shutdown()
{
	Stop();
	MutexLocker locker(fLock);
	if (fBooted || fPowered) {
		_ShutdownFirmware();
		_PowerDown();
	}
}
