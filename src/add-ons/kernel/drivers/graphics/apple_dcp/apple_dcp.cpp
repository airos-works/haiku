/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The backlight of the built-in panel of Apple Silicon Macs, through the
 * display coprocessor (DCP). Its firmware runs IOMobileFramebuffer; the
 * brightness is three fields of a swap record, and a swap that changes no
 * layer changes only the backlight. The picture stays what the boot loaders
 * left: the boot frame buffer in layer 0, which the frame buffer driver
 * draws on as before.
 *
 * What the coprocessor needs: its own DART (locked by Apple's boot loader:
 * new mappings go into free slots of its tables), the display's DART for
 * the "piodma" reader of a few buffers, RTKit woken from the "quiesced"
 * state m1n1 leaves it in (and put back there at restart), and the
 * endpoint's start with its callbacks (dcp_iomfb.cpp). Never a reset, never
 * RTKit's sleep: nobody knows what that does to a built-in panel's picture.
 *
 * References: m1n1 (src/dcp.c, src/display.c, proxyclient/m1n1/fw/dcp;
 * MIT), OpenBSD (apldcp.c, rtkit.c, apldart.c; ISC), Linux'
 * drivers/gpu/drm/apple ("GPL-2.0-only OR MIT", used under MIT). Checked
 * against a rehearsal of the same sequence from m1n1's proxy on the M1 iMac
 * (tools/pi/dcp_bl.py of the lab).
 *
 * Off unless /boot/home/config/settings/kernel/drivers/apple_dcp says
 * "enable true". Publishes /dev/panel/apple_dcp (panel_control.h).
 *
 * A system sleep can power the display pipe off and on again, as Linux does
 * for DPMS off ("sleep_power_off true", off by default: the picture after
 * the power on has not been seen by anyone yet). The pipe and the panel take
 * 7.8 W of the 12.3 W an idle M1 iMac draws with its backlight off.
 */


#include "apple_dcp.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include <Drivers.h>
#include <KernelExport.h>
#include <driver_settings.h>
#include <kdevice_manager.h>
#include <shutdown_hooks.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include <graphics/common/panel_control.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_soc.h"
#include "dcp_backlight.h"
#include "dcp_iomfb_13_5.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_dcp: " x)

#define APPLE_DCP_SETTINGS	"apple_dcp"
#define DEVICE_NAME			"panel/apple_dcp"

// The device addresses Map() hands out, in both DARTs: slots of their first
// level tables that the boot loader left free (checked when adopted). Linux
// used the top of the window the device tree gives (below 0xfc000000), m1n1's
// tools 0x80000000.
static const struct {
	uint64	base;
	uint64	size;
} kWindows[] = {
	{ 0xf0000000, 0x0c000000 },
	{ 0x80000000, 0x10000000 },
};

extern void* gFDT;

int32 api_version = B_CUR_DRIVER_API_VERSION;

// the display pipe's requests in a system sleep
static const int32 kPipeNone = 0;
static const int32 kPipeOff = 1;
static const int32 kPipeOn = 2;

// the layer address registers of the display pipe: at 0x54 and 0x1018 of
// this part of its "disp-0" registers (0x230050000 on the M1)
static const phys_addr_t kLayerRegistersOffset = 0x50000;
static const size_t kLayerRegistersSize = 0x2000;

static AppleDCP* sDCP;
static const char* sDeviceNames[] = { DEVICE_NAME, NULL };


//	#pragma mark - DCPMemory


DCPMemory::DCPMemory(AppleDart& dart)
	:
	fDart(dart)
{
	memset(fMappings, 0, sizeof(fMappings));
}


status_t
DCPMemory::Map(phys_addr_t address, size_t size, uint64* _deviceAddress)
{
	size = ROUNDUP(size, APPLE_DART_PAGE_SIZE);
	status_t status = fDart.Map(0, address, size, _deviceAddress);
	if (status != B_OK)
		return status;
	// remembered for Unmap(), which only knows the physical address
	for (size_t i = 0; i < B_COUNT_OF(fMappings); i++) {
		if (fMappings[i].size == 0) {
			fMappings[i].address = address;
			fMappings[i].size = size;
			fMappings[i].device_address = *_deviceAddress;
			break;
		}
	}
	return B_OK;
}


void
DCPMemory::Unmap(phys_addr_t address, size_t size)
{
	// RTKit's buffers, given back when the coprocessor is quiesced
	for (size_t i = 0; i < B_COUNT_OF(fMappings); i++) {
		if (fMappings[i].size != 0 && fMappings[i].address == address) {
			fDart.Unmap(0, fMappings[i].device_address, fMappings[i].size);
			fMappings[i].size = 0;
			return;
		}
	}
}


