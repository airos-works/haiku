/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The built-in microphones of Apple Silicon Macs (M1 generation), which are
 * wired to the always-on processor (AOP): a coprocessor whose RTKit
 * firmware Apple's boot loader has loaded. The main CPU starts it, talks to
 * its audio service over AFK/EPIC (apple_afk.cpp), has it set up the PDM
 * microphones and their decimation filters, and switches the "high power
 * audio input" on. The samples (three channels, 48 kHz, 32 bit floats) then
 * arrive through the AOP's own audio DMA controller (aop_capture.cpp).
 *
 * References: Linux' drivers/soc/apple/aop.rs and sound/soc/apple/
 * aop_audio.rs ("GPL-2.0-only OR MIT", used under MIT; the filter tables
 * are theirs), m1n1's proxyclient/m1n1/fw/aop and experiments/aop_audio.py
 * (MIT). Never the speakers: nothing here touches the I2S controllers.
 *
 * Off unless /boot/home/config/settings/kernel/drivers/apple_aop says
 * "enable true". Publishes /dev/audio/hmulti/apple_aop/0.
 */


#include "apple_aop.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include <Drivers.h>
#include <driver_settings.h>
#include <shutdown_hooks.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_soc.h"


// the AOP's own register block ("nub"): where its boot arguments are
#define AOP_BOOTARGS_OFFSET		0x22c
#define AOP_BOOTARGS_SIZE		0x230
#define AOP_BOOTARGS_MAX		0x1000

#define START_TIMEOUT			3000000
#define SERVICE_TIMEOUT			2000000

extern void* gFDT;

int32 api_version = B_CUR_DRIVER_API_VERSION;
bool gAppleAOPTrace = false;

static AppleAOP* sAOP;
static const char* sDeviceNames[] = { APPLE_AOP_DEVICE_NAME, NULL };


static inline uint32
fourcc(const char* code)
{
	return ((uint32)(uint8)code[0] << 24) | ((uint32)(uint8)code[1] << 16)
		| ((uint32)(uint8)code[2] << 8) | (uint8)code[3];
}


static void
fourcc_string(uint32 code, char* string)
{
	for (int i = 0; i < 4; i++) {
		char c = (char)(code >> (24 - 8 * i));
		string[i] = c >= 0x20 && c < 0x7f ? c : '?';
	}
	string[4] = '\0';
}


//	#pragma mark - AOPMemory


AOPMemory::AOPMemory(AppleDart& dart, uint32 stream)
	:
	fDart(dart),
	fStream(stream)
{
	memset(fMappings, 0, sizeof(fMappings));
}


status_t
AOPMemory::Map(phys_addr_t address, size_t size, uint64* _deviceAddress)
{
	size = ROUNDUP(size, APPLE_DART_PAGE_SIZE);
	status_t status = fDart.Map(fStream, address, size, _deviceAddress);
	if (status != B_OK)
		return status;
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
AOPMemory::Unmap(phys_addr_t address, size_t size)
{
	for (size_t i = 0; i < B_COUNT_OF(fMappings); i++) {
		if (fMappings[i].size != 0 && fMappings[i].address == address) {
			fDart.Unmap(fStream, fMappings[i].device_address,
				fMappings[i].size);
			fMappings[i].size = 0;
			return;
		}
	}
}


status_t
AOPMemory::Lookup(uint64 deviceAddress, size_t size, phys_addr_t* _address)
{
	return fDart.Translate(fStream, deviceAddress, _address);
}


//	#pragma mark - AppleAOP


AppleAOP::AppleAOP(int node)
	:
	fNode(node),
	fAudioNode(-1),
	fDartNode(-1),
	fNub(0),
	fNubSize(0),
	fCoprocessor(0),
	fMailbox(0),
	fMailboxVector(0),
	fStream(0),
	fThread(-1),
	fReadySem(-1),
	fQuit(false),
	fShutDown(false),
	fReady(false),
	fFailed(false),
	fWasRunning(false),
	fMemory(fDart, 0),
	fRTKit("apple_aop"),
	fRTKitAwake(false),
	fAudioEndpoint(-1),
	fAudioChannel(0),
	fAudioReady(false),
	fPowerCookie(1),
	fPowerState(0),
	fCapturing(false),
	fGain(GAIN_DEFAULT),
	fGainFactor(1.0f),
	fIdleStop(0),
	fOpenCount(0)
{
	mutex_init(&fLock, "apple_aop");
	mutex_init(&fStreamLock, "apple_aop stream");
	strlcpy(fFriendlyName, "Built-in microphones", sizeof(fFriendlyName));
	memset(&fCapture, 0, sizeof(fCapture));
	fCapture.node = -1;
	fCapture.registers_area = -1;
	fCapture.dma_area = -1;
	fCapture.client_area = -1;
	fCapture.completed_sem = -1;
	fCapture.vector = -1;
	B_INITIALIZE_SPINLOCK(&fCapture.lock);
}


AppleAOP::~AppleAOP()
{
	// What the coprocessor was given (RTKit's buffers, the AFK buffers)
	// stays unless it let go of it.
	if (fReadySem >= 0)
		delete_sem(fReadySem);
	mutex_destroy(&fLock);
	mutex_destroy(&fStreamLock);
}


static bool
read_phandle_cells(int node, const char* property, int& target,
	uint32& cell)
{
	int length;
	const fdt32_t* cells = (const fdt32_t*)fdt_getprop(gFDT, node, property,
		&length);
	if (cells == NULL || length < 8)
		return false;
	target = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(cells[0]));
	cell = fdt32_to_cpu(cells[1]);
	return target >= 0;
}


