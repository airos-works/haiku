/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The always-on processor (AOP) of Apple Silicon Macs (M1 generation): a
 * coprocessor whose RTKit firmware Apple's boot loader has loaded. This
 * driver starts it once and serves two of its services over AFK/EPIC
 * (apple_afk.cpp):
 *
 * - the built-in microphones, which are wired to it: the audio service sets
 *   up the PDM microphones and their decimation filters and switches the
 *   "high power audio input" on; the samples (three channels, 48 kHz, 32 bit
 *   floats) arrive through the AOP's own audio DMA controller
 *   (aop_capture.cpp). The driver apple_aop_audio publishes them as
 *   /dev/audio/hmulti/apple_aop/0.
 * - the ambient light sensor (aop_als.cpp), which apple_aop_als publishes
 *   as /dev/sensor/apple_als/0.
 *
 * A module (apple_aop_module.h), kept loaded: the coprocessor is started
 * once and shared by the services' drivers, which the device file system
 * may reload.
 *
 * References: Linux' drivers/soc/apple/aop.rs and sound/soc/apple/
 * aop_audio.rs ("GPL-2.0-only OR MIT", used under MIT; the filter tables
 * are theirs), m1n1's proxyclient/m1n1/fw/aop and experiments/aop_audio.py
 * (MIT). Never the speakers: nothing here touches the I2S controllers.
 *
 * On unless /boot/home/config/settings/kernel/drivers/apple_aop says
 * "enable false" (the AOP is left alone); "microphones false" and
 * "light_sensor false" leave one service out.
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

bool gAppleAOPTrace = false;

static AppleAOP* sAOP;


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
	fLightSensorNode(-1),
	fWantMicrophones(true),
	fWantLightSensor(true),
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
	fServiceCount(0),
	fLightSensor(NULL),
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
	memset(fServices, 0, sizeof(fServices));
	memset(fReportHooks, 0, sizeof(fReportHooks));
}


AppleAOP::~AppleAOP()
{
	// What the coprocessor was given (RTKit's buffers, the AFK buffers)
	// stays unless it let go of it.
	delete fLightSensor;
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

	// the services' nodes
	for (int child = fdt_first_subnode(gFDT, fNode); child >= 0;
			child = fdt_next_subnode(gFDT, child)) {
		const char* status = (const char*)fdt_getprop(gFDT, child, "status",
			NULL);
		if (status != NULL && strcmp(status, "okay") != 0)
			continue;
		if (fAudioNode < 0
			&& fdt_node_check_compatible(gFDT, child, "apple,aop-audio") == 0) {
			fAudioNode = child;
		}
		if (fLightSensorNode < 0
			&& fdt_node_check_compatible(gFDT, child, "apple,aop-als") == 0) {
			fLightSensorNode = child;
		}
	}

	INFO("AOP %#" B_PRIxPHYSADDR " (coprocessor %#" B_PRIxPHYSADDR
		"), mailbox %#" B_PRIxPHYSADDR " (vector %" B_PRIu32 "), DART stream %"
		B_PRIu32 "; services in the device tree:%s%s\n", fNub, fCoprocessor,
		fMailbox, fMailboxVector, fStream, fAudioNode >= 0 ? " audio" : "",
		fLightSensorNode >= 0 ? " light sensor" : "");
	if (fMailboxVector == 0)
		return B_BAD_DATA;
	return B_OK;
}


/*!	The audio service's node, and its DMA controller's channel. */
status_t
AppleAOP::_FindAudioDevices()
{
	if (fAudioNode < 0) {
		INFO("no audio node below the AOP\n");
		return B_DEVICE_NOT_FOUND;
	}
	int length;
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

	INFO("microphones of \"%s %s\": DMA channel %" B_PRIu32 " (stream %"
		B_PRIu32 "), interrupt output %" B_PRIu32 " (AIC %" B_PRIu32 ")%s\n",
		kind != NULL ? kind : "?", chassis != NULL ? chassis : "?",
		fCapture.channel, fCapture.dart_stream, fCapture.interrupt_index,
		fCapture.interrupt,
		fdt_getprop(gFDT, fAudioNode, "apple,no-beamforming", NULL) != NULL
			? ", no beam forming" : "");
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
	if (aop->_FindService(name) != NULL)
		return;
	if (aop->fServiceCount >= AOP_MAX_SERVICES) {
		INFO("service \"%s\": no room\n", name);
		return;
	}
	aop_service& service = aop->fServices[aop->fServiceCount];
	strlcpy(service.name, name, sizeof(service.name));
	service.endpoint = endpoint;
	service.channel = channel;
	aop->fServiceCount++;
}