status_t
DCPMemory::Lookup(uint64 deviceAddress, size_t size, phys_addr_t* _address)
{
	// The firmware names its own buffers with the bits of the main CPU's
	// memory window above the 32 the DART takes ("asc-dram-mask" in
	// Apple's device tree).
	return fDart.Translate(0, deviceAddress & 0xffffffffULL, _address);
}


//	#pragma mark - AppleDCP


AppleDCP::AppleDCP(int node)
	:
	fNode(node),
	fThread(-1),
	fQuit(false),
	fStarted(false),
	fFailed(false),
	fShutDown(false),
	fTrace(false),
	fModeSet(true),
	fPiodmaStream(4),
	fMemory(fDart),
	fRTKit("apple_dcp"),
	fRTKitAwake(false),
	fCoprocessor(0),
	fMailbox(0),
	fMailboxVector(0),
	fRegisterCount(0),
	fScratchRegister(0),
	fDoorbellRegister(0),
	fClockFrequency(0),
	fSharedArea(-1),
	fShared(NULL),
	fSharedPhysical(0),
	fSharedDevice(0),
	fInitialized(false),
	fMessageHead(0),
	fMessageCount(0),
	fTxOffset(0),
	fCallDepth(0),
	fCallbackDepth(0),
	fBrightnessScale(65536),
	fNits(0),
	fMaximumNits(DCP_MAXIMUM_NITS),
	fSwapsCompleted(0),
	fLastSwap(0),
	fRequestedLevel(-1),
	fRequestedPower(true),
	fBrightnessRequested(false),
	fPowerRequested(false),
	fResend(false),
	fAppliedNits(0),
	fAppliedPower(true),
	fApplied(false),
	fPipeRequest(kPipeNone),
	fPipeStatus(B_OK),
	fPipeOff(false),
	fPipeCycles(0),
	fFrameBufferDevice(0),
	fFrameBufferWidth(0),
	fFrameBufferHeight(0),
	fFrameBufferStride(0),
	fLayerFormat(DCP_FORMAT_W30R),
	fLayerArea(-1),
	fLayerRegisters(NULL)
{
	mutex_init(&fLock, "apple_dcp");
	B_INITIALIZE_SPINLOCK(&fRequestLock);
	memset(fRegisters, 0, sizeof(fRegisters));
	memset(fRegisterSizes, 0, sizeof(fRegisterSizes));
	memset(fCallDone, 0, sizeof(fCallDone));
	memset(fCallbackLogged, 0, sizeof(fCallbackLogged));
	for (size_t i = 0; i < B_COUNT_OF(fDescriptors); i++) {
		fDescriptors[i].area = -1;
		fDescriptors[i].used = false;
		fDescriptors[i].piodma = false;
	}
	// mem_desc ids start at 1
	fDescriptors[0].used = true;
}


AppleDCP::~AppleDCP()
{
	// The coprocessor may still read what was given to it (its RTKit
	// buffers, the shared memory, the D451 buffers): those areas stay.
	if (fLayerArea >= 0)
		delete_area(fLayerArea);
	mutex_destroy(&fLock);
}


static uint64
fdt_cells(const fdt32_t* cells, int count)
{
	uint64 value = 0;
	for (int i = 0; i < count; i++)
		value = (value << 32) | fdt32_to_cpu(cells[i]);
	return value;
}