/*!	Everything that is read from the device tree. */
status_t
AppleAOP::_FindDevices()
{
	size_t size;
	if (!apple_fdt_node_reg(fNode, 0, &fNub, &fNubSize)
		|| !apple_fdt_node_reg(fNode, 1, &fCoprocessor, &size)) {
		return B_BAD_DATA;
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

	// the coprocessor's stream of its DART
	if (!read_phandle_cells(fNode, "iommus", fDartNode, fStream))
		return B_BAD_DATA;

	// the audio service's node, and its DMA controller's channel
	for (int child = fdt_first_subnode(gFDT, fNode); child >= 0;
			child = fdt_next_subnode(gFDT, child)) {
		if (fdt_node_check_compatible(gFDT, child, "apple,aop-audio") == 0) {
			fAudioNode = child;
			break;
		}
	}
	if (fAudioNode < 0) {
		INFO("no audio node below the AOP\n");
		return B_DEVICE_NOT_FOUND;
	}
	if (!read_phandle_cells(fAudioNode, "dmas", fCapture.node,
			fCapture.channel)
		|| fdt_node_check_compatible(gFDT, fCapture.node, "apple,admac") != 0
		|| (fCapture.channel & 1) == 0) {
		INFO("the audio node's DMA channel is not a receiving one of an "
			"ADMAC\n");
		return B_BAD_DATA;
	}
	int admacDart;
	if (!read_phandle_cells(fCapture.node, "iommus", admacDart,
			fCapture.dart_stream)
		|| admacDart != fDartNode) {
		INFO("the DMA controller is not behind the AOP's DART\n");
		return B_BAD_DATA;
	}

	// "interrupts-extended": one entry per output of the controller, an
	// empty one (phandle 0) for an output that is not wired; the first
	// wired one is used, as Linux does
	const fdt32_t* cells = (const fdt32_t*)fdt_getprop(gFDT, fCapture.node,
		"interrupts-extended", &length);
	int count = cells != NULL ? length / 4 : 0;
	bool found = false;
	for (int i = 0, output = 0; i < count && !found; output++) {
		uint32 phandle = fdt32_to_cpu(cells[i]);
		if (phandle == 0) {
			i++;
			continue;
		}
		int parent = fdt_node_offset_by_phandle(gFDT, phandle);
		const fdt32_t* cellCount = parent < 0 ? NULL : (const fdt32_t*)
			fdt_getprop(gFDT, parent, "#interrupt-cells", NULL);
		int specifier = cellCount != NULL ? fdt32_to_cpu(*cellCount) : 3;
		if (i + specifier >= count)
			break;
		if (specifier >= 2 && fdt32_to_cpu(cells[i + 1]) == 0) {
			fCapture.interrupt_index = output;
			fCapture.interrupt = fdt32_to_cpu(cells[i + 2]);
			found = true;
		}
		i += 1 + specifier;
	}
	if (!found) {
		INFO("the DMA controller has no interrupt\n");
		return B_BAD_DATA;
	}

	const char* kind = (const char*)fdt_getprop(gFDT, fAudioNode,
		"apple,machine-kind", NULL);
	const char* chassis = (const char*)fdt_getprop(gFDT, fAudioNode,
		"apple,chassis-name", NULL);

	INFO("AOP %#" B_PRIxPHYSADDR " (coprocessor %#" B_PRIxPHYSADDR
		"), mailbox %#" B_PRIxPHYSADDR " (vector %" B_PRIu32 "), DART stream %"
		B_PRIu32 "; microphones of \"%s %s\": DMA channel %" B_PRIu32
		" (stream %" B_PRIu32 "), interrupt output %" B_PRIu32 " (AIC %"
		B_PRIu32 ")%s\n", fNub, fCoprocessor, fMailbox, fMailboxVector,
		fStream, kind != NULL ? kind : "?", chassis != NULL ? chassis : "?",
		fCapture.channel, fCapture.dart_stream, fCapture.interrupt_index,
		fCapture.interrupt,
		fdt_getprop(gFDT, fAudioNode, "apple,no-beamforming", NULL) != NULL
			? ", no beam forming" : "");
	if (fMailboxVector == 0)
		return B_BAD_DATA;
	return B_OK;
}


/*!	The firmware reads its configuration from a list of keys in its own
	memory, which the boot loader wrote. Four of them are set as Linux sets
	them for this SoC, before the coprocessor's CPU runs.
*/
status_t
AppleAOP::_PatchBootArguments()
{
	void* mapped;
	area_id area = map_physical_memory("apple aop nub", fNub, fNubSize,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (area < 0)
		return area;
	volatile uint32* nub = (volatile uint32*)mapped;

	uint32 offset = nub[AOP_BOOTARGS_OFFSET / 4];
	uint32 size = nub[AOP_BOOTARGS_SIZE / 4];
	if ((offset & 3) != 0 || size == 0 || size > AOP_BOOTARGS_MAX
		|| offset + ROUNDUP(size, 4) > fNubSize) {
		INFO("boot arguments at %#" B_PRIx32 " (%" B_PRIu32 " bytes): not "
			"where they can be\n", offset, size);
		delete_area(area);
		return B_BAD_DATA;
	}

	uint32 words = ROUNDUP(size, 4) / 4;
	uint32 blob[AOP_BOOTARGS_MAX / 4];
	for (uint32 i = 0; i < words; i++)
		blob[i] = nub[offset / 4 + i];
	uint8* bytes = (uint8*)blob;

	static const struct {
		const char*	key;
		uint64		value;
	} kPatches[] = {
		// t8103, as Linux' aop.rs has it
		{ "EC0p", 0x20000 },
		{ "nCal", 0 },
		{ "alig", 128 },
		{ "AOPt", 1 },
	};

	char line[256];
	size_t used = 0;
	uint32 patched = 0;
	for (uint32 position = 0; position + 8 <= size;) {
		uint32 key;
		uint32 length;
		memcpy(&key, bytes + position, 4);
		memcpy(&length, bytes + position + 4, 4);
		position += 8;
		if (length > size - position)
			break;
		char name[5];
		fourcc_string(key, name);
		uint64 old = 0;
		if (length <= 8)
			memcpy(&old, bytes + position, length);
		for (size_t i = 0; i < B_COUNT_OF(kPatches); i++) {
			if (key != fourcc(kPatches[i].key) || length > 8)
				continue;
			uint64 value = kPatches[i].value;
			memcpy(bytes + position, &value, length);
			patched++;
			INFO("boot argument %s: %#" B_PRIx64 " -> %#" B_PRIx64 "\n",
				name, old, value);
		}
		if (gAppleAOPTrace && used < sizeof(line) - 24) {
			used += snprintf(line + used, sizeof(line) - used, " %s(%" B_PRIu32
				")=%#" B_PRIx64, name, length, old);
		}
		position += length;
	}
	TRACE("boot arguments at %#" B_PRIx32 ", %" B_PRIu32 " bytes:%s\n", offset,
		size, used > 0 ? line : "");

	for (uint32 i = 0; i < words; i++)
		nub[offset / 4 + i] = blob[i];
	delete_area(area);
	return patched == B_COUNT_OF(kPatches) ? B_OK : B_NAME_NOT_FOUND;
}


void
AppleAOP::_ReceiveMessage(void* cookie, uint32 endpoint, uint64 message)
{
	AppleAOP* aop = (AppleAOP*)cookie;
	if (endpoint < AFK_FIRST_ENDPOINT
		|| endpoint >= AFK_FIRST_ENDPOINT + AFK_ENDPOINT_COUNT) {
		INFO("message %#" B_PRIx64 " for endpoint %" B_PRIu32 "\n", message,
			endpoint);
		return;
	}
	aop->fEndpoints[endpoint - AFK_FIRST_ENDPOINT].HandleMessage(message);
}


void
AppleAOP::_ServiceAnnounced(void* cookie, uint32 endpoint, uint32 channel,
	const char* name)
{
	AppleAOP* aop = (AppleAOP*)cookie;
	TRACE("service \"%s\" on endpoint %#" B_PRIx32 ", channel %" B_PRIu32 "\n",
		name, endpoint, channel);
	if (strcmp(name, "aop-audio") == 0) {
		aop->fAudioEndpoint = endpoint;
		aop->fAudioChannel = channel;
	}
}


void
AppleAOP::_ReportReceived(void* cookie, uint32 endpoint, uint32 channel,
	uint16 subtype, const uint8* data, size_t length)
{
	// (the light sensor's reports, voice trigger events and the like: none
	// is asked for)
	TRACE("report %#x on endpoint %#" B_PRIx32 ", channel %" B_PRIu32 ", %"
		B_PRIuSIZE " bytes\n", subtype, endpoint, channel, length);
}


status_t
AppleAOP::_Pump()
{
	return fRTKit.Poll();
}


status_t
AppleAOP::_WaitForMessages(bigtime_t timeout)
{
	return fRTKit.WaitForMessage(timeout);
}


status_t
AppleAOP::_Start()
{
	status_t status = _FindDevices();
	if (status != B_OK) {
		INFO("device tree not as expected: %s\n", strerror(status));
		return status;
	}

	// Nothing else uses this DART: reset, and translating for the
	// coprocessor and its DMA controller (as Linux has it).
	status = fDart.Init(fDartNode);
	if (status == B_OK)
		status = fDart.AttachStream(fStream);
	if (status == B_OK)
		status = fDart.AttachStream(fCapture.dart_stream);
	if (status != B_OK) {
		INFO("its DART: %s\n", strerror(status));
		return status;
	}

	status = fRTKit.Init(fCoprocessor, fMailbox, &fMemory);
	if (status != B_OK)
		return status;
	fRTKit.SetHandler(&_ReceiveMessage, this);
	for (uint32 i = 0; i < AFK_ENDPOINT_COUNT; i++) {
		fEndpoints[i].Init(&fRTKit, &fMemory, AFK_FIRST_ENDPOINT + i,
			"apple_aop");
		fEndpoints[i].SetHooks(&_ServiceAnnounced, &_ReportReceived, this);
		fEndpoints[i].SetTrace(gAppleAOPTrace);
	}

	fWasRunning = fRTKit.IsRunning();
	if (fWasRunning) {
		INFO("the coprocessor's CPU runs already: boot arguments left as "
			"they are\n");
	} else {
		status = _PatchBootArguments();
		if (status != B_OK) {
			INFO("boot arguments: %s\n", strerror(status));
			return status;
		}
	}

	status = fRTKit.EnableInterrupt(fMailboxVector);
	if (status != B_OK)
		INFO("no mailbox interrupt (%s): polled\n", strerror(status));

	bigtime_t start = system_time();
	status = fRTKit.Boot();
	if (status != B_OK) {
		INFO("RTKit did not start: %s\n", strerror(status));
		return status;
	}
	fRTKitAwake = true;
	INFO("RTKit up in %" B_PRId64 " ms\n", (system_time() - start) / 1000);

	// every AFK endpoint the firmware has, as Linux does: services that
	// are not served would wait for their rings
	uint32 started = 0;
	for (uint32 i = 0; i < AFK_ENDPOINT_COUNT; i++) {
		if (!fRTKit.HasEndpoint(AFK_FIRST_ENDPOINT + i))
			continue;
		status = fEndpoints[i].Start();
		if (status != B_OK) {
			INFO("endpoint %#" B_PRIx32 ": %s\n", AFK_FIRST_ENDPOINT + i,
				strerror(status));
			return status;
		}
		started++;
	}

	// until the audio service has announced itself
	bigtime_t deadline = system_time() + SERVICE_TIMEOUT;
	while (fAudioEndpoint < 0) {
		status = _Pump();
		if (status != B_OK)
			return status;
		if (fAudioEndpoint >= 0)
			break;
		if (system_time() > deadline) {
			INFO("no audio service announced within %d s (%" B_PRIu32
				" endpoints started)\n", SERVICE_TIMEOUT / 1000000, started);
			return B_TIMED_OUT;
		}
		_WaitForMessages(10000);
	}
	// what the other endpoints still have to say about their rings
	_Pump();

	uint32 running = 0;
	for (uint32 i = 0; i < AFK_ENDPOINT_COUNT; i++)
		running += fEndpoints[i].Running() ? 1 : 0;
	INFO("%" B_PRIu32 " AFK endpoints started, %" B_PRIu32 " running; the "
		"audio service is on endpoint %#" B_PRIx32 ", channel %" B_PRIu32
		" (%" B_PRId64 " ms)\n", started, running, fAudioEndpoint,
		fAudioChannel, (system_time() - start) / 1000);

	status = _AudioSetup();
	if (status != B_OK)
		return status;
	fAudioReady = true;

	status = _CaptureInit();
	if (status != B_OK) {
		INFO("the DMA controller: %s\n", strerror(status));
		return status;
	}
	return B_OK;
}


/*!	Lets the coprocessor go, as far as that can be done: the microphones
	off, every endpoint shut down, RTKit quiesced. Its memory is given back
	only where it said it no longer uses it.
*/
void
AppleAOP::_Stop()
{
	if (fRTKitAwake && !fRTKit.HasCrashed()) {
		for (uint32 i = 0; i < AFK_ENDPOINT_COUNT; i++) {
			if (fEndpoints[i].Running())
				fEndpoints[i].Stop();
		}
		bigtime_t deadline = system_time() + 500000;
		while (system_time() < deadline) {
			_Pump();
			bool all = true;
			for (uint32 i = 0; i < AFK_ENDPOINT_COUNT; i++) {
				if (fRTKit.HasEndpoint(AFK_FIRST_ENDPOINT + i)
					&& !fEndpoints[i].Stopped()) {
					all = false;
				}
			}
			if (all)
				break;
			_WaitForMessages(10000);
		}
		for (uint32 i = 0; i < AFK_ENDPOINT_COUNT; i++) {
			if (fEndpoints[i].Stopped())
				fEndpoints[i].FreeMemory();
		}
		status_t status = fRTKit.Quiesce();
		INFO("quiesced: %s\n", strerror(status));
	}
	fRTKitAwake = false;
	fRTKit.DisableInterrupt();
}


status_t
AppleAOP::_ThreadEntry(void* data)
{
	((AppleAOP*)data)->_Run();
	return B_OK;
}


void
AppleAOP::_Run()
{
	MutexLocker locker(fLock);
	status_t status = _Start();
	if (status != B_OK) {
		INFO("not started: %s\n", strerror(status));
		fFailed = true;
		_CaptureUninit();
		_Stop();
		release_sem(fReadySem);
		return;
	}
	fReady = true;
	INFO("ready: %s\n", APPLE_AOP_DEVICE_NAME);
	release_sem(fReadySem);

	// From here on: whatever the coprocessor says, read as it comes (its
	// log, reports of the other services, the replies a caller does not
	// read itself), and the microphones off after a while without a
	// client.
	while (!fQuit) {
		locker.Unlock();
		_WaitForMessages(500000);

		bigtime_t idle = atomic_get64(&fIdleStop);
		if (idle != 0 && system_time() > idle) {
			MutexLocker streamLocker(fStreamLock);
			if (fCapturing && system_time() > fIdleStop) {
				fIdleStop = 0;
				_StopMicrophones("no client for 2 s");
			}
		}

		locker.Lock();
		if (fQuit || fShutDown)
			break;
		if (_Pump() != B_OK && fRTKit.HasCrashed()) {
			INFO("the coprocessor has crashed\n");
			fFailed = true;
			break;
		}
	}
}


status_t
AppleAOP::Init()
{
	void* settings = load_driver_settings(APPLE_AOP_SETTINGS);
	gAppleAOPTrace = get_driver_boolean_parameter(settings, "trace", false,
		true);
	const char* gain = get_driver_parameter(settings, "gain", NULL, NULL);
	if (gain != NULL) {
		fGain = strtol(gain, NULL, 10);
		fGain = max_c(min_c(fGain, GAIN_MAX), GAIN_MIN);
	}
	unload_driver_settings(settings);
	fGainFactor = apple_aop_gain_factor(fGain);

	fReadySem = create_sem(0, "apple_aop ready");
	if (fReadySem < 0)
		return fReadySem;
	fThread = spawn_kernel_thread(&_ThreadEntry, "apple_aop",
		B_URGENT_DISPLAY_PRIORITY, this);
	if (fThread < 0)
		return fThread;
	resume_thread(fThread);

	// the device is published only if there is one
	status_t status = acquire_sem_etc(fReadySem, 1, B_RELATIVE_TIMEOUT,
		START_TIMEOUT + SERVICE_TIMEOUT + 4000000);
	if (status != B_OK) {
		INFO("not ready in time\n");
		return B_DEVICE_NOT_FOUND;
	}
	return fReady ? B_OK : B_DEVICE_NOT_FOUND;
}


void
AppleAOP::Uninit()
{
	{
		MutexLocker streamLocker(fStreamLock);
		if (fCapturing)
			_StopMicrophones("the driver goes");
		_CaptureFree();
	}
	fQuit = true;
	fRTKit.Wake();
	if (fThread >= 0) {
		status_t result;
		wait_for_thread(fThread, &result);
		fThread = -1;
	}
	MutexLocker locker(fLock);
	_CaptureUninit();
	if (!fShutDown)
		_Stop();
}


/*!	Restart, power off: the microphones and their DMA stopped, so that
	nothing writes to memory any more. The coprocessor itself is left
	running: the restart resets it, as under Linux.
*/
void
AppleAOP::Shutdown()
{
	if (mutex_lock_with_timeout(&fStreamLock, B_RELATIVE_TIMEOUT, 3000000)
			!= B_OK) {
		INFO("shutdown: the microphones are busy; left as they are\n");
		return;
	}
	if (fCapturing)
		_StopMicrophones("shutdown");
	fShutDown = true;
	mutex_unlock(&fStreamLock);
}


//	#pragma mark - device


static status_t
aop_open(const char* name, uint32 flags, void** _cookie)
{
	*_cookie = NULL;
	if (sAOP == NULL)
		return B_NO_INIT;
	sAOP->Opened();
	return B_OK;
}


static status_t
aop_close(void* cookie)
{
	if (sAOP != NULL)
		sAOP->Closed();
	return B_OK;
}


static status_t
aop_free(void* cookie)
{
	return B_OK;
}


static status_t
aop_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
aop_write(void* cookie, off_t position, const void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
aop_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	if (sAOP == NULL)
		return B_NO_INIT;
	return sAOP->Control(op, buffer, length);
}


static device_hooks sDeviceHooks = {
	aop_open,
	aop_close,
	aop_free,
	aop_control,
	aop_read,
	aop_write,
};


static void
aop_shutdown_hook(bool reboot, void* cookie)
{
	if (sAOP != NULL)
		sAOP->Shutdown();
}


/*!	The AOP of an M1 (t8103) with an audio service node: the boot arguments
	written here are that SoC's.
*/
static int
find_node()
{
	if (gFDT == NULL || !apple_soc_present())
		return -1;
	int node = -1;
	while ((node = fdt_node_offset_by_compatible(gFDT, node,
			"apple,t8103-aop")) >= 0) {
		const char* status = (const char*)fdt_getprop(gFDT, node, "status",
			NULL);
		if (status != NULL && strcmp(status, "okay") != 0)
			continue;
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

	void* settings = load_driver_settings(APPLE_AOP_SETTINGS);
	bool enabled = get_driver_boolean_parameter(settings, "enable", false,
		true);
	unload_driver_settings(settings);
	if (!enabled) {
		dprintf("apple_aop: off (\"enable true\" in its settings switches it "
			"on)\n");
		return B_DEVICE_NOT_FOUND;
	}

	AppleAOP* aop = new(std::nothrow) AppleAOP(node);
	if (aop == NULL)
		return B_NO_MEMORY;
	status_t status = aop->Init();
	if (status != B_OK) {
		aop->Uninit();
		delete aop;
		return status;
	}
	sAOP = aop;
	register_shutdown_hook(aop_shutdown_hook, NULL);
	return B_OK;
}


void
uninit_driver()
{
	if (sAOP == NULL)
		return;
	unregister_shutdown_hook(aop_shutdown_hook, NULL);
	sAOP->Uninit();
	delete sAOP;
	sAOP = NULL;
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