const aop_service*
AppleAOP::_FindService(const char* name) const
{
	for (int32 i = 0; i < fServiceCount; i++) {
		if (strcmp(fServices[i].name, name) == 0)
			return &fServices[i];
	}
	return NULL;
}


void
AppleAOP::_ReportReceived(void* cookie, uint32 endpoint, uint32 channel,
	uint16 subtype, const uint8* data, size_t length)
{
	AppleAOP* aop = (AppleAOP*)cookie;
	if (subtype == EPIC_SUBTYPE_FAKEHID_REPORT) {
		for (size_t i = 0; i < B_COUNT_OF(aop->fReportHooks); i++) {
			ReportHook& hook = aop->fReportHooks[i];
			if (hook.hook != NULL && hook.endpoint == endpoint
				&& hook.channel == channel) {
				hook.hook(hook.cookie, data, length);
				return;
			}
		}
	}
	// (voice trigger events and the like: none is asked for)
	TRACE("report %#x on endpoint %#" B_PRIx32 ", channel %" B_PRIu32 ", %"
		B_PRIuSIZE " bytes\n", subtype, endpoint, channel, length);
}


void
AppleAOP::SetReportHook(const aop_service& service, aop_report_hook hook,
	void* cookie)
{
	MutexLocker locker(fLock);
	ReportHook* unused = NULL;
	for (size_t i = 0; i < B_COUNT_OF(fReportHooks); i++) {
		ReportHook& entry = fReportHooks[i];
		if (entry.hook != NULL && entry.endpoint == service.endpoint
			&& entry.channel == service.channel) {
			// replaced, or (NULL) given up
			entry.hook = hook;
			entry.cookie = cookie;
			return;
		}
		if (entry.hook == NULL && unused == NULL)
			unused = &entry;
	}
	if (hook == NULL)
		return;
	if (unused == NULL) {
		INFO("no room for the reports of \"%s\"\n", service.name);
		return;
	}
	unused->endpoint = service.endpoint;
	unused->channel = service.channel;
	unused->cookie = cookie;
	unused->hook = hook;
}


/*!	fLock is held. Reads the mailbox itself until the reply came. */
status_t
AppleAOP::_Call(const aop_service& service, uint16 subtype, const void* data,
	size_t length, uint32* _retcode, void* output, size_t* _outputLength,
	bigtime_t timeout, const char* what)
{
	if (!fRTKitAwake || fFailed || fShutDown)
		return B_DEV_NOT_READY;
	if (service.endpoint < AFK_FIRST_ENDPOINT
		|| service.endpoint >= AFK_FIRST_ENDPOINT + AFK_ENDPOINT_COUNT) {
		return B_BAD_VALUE;
	}
	AppleAFKEndpoint& endpoint
		= fEndpoints[service.endpoint - AFK_FIRST_ENDPOINT];

	int32 tag;
	status_t status = endpoint.Call(service.channel, subtype, data, length,
		&tag);
	if (status != B_OK) {
		INFO("%s: not sent: %s\n", what, strerror(status));
		return status;
	}

	bigtime_t start = system_time();
	uint32 retcode;
	while (!endpoint.CallDone(tag, &retcode, output, _outputLength)) {
		if (system_time() - start > timeout) {
			endpoint.CancelCall(tag);
			INFO("%s: no answer within %" B_PRId64 " ms\n", what,
				timeout / 1000);
			return B_TIMED_OUT;
		}
		_WaitForMessages(2000);
		status = _Pump();
		if (status != B_OK) {
			INFO("%s: %s\n", what, strerror(status));
			return status;
		}
	}
	TRACE("%s: %#" B_PRIx32 " after %" B_PRId64 " us\n", what, retcode,
		system_time() - start);
	*_retcode = retcode;
	return B_OK;
}