/*!	Everything that is read from the device tree. */
status_t
AppleDCP::_FindDevices()
{
	size_t size;
	if (!apple_fdt_node_reg(fNode, 0, &fCoprocessor, &size))
		return B_BAD_DATA;

	// "disp-0" to "disp-4": what D411 hands out by index
	for (fRegisterCount = 0; fRegisterCount < B_COUNT_OF(fRegisters);
			fRegisterCount++) {
		if (!apple_fdt_node_reg(fNode, fRegisterCount + 1,
				&fRegisters[fRegisterCount], &fRegisterSizes[fRegisterCount]))
			break;
	}

	// the mailbox and its "recv-not-empty" interrupt
	int length;
	const fdt32_t* mboxes = (const fdt32_t*)fdt_getprop(gFDT, fNode, "mboxes",
		&length);
	int mailbox = mboxes == NULL ? -1
		: fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(mboxes[0]));
	if (mailbox < 0 || !apple_fdt_node_reg(mailbox, 0, &fMailbox, &size))
		return B_BAD_DATA;
	int index = fdt_stringlist_search(gFDT, mailbox, "interrupt-names",
		"recv-not-empty");
	const fdt32_t* interrupts = (const fdt32_t*)fdt_getprop(gFDT, mailbox,
		"interrupts", &length);
	if (index >= 0 && interrupts != NULL && length >= (index + 1) * 12
		&& fdt32_to_cpu(interrupts[index * 3]) == 0) {
		fMailboxVector = 32 + fdt32_to_cpu(interrupts[index * 3 + 1]);
	}

	// The bandwidth registers: <phandle reg-index entry offset> and
	// <phandle reg-index entry> of the power manager's node. "entry" is
	// the index D411 asks for them by (5 and 6, after the five display
	// ranges): without them the firmware logs "Couldn't map PMP Scratch
	// registers" and runs with its real-time bandwidth "DISABLED".
	const fdt32_t* scratch = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"apple,bw-scratch", &length);
	if (scratch != NULL && length >= 16) {
		int node = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(scratch[0]));
		uint32 entry = fdt32_to_cpu(scratch[2]);
		phys_addr_t base;
		if (node >= 0 && entry < B_COUNT_OF(fRegisters)
			&& apple_fdt_node_reg(node, fdt32_to_cpu(scratch[1]), &base,
				&size)) {
			fScratchRegister = base + fdt32_to_cpu(scratch[3]);
			fRegisters[entry] = base;
			fRegisterSizes[entry] = size;
			fRegisterCount = max_c(fRegisterCount, entry + 1);
		}
	}
	const fdt32_t* doorbell = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"apple,bw-doorbell", &length);
	if (doorbell != NULL && length >= 12) {
		int node = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(doorbell[0]));
		uint32 entry = fdt32_to_cpu(doorbell[2]);
		phys_addr_t base;
		if (node >= 0 && entry < B_COUNT_OF(fRegisters)
			&& apple_fdt_node_reg(node, fdt32_to_cpu(doorbell[1]), &base,
				&size)) {
			fDoorbellRegister = base;
			fRegisters[entry] = base;
			fRegisterSizes[entry] = size;
			fRegisterCount = max_c(fRegisterCount, entry + 1);
		}
	}

	// the clock: a fixed one
	const fdt32_t* clocks = (const fdt32_t*)fdt_getprop(gFDT, fNode, "clocks",
		&length);
	int clock = clocks == NULL ? -1
		: fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(clocks[0]));
	const fdt32_t* frequency = clock < 0 ? NULL
		: (const fdt32_t*)fdt_getprop(gFDT, clock, "clock-frequency", &length);
	if (frequency != NULL)
		fClockFrequency = fdt_cells(frequency, length / 4);

	// the panel's brightest
	int panel = fdt_subnode_offset(gFDT, fNode, "panel");
	const fdt32_t* maximum = panel < 0 ? NULL : (const fdt32_t*)fdt_getprop(
		gFDT, panel, "apple,max-brightness", &length);
	if (maximum != NULL && length == 4)
		fMaximumNits = min_c(fdt32_to_cpu(*maximum), DCP_MAXIMUM_NITS);

	TRACE_ALWAYS("coprocessor %#" B_PRIxPHYSADDR ", mailbox %#"
		B_PRIxPHYSADDR " (vector %" B_PRIu32 "), %" B_PRIu32 " register "
		"ranges, bandwidth %#" B_PRIx64 "/%#" B_PRIx64 ", clock %" B_PRIu64
		" Hz, panel up to %" B_PRIu32 " nits\n", fCoprocessor, fMailbox,
		fMailboxVector, fRegisterCount, fScratchRegister, fDoorbellRegister,
		fClockFrequency, fMaximumNits);
	if (fMailboxVector == 0 || fScratchRegister == 0 || fDoorbellRegister == 0
		|| fClockFrequency == 0 || fRegisterCount < 7) {
		return B_BAD_DATA;
	}
	return B_OK;
}


/*!	The coprocessor's DART (stream 0) and the display DART's "piodma" stream,
	both as Apple's boot loader left them, with one window of device
	addresses that is free in both.
*/
status_t
AppleDCP::_AdoptDarts()
{
	int length;
	const fdt32_t* iommus = (const fdt32_t*)fdt_getprop(gFDT, fNode, "iommus",
		&length);
	if (iommus == NULL || length < 4)
		return B_BAD_DATA;
	int dart = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(iommus[0]));
	if (dart < 0 || fdt32_to_cpu(iommus[1]) != 0)
		return B_BAD_DATA;

	int piodma = fdt_subnode_offset(gFDT, fNode, "piodma");
	const fdt32_t* piodmaIommus = piodma < 0 ? NULL : (const fdt32_t*)
		fdt_getprop(gFDT, piodma, "iommus", &length);
	if (piodmaIommus == NULL || length < 8)
		return B_BAD_DATA;
	int displayDart = fdt_node_offset_by_phandle(gFDT,
		fdt32_to_cpu(piodmaIommus[0]));
	fPiodmaStream = fdt32_to_cpu(piodmaIommus[1]);
	if (displayDart < 0)
		return B_BAD_DATA;

	status_t status = fDart.Init(dart, true);
	if (status == B_OK)
		status = fDisplayDart.Init(displayDart, true);
	if (status != B_OK)
		return status;

	for (size_t i = 0; i < B_COUNT_OF(kWindows); i++) {
		if (fDart.AdoptStream(0, kWindows[i].base, kWindows[i].size) != B_OK)
			continue;
		if (fDisplayDart.AdoptStream(fPiodmaStream, kWindows[i].base,
				kWindows[i].size) == B_OK) {
			return B_OK;
		}
		// AppleDart has no way to let a stream go: try the next window
		// with the coprocessor's DART as it is (its window stays unused)
		TRACE_ALWAYS("window %#" B_PRIx64 " is not free on the display's "
			"DART\n", kWindows[i].base);
		return B_BUSY;
	}
	return B_BUSY;
}


uint32
AppleDCP::_AllocateDescriptor()
{
	for (uint32 i = 1; i < B_COUNT_OF(fDescriptors); i++) {
		if (!fDescriptors[i].used) {
			fDescriptors[i].used = true;
			fDescriptors[i].area = -1;
			fDescriptors[i].piodma = false;
			return i;
		}
	}
	return 0;
}


status_t
AppleDCP::_AllocateBuffer(uint64 size, uint64* _device, uint64* _deviceSize,
	uint32* _id)
{
	uint32 id = _AllocateDescriptor();
	if (id == 0 || size == 0 || size > 64 * 1024 * 1024) {
		TRACE_ALWAYS("buffer of %#" B_PRIx64 " bytes refused\n", size);
		if (id != 0)
			fDescriptors[id].used = false;
		return B_NO_MEMORY;
	}
	MemoryDescriptor& descriptor = fDescriptors[id];
	size_t allocated = ROUNDUP(size, APPLE_DART_PAGE_SIZE);

	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = APPLE_DART_PAGE_SIZE;
	void* address;
	area_id area = create_area_etc(B_SYSTEM_TEAM, "apple_dcp buffer",
		allocated, B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0,
		&virtualRestrictions, &physicalRestrictions, &address);
	status_t status = area < 0 ? area : B_OK;
	physical_entry entry;
	if (status == B_OK) {
		memset(address, 0, allocated);
		status = get_memory_map(address, allocated, &entry, 1);
	}
	if (status == B_OK) {
		status = fDart.Map(0, entry.address, allocated,
			&descriptor.device_address);
	}
	if (status != B_OK) {
		if (area >= 0)
			delete_area(area);
		descriptor.used = false;
		TRACE_ALWAYS("buffer of %#" B_PRIx64 " bytes: %s\n", size,
			strerror(status));
		return status;
	}
	descriptor.area = area;
	descriptor.physical_address = entry.address;
	descriptor.size = ROUNDUP(size, 4096);
	*_device = descriptor.device_address;
	*_deviceSize = descriptor.size;
	*_id = id;
	if (fTrace) {
		TRACE_ALWAYS("buffer %" B_PRIu32 ": %#" B_PRIx64 " bytes at device "
			"address %#" B_PRIx64 "\n", id, size, descriptor.device_address);
	}
	return B_OK;
}


bool
AppleDCP::_IsDisplayRegister(uint64 physical, uint64 size) const
{
	for (uint32 i = 0; i < fRegisterCount; i++) {
		if (physical >= fRegisters[i]
			&& physical + size <= fRegisters[i] + fRegisterSizes[i]) {
			return true;
		}
	}
	return false;
}


/*!	Registers of the display for the coprocessor: only those the device
	tree gives it.
*/
status_t
AppleDCP::_MapPhysical(uint64 physical, uint64 size, uint64* _device,
	uint64* _deviceSize, uint32* _id)
{
	if (size == 0 || !_IsDisplayRegister(physical, size)) {
		TRACE_ALWAYS("refused to map %#" B_PRIx64 " (%#" B_PRIx64 " bytes): not "
			"a display register\n", physical, size);
		return B_NOT_ALLOWED;
	}
	uint32 id = _AllocateDescriptor();
	if (id == 0)
		return B_NO_MEMORY;
	uint64 base = ROUNDDOWN(physical, APPLE_DART_PAGE_SIZE);
	uint64 end = ROUNDUP(physical + size, APPLE_DART_PAGE_SIZE);
	uint64 device;
	status_t status = fDart.Map(0, base, end - base, &device);
	if (status != B_OK) {
		fDescriptors[id].used = false;
		return status;
	}
	fDescriptors[id].physical_address = physical;
	fDescriptors[id].device_address = device + (physical - base);
	fDescriptors[id].size = size;
	*_device = device + (physical - base);
	if (_deviceSize != NULL)
		*_deviceSize = ROUNDUP(size, 4096);
	*_id = id;
	return B_OK;
}