status_t
AppleAOP::Call(const aop_service& service, uint16 subtype, const void* data,
	size_t length, uint32* _retcode, void* output, size_t* _outputLength,
	bigtime_t timeout)
{
	MutexLocker locker(fLock);
	char what[48];
	snprintf(what, sizeof(what), "%s call %#x", service.name, subtype);
	return _Call(service, subtype, data, length, _retcode, output,
		_outputLength, timeout, what);
}


/*!	Until the services that are wanted have announced themselves (they do
	once every endpoint is started). fLock is held.
*/
bool
AppleAOP::_WaitForServices(bool audio, bool als)
{
	bigtime_t deadline = system_time() + SERVICE_TIMEOUT;
	while (true) {
		if (_Pump() != B_OK)
			return false;
		bool missing = (audio && fAudioEndpoint < 0)
			|| (als && _FindService("als") == NULL);
		if (!missing)
			return true;
		if (system_time() > deadline)
			return false;
		_WaitForMessages(10000);
	}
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

	bool microphones = fWantMicrophones;
	if (microphones && _FindAudioDevices() != B_OK) {
		INFO("the microphones are left out\n");
		microphones = false;
	}
	bool lightSensor = fWantLightSensor && fLightSensorNode >= 0;
	if (!microphones && !lightSensor) {
		INFO("no service to serve\n");
		return B_DEVICE_NOT_FOUND;
	}

	// Nothing else uses this DART: reset, and translating for the
	// coprocessor and its DMA controller (as Linux has it).
	status = fDart.Init(fDartNode);
	if (status == B_OK)
		status = fDart.AttachStream(fStream);
	if (status == B_OK && microphones)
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

	// until the services have announced themselves
	if (!_WaitForServices(microphones, lightSensor)) {
		if (fRTKit.HasCrashed())
			return B_ERROR;
		INFO("not every service announced itself within %d s (%" B_PRIu32
			" endpoints started)\n", SERVICE_TIMEOUT / 1000000, started);
	}
	// what the other endpoints still have to say about their rings
	_Pump();

	uint32 running = 0;
	for (uint32 i = 0; i < AFK_ENDPOINT_COUNT; i++)
		running += fEndpoints[i].Running() ? 1 : 0;
	char services[128];
	size_t used = 0;
	services[0] = '\0';
	for (int32 i = 0; i < fServiceCount && used < sizeof(services); i++) {
		used += snprintf(services + used, sizeof(services) - used,
			"%s%s (%#" B_PRIx32 ")", i > 0 ? ", " : "", fServices[i].name,
			fServices[i].endpoint);
	}
	INFO("%" B_PRIu32 " AFK endpoints started, %" B_PRIu32 " running; "
		"services: %s (%" B_PRId64 " ms)\n", started, running,
		fServiceCount > 0 ? services : "none", (system_time() - start) / 1000);

	if (microphones && fAudioEndpoint < 0) {
		INFO("no audio service: no microphones\n");
		microphones = false;
	}
	if (microphones) {
		INFO("the audio service is on endpoint %#" B_PRIx32 ", channel %"
			B_PRIu32 "\n", fAudioEndpoint, fAudioChannel);
		status = _AudioSetup();
		if (status == B_OK) {
			status = _CaptureInit();
			if (status != B_OK)
				INFO("the DMA controller: %s\n", strerror(status));
		}
		if (status == B_OK)
			fAudioReady = true;
		else {
			INFO("no microphones: %s\n", strerror(status));
			_CaptureUninit();
		}
	}

	const aop_service* als = lightSensor ? _FindService("als") : NULL;
	if (lightSensor && als == NULL)
		INFO("no light sensor service\n");
	if (als != NULL) {
		AOPLightSensor* sensor = new(std::nothrow) AOPLightSensor(*this,
			*als);
		if (sensor == NULL)
			status = B_NO_MEMORY;
		else {
			// (its calls take the lock and read the mailbox themselves)
			mutex_unlock(&fLock);
			status = sensor->Init();
			mutex_lock(&fLock);
		}
		if (status == B_OK)
			fLightSensor = sensor;
		else {
			INFO("no light sensor: %s\n", strerror(status));
			if (sensor != NULL)
				sensor->Uninit();
			delete sensor;
		}
	}

	if (!fAudioReady && fLightSensor == NULL)
		return B_DEVICE_NOT_FOUND;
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
	INFO("ready:%s%s\n", fAudioReady ? " microphones" : "",
		fLightSensor != NULL ? " light sensor" : "");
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
	fWantMicrophones = get_driver_boolean_parameter(settings, "microphones",
		true, true);
	fWantLightSensor = get_driver_boolean_parameter(settings, "light_sensor",
		true, true);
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
	if (fLightSensor != NULL)
		fLightSensor->Uninit();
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


//	#pragma mark - module


static void
aop_shutdown_hook(bool reboot, void* cookie)
{
	if (sAOP != NULL)
		sAOP->Shutdown();
}


/*!	The AOP of an M1 (t8103): the boot arguments written here are that
	SoC's.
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


static bool
aop_has_microphones()
{
	return sAOP != NULL && sAOP->HasMicrophones();
}


static void
aop_microphones_opened()
{
	if (sAOP != NULL)
		sAOP->Opened();
}


static void
aop_microphones_closed()
{
	if (sAOP != NULL)
		sAOP->Closed();
}


static status_t
aop_microphones_control(uint32 op, void* buffer, size_t length)
{
	if (!aop_has_microphones())
		return B_NO_INIT;
	return sAOP->Control(op, buffer, length);
}


static bool
aop_has_light_sensor()
{
	return sAOP != NULL && sAOP->LightSensor() != NULL;
}


static status_t
aop_light_sensor_open()
{
	if (!aop_has_light_sensor())
		return B_NO_INIT;
	return sAOP->LightSensor()->Open();
}


static void
aop_light_sensor_close()
{
	if (aop_has_light_sensor())
		sAOP->LightSensor()->Close();
}


static status_t
aop_light_sensor_read(off_t position, void* buffer, size_t* _length)
{
	if (!aop_has_light_sensor()) {
		*_length = 0;
		return B_NO_INIT;
	}
	return sAOP->LightSensor()->Read(position, buffer, _length);
}


static status_t
aop_light_sensor_control(uint32 op, void* buffer, size_t length)
{
	if (!aop_has_light_sensor())
		return B_NO_INIT;
	return sAOP->LightSensor()->Control(op, buffer, length);
}


/*!	The coprocessor is started when the module is first asked for, once:
	whatever comes of it stays (B_KEEP_LOADED), so that the drivers of its
	services can be reloaded without a second start.
*/
static status_t
aop_init()
{
	int node = find_node();
	if (node < 0)
		return B_NOT_SUPPORTED;

	void* settings = load_driver_settings(APPLE_AOP_SETTINGS);
	bool enabled = get_driver_boolean_parameter(settings, "enable", true,
		true);
	unload_driver_settings(settings);
	if (!enabled) {
		dprintf("apple_aop: off (\"enable false\" in its settings)\n");
		return B_OK;
	}

	AppleAOP* aop = new(std::nothrow) AppleAOP(node);
	if (aop == NULL)
		return B_NO_MEMORY;
	status_t status = aop->Init();
	if (status != B_OK) {
		// not tried again before the next start
		aop->Uninit();
		delete aop;
		return B_OK;
	}
	sAOP = aop;
	register_shutdown_hook(aop_shutdown_hook, NULL);
	return B_OK;
}


static void
aop_uninit()
{
	if (sAOP == NULL)
		return;
	unregister_shutdown_hook(aop_shutdown_hook, NULL);
	sAOP->Uninit();
	delete sAOP;
	sAOP = NULL;
}


static status_t
aop_std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
			return aop_init();
		case B_MODULE_UNINIT:
			aop_uninit();
			return B_OK;
		default:
			return B_ERROR;
	}
}


static apple_aop_module_info sAppleAOPModule = {
	{
		APPLE_AOP_MODULE_NAME,
		// The coprocessor is started once: a quiesced AOP is not started
		// a second time.
		B_KEEP_LOADED,
		aop_std_ops
	},
	aop_has_microphones,
	aop_microphones_opened,
	aop_microphones_closed,
	aop_microphones_control,
	aop_has_light_sensor,
	aop_light_sensor_open,
	aop_light_sensor_close,
	aop_light_sensor_read,
	aop_light_sensor_control
};


module_info* modules[] = {
	(module_info*)&sAppleAOPModule,
	NULL
};