status_t
AppleDCP::Init()
{
	void* settings = load_driver_settings(APPLE_DCP_SETTINGS);
	fTrace = get_driver_boolean_parameter(settings, "trace", false, true);
	fModeSet = get_driver_boolean_parameter(settings, "mode_set", true, true);
	unload_driver_settings(settings);

	_FindFrameBuffer();

	fThread = spawn_kernel_thread(&_ThreadEntry, "apple_dcp",
		B_DISPLAY_PRIORITY, this);
	if (fThread < 0)
		return fThread;
	resume_thread(fThread);
	return B_OK;
}


void
AppleDCP::Uninit()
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
AppleDCP::_ThreadEntry(void* data)
{
	((AppleDCP*)data)->_Run();
	return B_OK;
}


status_t
AppleDCP::_Start()
{
	status_t status = _FindDevices();
	if (status != B_OK) {
		TRACE_ALWAYS("device tree not as expected: %s\n", strerror(status));
		return status;
	}
	status = _AdoptDarts();
	if (status != B_OK) {
		TRACE_ALWAYS("DARTs not adopted: %s\n", strerror(status));
		return status;
	}
	status = fRTKit.Init(fCoprocessor, fMailbox, &fMemory);
	if (status != B_OK)
		return status;
	if (!fRTKit.IsRunning()) {
		// m1n1 leaves it running and quiesced; starting it from nothing is
		// another story (and loses the picture)
		TRACE_ALWAYS("the coprocessor's CPU is not running: left alone\n");
		return B_NOT_SUPPORTED;
	}
	status = fRTKit.EnableInterrupt(fMailboxVector);
	if (status != B_OK) {
		TRACE_ALWAYS("no mailbox interrupt (%s): polled\n", strerror(status));
	}

	bigtime_t start = system_time();
	status = fRTKit.Boot();
	if (status != B_OK) {
		TRACE_ALWAYS("RTKit did not wake: %s\n", strerror(status));
		return status;
	}
	fRTKitAwake = true;
	TRACE_ALWAYS("RTKit awake in %" B_PRId64 " ms\n",
		(system_time() - start) / 1000);

	return _StartIomfb();
}


void
AppleDCP::_Stop()
{
	// back to where m1n1 left it; never sleep, never reset
	if (fRTKitAwake && !fRTKit.HasCrashed()) {
		status_t status = fRTKit.Quiesce();
		TRACE_ALWAYS("quiesced: %s\n", strerror(status));
	}
	fRTKitAwake = false;
	fRTKit.DisableInterrupt();
}


status_t
AppleDCP::_ApplyRequests()
{
	// the pipe is off for a sleep: the requests wait until it is on again
	// (its power on applies the level and the backlight's state)
	if (fPipeOff)
		return B_OK;

	cpu_status state = disable_interrupts();
	acquire_spinlock(&fRequestLock);
	bool wanted = fBrightnessRequested || fPowerRequested || fResend;
	float level = fRequestedLevel;
	bool power = fRequestedPower;
	fBrightnessRequested = fPowerRequested = false;
	bool resend = fResend;
	fResend = false;
	release_spinlock(&fRequestLock);
	restore_interrupts(state);

	if (!wanted)
		return B_OK;
	// nothing was ever asked for: the firmware keeps the boot loader's level
	if (level < 0 && power && !fApplied)
		return B_OK;

	uint32 nits = level < 0
		? (fNits != 0 ? fNits : fMaximumNits / 4)
		: dcp_level_to_nits(level, fMaximumNits);
	if (fApplied && !resend && nits == fAppliedNits && power == fAppliedPower)
		return B_OK;

	status_t status = _SwapBacklight(nits, power);
	if (status == B_OK) {
		fApplied = true;
		fAppliedNits = nits;
		fAppliedPower = power;
	}
	return status;
}


void
AppleDCP::_Run()
{
	MutexLocker locker(fLock);
	status_t status = _Start();
	if (status != B_OK) {
		TRACE_ALWAYS("not started: %s\n", strerror(status));
		fFailed = true;
		_Stop();
		return;
	}
	fStarted = true;
	TRACE_ALWAYS("ready: the backlight follows the panel device\n");

	while (!fQuit && !fFailed) {
		locker.Unlock();
		if (fMessageCount == 0)
			fRTKit.WaitForMessage(1000000);
		locker.Lock();
		if (fQuit || fShutDown)
			break;
		if (_Pump(0) != B_OK) {
			if (fRTKit.HasCrashed()) {
				TRACE_ALWAYS("the coprocessor has crashed\n");
				fFailed = true;
			}
			continue;
		}
		_ApplyPipeRequest();
		_ApplyRequests();
	}

	if (!fShutDown)
		_Stop();
}


void
AppleDCP::Shutdown()
{
	fQuit = true;
	fRTKit.Wake();
	// the thread lets the lock go at least once a second, or after a call
	// that timed out (10 s at most)
	if (mutex_lock_with_timeout(&fLock, B_RELATIVE_TIMEOUT, 12000000)
			!= B_OK) {
		TRACE_ALWAYS("shutdown: the coprocessor is busy; left as it is\n");
		return;
	}
	if (!fShutDown) {
		fShutDown = true;
		_Stop();
	}
	mutex_unlock(&fLock);
}


status_t
AppleDCP::SetBrightness(float level)
{
	if (fFailed)
		return B_DEV_NOT_READY;
	if (level < 0)
		level = 0;
	if (level > 1)
		level = 1;
	cpu_status state = disable_interrupts();
	acquire_spinlock(&fRequestLock);
	fRequestedLevel = level;
	fBrightnessRequested = true;
	release_spinlock(&fRequestLock);
	restore_interrupts(state);
	fRTKit.Wake();
	return B_OK;
}


status_t
AppleDCP::GetBrightness(float* _level)
{
	if (fFailed)
		return B_DEV_NOT_READY;
	float level = fRequestedLevel;
	if (level < 0) {
		// what the firmware says the boot loader set, else the middle
		level = fNits != 0 ? dcp_nits_to_level(fNits, fMaximumNits) : 0.5f;
	}
	*_level = level;
	return B_OK;
}


status_t
AppleDCP::SetPower(bool on)
{
	if (fFailed)
		return B_DEV_NOT_READY;
	cpu_status state = disable_interrupts();
	acquire_spinlock(&fRequestLock);
	fRequestedPower = on;
	fPowerRequested = true;
	release_spinlock(&fRequestLock);
	restore_interrupts(state);
	fRTKit.Wake();
	return B_OK;
}


uint32
AppleDCP::Flags() const
{
	if (fFailed)
		return 0;
	return PANEL_HAS_BRIGHTNESS | PANEL_HAS_POWER
		| (fStarted ? PANEL_READY : 0);
}


//	#pragma mark - the display pipe in a system sleep


/*!	The boot frame buffer as the display pipe knows it: its size from the
	"simple-framebuffer" node, its device address (display DART, stream 0)
	from the pipe's layer register as the boot loader left it, else from the
	"iommu-addresses" of the coprocessor's "framebuffer" memory region.
*/
void
AppleDCP::_FindFrameBuffer()
{
	int node = fdt_node_offset_by_compatible(gFDT, -1, "simple-framebuffer");
	if (node >= 0) {
		int length;
		const fdt32_t* value = (const fdt32_t*)fdt_getprop(gFDT, node, "width",
			&length);
		if (value != NULL && length == 4)
			fFrameBufferWidth = fdt32_to_cpu(*value);
		value = (const fdt32_t*)fdt_getprop(gFDT, node, "height", &length);
		if (value != NULL && length == 4)
			fFrameBufferHeight = fdt32_to_cpu(*value);
		value = (const fdt32_t*)fdt_getprop(gFDT, node, "stride", &length);
		if (value != NULL && length == 4)
			fFrameBufferStride = fdt32_to_cpu(*value);
	}

	phys_addr_t display;
	size_t displaySize;
	int displayIndex = fdt_stringlist_search(gFDT, fNode, "reg-names",
		"disp-0");
	void* mapped;
	if (displayIndex >= 0
		&& apple_fdt_node_reg(fNode, displayIndex, &display, &displaySize)
		&& displaySize >= kLayerRegistersOffset + kLayerRegistersSize) {
		fLayerArea = map_physical_memory("apple_dcp layers",
			display + kLayerRegistersOffset, kLayerRegistersSize,
			B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &mapped);
	}
	if (fLayerArea >= 0) {
		fLayerRegisters = (volatile uint32*)mapped;
		fFrameBufferDevice = fLayerRegisters[0x1018 / 4];
	}

	uint64 fromTree = 0;
	int length;
	const fdt32_t* phandle = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"phandle", &length);
	int index = fdt_stringlist_search(gFDT, fNode, "memory-region-names",
		"framebuffer");
	const fdt32_t* regions = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"memory-region", &length);
	if (phandle != NULL && index >= 0 && regions != NULL
		&& (index + 1) * 4 <= length) {
		int region = fdt_node_offset_by_phandle(gFDT,
			fdt32_to_cpu(regions[index]));
		const fdt32_t* entries = region >= 0 ? (const fdt32_t*)fdt_getprop(
			gFDT, region, "iommu-addresses", &length) : NULL;
		for (int i = 0; entries != NULL && (i + 5) * 4 <= length; i += 5) {
			if (entries[i] == *phandle) {
				fromTree = ((uint64)fdt32_to_cpu(entries[i + 1]) << 32)
					| fdt32_to_cpu(entries[i + 2]);
				break;
			}
		}
	}
	if (fFrameBufferDevice == 0)
		fFrameBufferDevice = fromTree;

	TRACE_ALWAYS("boot frame buffer: %" B_PRIu32 "x%" B_PRIu32 ", stride %"
		B_PRIu32 ", device address %#" B_PRIx64 " (layer register), %#"
		B_PRIx64 " (device tree)\n", fFrameBufferWidth, fFrameBufferHeight,
		fFrameBufferStride, fFrameBufferDevice, fromTree);
}


/*!	What the pipe's two layer address registers hold: the boot frame buffer's
	device address while it shows the boot frame buffer. Read only while the
	pipe is powered.
*/
void
AppleDCP::_ReadLayers(const char* when)
{
	if (fLayerRegisters == NULL || fPipeOff)
		return;
	TRACE_ALWAYS("layer registers %s: %#" B_PRIx32 " %#" B_PRIx32 "\n", when,
		fLayerRegisters[0x54 / 4], fLayerRegisters[0x1018 / 4]);
}


uint32
AppleDCP::_RequestedNits() const
{
	if (fApplied)
		return fAppliedNits;
	if (fRequestedLevel >= 0)
		return dcp_level_to_nits(fRequestedLevel, fMaximumNits);
	return fNits != 0 ? fNits : fMaximumNits / 4;
}


/*!	Runs in the thread: what Suspend() or Resume() asked for. */
void
AppleDCP::_ApplyPipeRequest()
{
	int32 request = atomic_get(&fPipeRequest);
	if (request == kPipeNone)
		return;

	status_t status = B_OK;
	if (request == kPipeOff && !fPipeOff)
		status = _PipeOff();
	else if (request == kPipeOn && fPipeOff)
		status = _PipeOn();
	fPipeStatus = status;
	atomic_set(&fPipeRequest, kPipeNone);
}


status_t
AppleDCP::_WaitForPipe(int32 request)
{
	if (!fStarted || fFailed)
		return B_DEV_NOT_READY;

	fPipeStatus = B_BUSY;
	atomic_set(&fPipeRequest, request);
	fRTKit.Wake();
	// the power on waits up to 10 s for the firmware's set_power_state and
	// 8.5 s for the mode, as Linux does
	bigtime_t deadline = system_time() + 30000000;
	while (atomic_get(&fPipeRequest) != kPipeNone) {
		if (system_time() > deadline || fFailed) {
			TRACE_ALWAYS("the display pipe's power %s did not finish\n",
				request == kPipeOff ? "off" : "on");
			return fFailed ? B_DEV_NOT_READY : B_TIMED_OUT;
		}
		snooze(5000);
	}
	return fPipeStatus;
}


status_t
AppleDCP::Suspend()
{
	if (!fStarted || fFailed)
		return B_OK;

	// read at every sleep: the lab switches it without a restart. On by
	// default since the owner saw the picture come back, 2026-12-04 (2.9 W
	// asleep instead of 10.8 W); "sleep_power_off false" keeps the pipe on.
	void* settings = load_driver_settings(APPLE_DCP_SETTINGS);
	bool powerOff = get_driver_boolean_parameter(settings, "sleep_power_off",
		true, true);
	const char* format = get_driver_parameter(settings, "sleep_layer_format",
		"w30r", "w30r");
	fLayerFormat = strcmp(format, "l10r") == 0
		? DCP_FORMAT_L10R : DCP_FORMAT_W30R;
	unload_driver_settings(settings);
	if (!powerOff)
		return B_OK;

	return _WaitForPipe(kPipeOff);
}


status_t
AppleDCP::Resume()
{
	if (!fStarted || fFailed || !fPipeOff)
		return B_OK;
	return _WaitForPipe(kPipeOn);
}


//	#pragma mark - device


static status_t
panel_open(const char* name, uint32 flags, void** _cookie)
{
	*_cookie = NULL;
	return sDCP != NULL ? B_OK : B_NO_INIT;
}


static status_t
panel_close(void* cookie)
{
	return B_OK;
}


static status_t
panel_free(void* cookie)
{
	return B_OK;
}


static status_t
panel_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
panel_write(void* cookie, off_t position, const void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
panel_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	if (sDCP == NULL)
		return B_NO_INIT;

	switch (op) {
		case PANEL_GET_INFO:
		{
			panel_info info = {};
			info.version = PANEL_CONTROL_VERSION;
			info.flags = sDCP->Flags();
			info.maximum_nits = sDCP->MaximumNits();
			info.nits = sDCP->CurrentNits();
			strlcpy(info.name, "Apple built-in panel (DCP)", sizeof(info.name));
			if (length < sizeof(info))
				return B_BAD_VALUE;
			return user_memcpy(buffer, &info, sizeof(info));
		}

		case PANEL_GET_BRIGHTNESS:
		{
			float level;
			status_t status = sDCP->GetBrightness(&level);
			if (status != B_OK)
				return status;
			if (length < sizeof(level))
				return B_BAD_VALUE;
			return user_memcpy(buffer, &level, sizeof(level));
		}

		case PANEL_SET_BRIGHTNESS:
		{
			float level;
			if (length < sizeof(level)
				|| user_memcpy(&level, buffer, sizeof(level)) != B_OK) {
				return B_BAD_VALUE;
			}
			return sDCP->SetBrightness(level);
		}

		case PANEL_GET_POWER:
		{
			uint32 on = sDCP->Power() ? 1 : 0;
			if (length < sizeof(on))
				return B_BAD_VALUE;
			return user_memcpy(buffer, &on, sizeof(on));
		}

		case PANEL_SET_POWER:
		{
			uint32 on;
			if (length < sizeof(on)
				|| user_memcpy(&on, buffer, sizeof(on)) != B_OK) {
				return B_BAD_VALUE;
			}
			return sDCP->SetPower(on != 0);
		}
	}
	return B_DEV_INVALID_IOCTL;
}


static device_hooks sDeviceHooks = {
	panel_open,
	panel_close,
	panel_free,
	panel_control,
	panel_read,
	panel_write,
};


static status_t
dcp_power_hook(void* cookie, bool resume, int32 state)
{
	if (sDCP == NULL)
		return B_OK;
	return resume ? sDCP->Resume() : sDCP->Suspend();
}


static void
dcp_shutdown_hook(bool reboot, void* cookie)
{
	if (sDCP != NULL)
		sDCP->Shutdown();
}


/*!	The node of the built-in panel's coprocessor, if its firmware is the one
	the tables are for.
*/
static int
find_node()
{
	if (gFDT == NULL)
		return -1;
	int node = -1;
	while ((node = fdt_node_offset_by_compatible(gFDT, node, "apple,dcp"))
			>= 0) {
		const char* status = (const char*)fdt_getprop(gFDT, node, "status",
			NULL);
		if (status != NULL && strcmp(status, "okay") != 0)
			continue;
		if (fdt_subnode_offset(gFDT, node, "panel") < 0)
			continue;
		int length;
		const fdt32_t* compat = (const fdt32_t*)fdt_getprop(gFDT, node,
			"apple,firmware-compat", &length);
		if (compat == NULL || length != 12)
			continue;
		uint32 version = (fdt32_to_cpu(compat[0]) << 16)
			| (fdt32_to_cpu(compat[1]) << 8) | fdt32_to_cpu(compat[2]);
		if (version != DCP_FIRMWARE_13_5) {
			dprintf("apple_dcp: firmware %" B_PRIu32 ".%" B_PRIu32 ".%" B_PRIu32
				" is not one this driver knows (13.5.0)\n",
				fdt32_to_cpu(compat[0]), fdt32_to_cpu(compat[1]),
				fdt32_to_cpu(compat[2]));
			continue;
		}
		return node;
	}
	return -1;
}


status_t
init_hardware()
{
	return find_node() >= 0 ? B_OK : B_DEVICE_NOT_FOUND;
}


status_t
init_driver()
{
	int node = find_node();
	if (node < 0)
		return B_DEVICE_NOT_FOUND;

	// On by default since the owner watched the panel follow brightness
	// changes, the backlight going off and on, the Screen preferences'
	// slider and the keyboard's brightness keys (2026-12-04).
	void* settings = load_driver_settings(APPLE_DCP_SETTINGS);
	bool enabled = get_driver_boolean_parameter(settings, "enable", true,
		true);
	unload_driver_settings(settings);
	if (!enabled) {
		dprintf("apple_dcp: off (\"enable false\" in its settings)\n");
		return B_DEVICE_NOT_FOUND;
	}

	sDCP = new(std::nothrow) AppleDCP(node);
	if (sDCP == NULL)
		return B_NO_MEMORY;
	status_t status = sDCP->Init();
	if (status != B_OK) {
		delete sDCP;
		sDCP = NULL;
		return status;
	}
	register_shutdown_hook(dcp_shutdown_hook, NULL);
	device_manager_add_power_hook(dcp_power_hook, NULL, "apple_dcp");
	return B_OK;
}


void
uninit_driver()
{
	if (sDCP == NULL)
		return;
	unregister_shutdown_hook(dcp_shutdown_hook, NULL);
	device_manager_remove_power_hook(dcp_power_hook, NULL);
	sDCP->Uninit();
	// The memory the coprocessor was given stays (the destructor frees
	// none of it); the DARTs' and the mailbox's interrupt handlers go.
	delete sDCP;
	sDCP = NULL;
}


const char**
publish_devices()
{
	return sDeviceNames;
}


device_hooks*
find_device(const char* name)
{
	return &sDeviceHooks;
}
