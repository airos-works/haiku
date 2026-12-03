/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The IOMobileFramebuffer endpoint of the display coprocessor: a shared
 * memory with areas for our calls and for the firmware's callbacks, and
 * mailbox messages that say where a packet is. A call is answered by an
 * "ack" in the same context; while it is outstanding the firmware calls
 * back (and those callbacks may call again) until it is done.
 *
 * After m1n1 (proxyclient/m1n1/fw/dcp/dcpep.py, manager.py, ipc.py; MIT)
 * and Linux' drivers/gpu/drm/apple (iomfb.c, iomfb_template.c,
 * iomfb_v13_3.c; "GPL-2.0-only OR MIT", used under the MIT license,
 * Copyright 2021 Alyssa Rosenzweig, Copyright The Asahi Linux Contributors)
 * for what each callback is answered.
 */


#include "apple_dcp.h"

#include <stdio.h>
#include <string.h>

#include <KernelExport.h>
#include <real_time_clock.h>
#include <vm/vm.h>

#include "dcp_backlight.h"
#include "dcp_iomfb_13_5.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_dcp: " x)
#define TRACE(x...)			do { if (fTrace) dprintf("apple_dcp: " x); } \
								while (0)

#define IOMFB_ENDPOINT			0x37

// the endpoint's messages
#define MSG_TYPE(message)		((message) & 0xf)
#define MSG_SET_SHMEM			0
#define MSG_INITIALIZED			1
#define MSG_CALL				2
#define MSG_CONTEXT(message)	(((message) >> 8) & 0xf)
#define MSG_ACK					(1 << 6)
#define MSG_OFFSET(message)		(((message) >> 16) & 0xffff)
#define MSG_LENGTH(message)		((uint32)((message) >> 32))
#define SHMEM_FLAG				4

// contexts
#define CONTEXT_CB				0
#define CONTEXT_CMD				2
#define CONTEXT_ASYNC			3
#define CONTEXT_OOBCB			4
#define CONTEXT_OOBCMD			6
#define CONTEXT_OOBASYNC		7

// the areas of the shared memory
#define SHMEM_SIZE				0x100000
#define AREA_SIZE				0x8000
#define AREA_CALLS				0x00000
#define AREA_ASYNC				0x40000
#define AREA_OOBASYNC			0x48000
#define AREA_CB					0x60000
#define AREA_OOBCB				0x68000
#define PACKET_ALIGNMENT		0x40

#define MAX_CALL_DEPTH			8


static uint64
make_call_message(uint32 context, uint32 length, uint32 offset)
{
	return MSG_CALL | ((uint64)context << 8) | ((uint64)offset << 16)
		| ((uint64)length << 32);
}


/*!	Where the firmware's callback packets of a context are. */
static int32
callback_area(uint32 context)
{
	switch (context) {
		case CONTEXT_CB:
			return AREA_CB;
		case CONTEXT_ASYNC:
			return AREA_ASYNC;
		case CONTEXT_OOBASYNC:
			return AREA_OOBASYNC;
		case CONTEXT_OOBCB:
		case CONTEXT_OOBCMD:
			// m1n1 serves the out-of-band callbacks from here, whichever
			return AREA_OOBCB;
		default:
			return -1;
	}
}


void
AppleDCP::_ReceiveMessage(void* cookie, uint32 endpoint, uint64 message)
{
	AppleDCP* dcp = (AppleDCP*)cookie;
	if (endpoint != IOMFB_ENDPOINT) {
		TRACE_ALWAYS("message %#" B_PRIx64 " for endpoint %#" B_PRIx32
			" not handled\n", message, endpoint);
		return;
	}
	if (dcp->fMessageCount == B_COUNT_OF(dcp->fMessages)) {
		TRACE_ALWAYS("message queue full, %#" B_PRIx64 " lost\n", message);
		return;
	}
	uint32 index = (dcp->fMessageHead + dcp->fMessageCount)
		% B_COUNT_OF(dcp->fMessages);
	dcp->fMessages[index] = message;
	dcp->fMessageCount++;
}


/*!	Waits up to \a timeout for something from the coprocessor and handles
	all that came. Called with fLock held, from the DCP thread only; may be
	entered again from a callback's call.
*/
status_t
AppleDCP::_Pump(bigtime_t timeout)
{
	if (fMessageCount == 0)
		fRTKit.WaitForMessage(timeout);
	status_t status = fRTKit.Poll();
	if (status != B_OK) {
		if (fRTKit.HasCrashed())
			fFailed = true;
		return status;
	}
	while (fMessageCount > 0) {
		uint64 message = fMessages[fMessageHead];
		fMessageHead = (fMessageHead + 1) % B_COUNT_OF(fMessages);
		fMessageCount--;
		_HandleMessage(message);
	}
	return B_OK;
}


void
AppleDCP::_HandleMessage(uint64 message)
{
	switch (MSG_TYPE(message)) {
		case MSG_INITIALIZED:
			fInitialized = true;
			return;

		case MSG_CALL:
			break;

		default:
			// the firmware answers an unexpected set-up message with type 0
			TRACE_ALWAYS("message %#" B_PRIx64 " ignored\n", message);
			return;
	}

	uint32 context = MSG_CONTEXT(message);
	if ((message & MSG_ACK) != 0) {
		if (context != CONTEXT_CMD && context != CONTEXT_CB) {
			TRACE_ALWAYS("ack in context %" B_PRIu32 " ignored\n", context);
			return;
		}
		if (fCallDepth == 0) {
			TRACE_ALWAYS("ack without a call\n");
			return;
		}
		fCallDone[fCallDepth - 1] = true;
		return;
	}

	_HandleCallback(context, MSG_OFFSET(message), MSG_LENGTH(message));
}


void
AppleDCP::_HandleCallback(uint32 context, uint32 offset, uint32 length)
{
	int32 area = callback_area(context);
	if (area < 0 || length < sizeof(dcp_packet_header)
		|| offset + length > AREA_SIZE) {
		TRACE_ALWAYS("callback in context %" B_PRIu32 " at %#" B_PRIx32 ", %"
			B_PRIu32 " bytes: not understood\n", context, offset, length);
		return;
	}

	uint8* packet = fShared + area + offset;
	dcp_packet_header* header = (dcp_packet_header*)packet;
	char tag[5] = { header->tag[3], header->tag[2], header->tag[1],
		header->tag[0], '\0' };
	uint32 inputLength = header->in_length;
	uint32 outputLength = header->out_length;
	uint8* input = packet + sizeof(dcp_packet_header);
	uint8* output = input + inputLength;

	uint32 number = 1000;
	if (tag[0] == 'D' && tag[1] >= '0' && tag[1] <= '9' && tag[2] >= '0'
		&& tag[2] <= '9' && tag[3] >= '0' && tag[3] <= '9') {
		number = (tag[1] - '0') * 100 + (tag[2] - '0') * 10 + tag[3] - '0';
	}
	if (number >= 1000 || sizeof(dcp_packet_header) + inputLength
			+ outputLength > AREA_SIZE - offset) {
		TRACE_ALWAYS("callback %s with %" B_PRIu32 "/%" B_PRIu32 " bytes not "
			"understood: acknowledged\n", tag, inputLength, outputLength);
	} else {
		if (outputLength > 0)
			memset(output, 0, outputLength);
		fCallbackDepth++;
		bool known = _Callback(number, input, inputLength, output,
			outputLength);
		fCallbackDepth--;
		if (!fCallbackLogged[number] && (fTrace || !known)) {
			TRACE_ALWAYS("callback %s (%" B_PRIu32 "/%" B_PRIu32 " bytes, "
				"context %" B_PRIu32 ")%s\n", tag, inputLength, outputLength,
				context, known ? "" : ": unknown, answered with zeros");
			fCallbackLogged[number] = true;
		}
	}

	fRTKit.Send(IOMFB_ENDPOINT, make_call_message(context, 0, 0) | MSG_ACK);
}


status_t
AppleDCP::_Call(const char* tag, const void* input, uint32 inputLength,
	void* output, uint32 outputLength, bigtime_t timeout)
{
	if (fFailed)
		return B_DEV_NOT_READY;
	uint32 size = sizeof(dcp_packet_header) + inputLength + outputLength;
	uint32 offset = fTxOffset;
	if (fCallDepth >= MAX_CALL_DEPTH || offset + size > AREA_SIZE) {
		TRACE_ALWAYS("call %s: no room (depth %" B_PRIu32 ")\n", tag,
			fCallDepth);
		return B_NO_MEMORY;
	}

	uint8* packet = fShared + AREA_CALLS + offset;
	dcp_packet_header* header = (dcp_packet_header*)packet;
	header->tag[0] = tag[3];
	header->tag[1] = tag[2];
	header->tag[2] = tag[1];
	header->tag[3] = tag[0];
	header->in_length = inputLength;
	header->out_length = outputLength;
	if (inputLength > 0)
		memcpy(packet + sizeof(dcp_packet_header), input, inputLength);
	if (outputLength > 0) {
		memset(packet + sizeof(dcp_packet_header) + inputLength, 0,
			outputLength);
	}

	// a call made while serving a callback goes in the callback context
	uint32 context = fCallbackDepth > 0 ? CONTEXT_CB : CONTEXT_CMD;
	uint32 depth = fCallDepth++;
	fCallDone[depth] = false;
	fTxOffset = offset + ROUNDUP(size, PACKET_ALIGNMENT);

	bigtime_t start = system_time();
	status_t status = fRTKit.Send(IOMFB_ENDPOINT,
		make_call_message(context, size, offset));
	while (status == B_OK && !fCallDone[depth]) {
		bigtime_t left = start + timeout - system_time();
		if (left <= 0) {
			status = B_TIMED_OUT;
			break;
		}
		status = _Pump(min_c(left, 100000));
	}

	if (status == B_OK && outputLength > 0) {
		memcpy(output, packet + sizeof(dcp_packet_header) + inputLength,
			outputLength);
	}
	TRACE("call %s: %s after %" B_PRId64 " us\n", tag, strerror(status),
		system_time() - start);
	if (status != B_OK) {
		TRACE_ALWAYS("call %s failed: %s; the coprocessor is left alone from "
			"here on\n", tag, strerror(status));
		// what the firmware does with the call now is not known
		fFailed = true;
	}
	fCallDepth--;
	fTxOffset = offset;
	return status;
}


/*!	A call without input whose output is a 32 bit value (\a _result) or
	nothing (NULL). The firmware takes the lengths at their word: a call
	that has an output must be sent with room for it (A374 without its four
	bytes crashed the firmware).
*/
status_t
AppleDCP::_CallSimple(const char* tag, uint32* _result)
{
	uint32 result = 0;
	status_t status = _Call(tag, NULL, 0, _result != NULL ? &result : NULL,
		_result != NULL ? sizeof(result) : 0);
	if (_result != NULL)
		*_result = result;
	return status;
}


//	#pragma mark - callbacks


template<typename T> static inline bool
put(uint8* output, uint32 outputLength, const T& value)
{
	if (outputLength < sizeof(T))
		return false;
	memcpy(output, &value, sizeof(T));
	return true;
}


/*!	Answers the firmware's callback \a number ("D<number>"). The output is
	zeroed before. Returns whether the callback is known.
*/
bool
AppleDCP::_Callback(uint32 number, const uint8* input, uint32 inputLength,
	uint8* output, uint32 outputLength)
{
	const uint8 kTrue = 1;
	switch (number) {
		// the answer is "true"
		case 0:		// did_boot_signal
		case 1:		// did_power_on_signal
		case 108:	// create_provider_service
		case 109:	// create_product_service
		case 110:	// create_pmu_service
		case 111:	// create_iomfb_service
		case 112:	// create_backlight_service: there is a panel
		case 113:	// create_nvram_service
		case 413:	// sr_set_property_dict
		case 415:	// sr_set_property_bool
		case 552:	// set_property_dict
		case 561:	// set_property_dict
		case 563:	// set_property_int
		case 565:	// set_property_bool
		case 567:	// set_property_str
		case 582:	// create_default_fb_surface
			put(output, outputLength, kTrue);
			return true;

		// the answer is "false", zero or nothing
		case 2:		// will_power_off_signal
		case 6:		// set_frame_sync_props
		case 101:	// get_display_default_stride
		case 102:	// set_number_property
		case 103:	// trigger_user_cal_loader
		case 104:	// set_boolean_property
		case 107:	// remove_property
		case 115:	// set_tiling_state
		case 116:	// set_idle_caching_state_ap
		case 121:	// is_dark_boot
		case 122:	// is_waking_from_hibernate
		case 202:	// unmap_piodma: the buffers stay mapped
		case 208:	// update_backlight_factor_prop
		case 401:	// get_uint_prop: none known
		case 404:	// sr_set_uint_prop
		case 406:	// set_fx_prop
		case 574:	// power_up_dart: 0, done
		case 576:	// hot plug: the built-in panel stays
		case 577:	// powerstate_notify
		case 584:	// clear_default_surface
		case 588:	// resize_default_fb_surface_gated
		case 591:	// swap_complete_intent_gated
		case 592:	// abort_swap_ap_gated
		case 594:	// setSystemConsoleMode
		case 596:	// isDFBAllocated
		case 597:	// preserveContents
		case 598:	// find_swap_function_gated
			return true;

		case 3:		// rt_bandwidth_setup_ap
		{
			dcp_rt_bandwidth bandwidth = {};
			bandwidth.scratch_register = fScratchRegister;
			bandwidth.doorbell_register = fDoorbellRegister;
			bandwidth.doorbell_bit = 2;
				// 2 + the index of the coprocessor
			// "t8103-dcp crashes without setting this immediately during
			// modeset on 12.3 and 13.5 firmware" (Linux)
			bandwidth.padding[3] = 4;
			put(output, outputLength, bandwidth);
			return true;
		}

		case 100:	// match_pmu_service
		{
			uint32 result;
			_CallSimple(DCP_VI_SET_TEMPERATURE_HINT, &result);
			return true;
		}

		case 114:	// get_tiling_state
		{
			dcp_tiling_state_response response = {};
			response.result = 1;
			put(output, outputLength, response);
			return true;
		}

		case 120:	// start_hardware_boot
		{
			uint32 yes = 1;
			uint32 result;
			_CallSimple(DCP_SET_CREATE_DFB);
			_CallSimple(DCP_CREATE_DEFAULT_FB, &result);
			_CallSimple(DCP_SETUP_VIDEO_LIMITS);
			_Call(DCP_FLUSH_SUPPORTS_POWER, &yes, sizeof(yes), NULL, 0);
			_Call(DCP_LATE_INIT_SIGNAL, &yes, sizeof(yes), &result,
				sizeof(result));
			_CallSimple(DCP_SET_DISPLAY_REFRESH_PROPS, &result);
			put(output, outputLength, kTrue);
			return true;
		}

		case 124:	// read_edt_data
		{
			dcp_read_edt_data_response response = {};
			if (inputLength >= sizeof(dcp_read_edt_data_request)) {
				response.value[0]
					= ((const dcp_read_edt_data_request*)input)->value[0];
			}
			put(output, outputLength, response);
			return true;
		}

		case 126:	// the mode list in chunks: taken and not read
		case 127:
		case 128:
			put(output, outputLength, kTrue);
			return true;

		case 129:	// allocate_bandwidth
		{
			dcp_allocate_bandwidth_response response = {};
			if (inputLength >= 16) {
				const dcp_allocate_bandwidth_request* request
					= (const dcp_allocate_bandwidth_request*)input;
				response.unknown1 = request->unknown1;
				response.unknown2 = request->unknown2;
			}
			response.result = 1;
			put(output, outputLength, response);
			return true;
		}

		case 201:	// map_piodma: a D451 buffer for the second reader
		{
			dcp_map_buffer_response response = {};
			response.result = B_BAD_VALUE;
			if (inputLength >= sizeof(dcp_map_buffer_request)) {
				uint64 id = ((const dcp_map_buffer_request*)input)->buffer;
				if (id < B_COUNT_OF(fDescriptors) && fDescriptors[id].used
					&& fDescriptors[id].area >= 0) {
					MemoryDescriptor& descriptor = fDescriptors[id];
					status_t status = B_OK;
					if (!descriptor.piodma) {
						status = fDisplayDart.MapAt(fPiodmaStream,
							descriptor.device_address,
							descriptor.physical_address,
							ROUNDUP(descriptor.size, APPLE_DART_PAGE_SIZE));
						descriptor.piodma = status == B_OK;
					}
					if (status == B_OK) {
						response.device_address = descriptor.device_address;
						response.result = 0;
					} else {
						TRACE_ALWAYS("buffer %" B_PRIu64 " not mapped for "
							"piodma: %s\n", id, strerror(status));
					}
				}
			}
			put(output, outputLength, response);
			return true;
		}

		case 206:	// match_pmu_service_2
		{
			uint32 result;
			_CallSimple(DCP_PMU_SERVICE_MATCHED, &result);
			put(output, outputLength, kTrue);
			return true;
		}

		case 207:	// match_backlight_service
		{
			uint32 result;
			_CallSimple(DCP_BACKLIGHT_SERVICE_MATCHED, &result);
			put(output, outputLength, kTrue);
			return true;
		}

		case 209:	// get_time: milliseconds since 1970
			put(output, outputLength,
				(uint64)(real_time_clock_usecs() / 1000));
			return true;

		case 300:	// pr_publish
		{
			if (inputLength < sizeof(dcp_published_property))
				return true;
			const dcp_published_property* property
				= (const dcp_published_property*)input;
			if (property->id == DCP_PROPERTY_NITS && fBrightnessScale != 0) {
				fNits = (uint32)property->value / fBrightnessScale;
				TRACE("the firmware says %" B_PRIu32 " nits\n", fNits);
			}
			return true;
		}

		case 408:	// sr_get_clock_frequency
			put(output, outputLength, fClockFrequency);
			return true;

		case 411:	// sr_map_device_memory_with_index
		{
			dcp_map_register_response response = {};
			response.result = 1;
			if (inputLength >= sizeof(dcp_map_register_request)) {
				uint32 index = ((const dcp_map_register_request*)input)->index;
				uint32 id;
				if (index < fRegisterCount
					&& _MapPhysical(fRegisters[index], fRegisterSizes[index],
						&response.device_address, NULL, &id) == B_OK) {
					response.address = fRegisters[index];
					response.length = fRegisterSizes[index];
					response.result = 0;
				}
				TRACE_ALWAYS("registers %" B_PRIu32 " (%#" B_PRIx64 ", %#"
					B_PRIx64 " bytes) at device address %#" B_PRIx64 "\n",
					index, response.address, response.length,
					response.device_address);
			}
			put(output, outputLength, response);
			return true;
		}

		case 414:	// sr_set_property_int
		{
			if (inputLength >= sizeof(dcp_property_int_request)) {
				const dcp_property_int_request* request
					= (const dcp_property_int_request*)input;
				if (memcmp(request->object, "FMOI", 4) == 0
					&& strncmp(request->key, "Brightness_Scale",
						sizeof(request->key)) == 0
					&& !request->value_null && request->value != 0) {
					fBrightnessScale = (uint32)request->value;
				}
			}
			put(output, outputLength, kTrue);
			return true;
		}

		case 451:	// allocate_buffer
		{
			dcp_allocate_buffer_response response = {};
			if (inputLength >= sizeof(dcp_allocate_buffer_request)) {
				const dcp_allocate_buffer_request* request
					= (const dcp_allocate_buffer_request*)input;
				_AllocateBuffer(request->size, &response.device_address,
					&response.device_size, &response.id);
			}
			put(output, outputLength, response);
			return true;
		}

		case 452:	// map_physical
		{
			dcp_map_physical_response response = {};
			if (inputLength >= sizeof(dcp_map_physical_request)) {
				const dcp_map_physical_request* request
					= (const dcp_map_physical_request*)input;
				_MapPhysical(request->physical_address, request->size,
					&response.device_address, &response.device_size,
					&response.id);
			}
			put(output, outputLength, response);
			return true;
		}

		case 454:	// release_mem_desc: kept (what is mapped stays mapped)
			put(output, outputLength, kTrue);
			return true;

		case 589:	// swap_complete_ap_gated
			if (inputLength >= sizeof(uint32))
				fLastSwap = *(const uint32*)input;
			fSwapsCompleted++;
			return true;

		case 593:	// enable_backlight_message_ap_gated: send it again
			fResend = true;
			return true;
	}
	return false;
}


//	#pragma mark - sequences


status_t
AppleDCP::_StartIomfb()
{
	status_t status = fRTKit.StartEndpoint(IOMFB_ENDPOINT);
	if (status != B_OK)
		return status;

	// the shared memory, mapped for the coprocessor
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = APPLE_DART_PAGE_SIZE;
	void* address;
	fSharedArea = create_area_etc(B_SYSTEM_TEAM, "apple_dcp shared memory",
		SHMEM_SIZE, B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0,
		0, &virtualRestrictions, &physicalRestrictions, &address);
	if (fSharedArea < 0)
		return fSharedArea;
	fShared = (uint8*)address;
	memset(fShared, 0, SHMEM_SIZE);
	physical_entry entry;
	status = get_memory_map(fShared, SHMEM_SIZE, &entry, 1);
	if (status == B_OK) {
		fSharedPhysical = entry.address;
		status = fMemory.Map(fSharedPhysical, SHMEM_SIZE, &fSharedDevice);
	}
	if (status != B_OK)
		return status;

	fRTKit.SetHandler(&_ReceiveMessage, this);
	status = fRTKit.Send(IOMFB_ENDPOINT, MSG_SET_SHMEM
		| (SHMEM_FLAG << 4) | (fSharedDevice << 16));
	bigtime_t deadline = system_time() + 2000000;
	while (status == B_OK && !fInitialized) {
		if (system_time() > deadline) {
			status = B_TIMED_OUT;
			break;
		}
		status = _Pump(100000);
	}
	if (status != B_OK) {
		TRACE_ALWAYS("the endpoint does not say it is initialized: %s\n",
			strerror(status));
		return status;
	}
	TRACE_ALWAYS("IOMobileFramebuffer initialized, shared memory at device "
		"address %#" B_PRIx64 "\n", fSharedDevice);

	// The firmware starts: services, properties, memory, registers and the
	// hardware boot (D120), all as callbacks of this one call.
	bigtime_t start = system_time();
	uint32 result;
	status = _Call(DCP_START_SIGNAL, NULL, 0, &result, sizeof(result),
		10000000);
	if (status != B_OK)
		return status;
	TRACE_ALWAYS("started in %" B_PRId64 " ms (%" B_PRIu32 ")\n",
		(system_time() - start) / 1000, result);

	dcp_get_color_remap_mode remap = {};
	remap.mode = 6;
	uint32 remapResult[2];
	status = _Call(DCP_GET_COLOR_REMAP_MODE, &remap, sizeof(remap),
		remapResult, sizeof(remapResult));
	uint32 off = 0;
	int32 savings;
	if (status == B_OK) {
		status = _Call(DCP_VIDEO_POWER_SAVINGS, &off, sizeof(off), &savings,
			sizeof(savings));
	}
	if (status == B_OK)
		status = _CallSimple(DCP_FIRST_CLIENT_OPEN);
	uint32 mainDisplay = 0;
	if (status == B_OK)
		status = _CallSimple(DCP_IS_MAIN_DISPLAY, &mainDisplay);
	if (status != B_OK)
		return status;
	TRACE_ALWAYS("main display: %" B_PRIu32 ", brightness %" B_PRIu32
		" nits (scale %" B_PRIu32 ")\n", mainDisplay & 0xff, fNits,
		fBrightnessScale);

	// "on": what Linux does before its first swap, and the rehearsal did
	uint32 device = 0;
	uint32 deviceResult;
	status = _Call(DCP_SET_DISPLAY_DEVICE, &device, sizeof(device),
		&deviceResult, sizeof(deviceResult));
	dcp_set_power_state_request power = {};
	power.state = 1;
	dcp_set_power_state_response powerResult = {};
	if (status == B_OK) {
		status = _Call(DCP_SET_POWER_STATE, &power, sizeof(power),
			&powerResult, sizeof(powerResult), 10000000);
	}
	if (status != B_OK)
		return status;
	TRACE_ALWAYS("display device: %" B_PRIu32 ", power state: %" B_PRIu32
		"\n", deviceResult, powerResult.result);

	if (fModeSet) {
		// The panel's one mode, as the firmware lists it (colour mode 1,
		// timing mode 2, the ids Linux sets on this panel).
		uint32 mode[2] = { 1, 2 };
		uint32 modeResult;
		start = system_time();
		status = _Call(DCP_SET_DIGITAL_OUT_MODE, mode, sizeof(mode),
			&modeResult, sizeof(modeResult), 8500000);
		if (status != B_OK)
			return status;
		TRACE_ALWAYS("mode set in %" B_PRId64 " ms: %" B_PRIu32 "\n",
			(system_time() - start) / 1000, modeResult);
	}
	return B_OK;
}


/*!	A swap that changes no layer, only the backlight: the picture stays
	what it was (the boot frame buffer in layer 0).
*/
status_t
AppleDCP::_SwapBacklight(uint32 nits, bool on)
{
	return _Swap(NULL, false, false, nits, on);
}


/*!	A swap: the backlight's level and power always; with \a clear every
	layer goes and the background is black (the pipe's power off, as Linux
	does it); with \a layer the boot frame buffer becomes layer 0 (after the
	pipe's power on). \a what names it in the log (NULL: a backlight swap).
*/
status_t
AppleDCP::_Swap(const char* what, bool layer, bool clear, uint32 nits,
	bool on)
{
	if (layer && (fFrameBufferDevice == 0 || fFrameBufferWidth == 0
			|| fFrameBufferHeight == 0 || fFrameBufferStride == 0)) {
		TRACE_ALWAYS("no boot frame buffer to show\n");
		return B_NO_INIT;
	}

	dcp_swap_start_request startRequest = {};
	startRequest.client.flag2 = 1;
	dcp_swap_start_response startResponse = {};
	status_t status = _Call(DCP_SWAP_START, &startRequest,
		sizeof(startRequest), &startResponse, sizeof(startResponse));
	if (status != B_OK)
		return status;
	if (startResponse.result != 0) {
		TRACE_ALWAYS("swap_start: %" B_PRIu32 "\n", startResponse.result);
		return B_ERROR;
	}

	// 6 KiB: kept off the thread's stack
	static dcp_swap_submit_request request;
	memset(&request, 0, sizeof(request));
	request.swap.swap_id = startResponse.swap_id;
	request.swap.backlight_update = 1;
	request.swap.backlight_value = on ? dcp_nits_to_dac(nits) : 0;
	request.swap.backlight_power = on ? DCP_BACKLIGHT_POWER_ON : 0;
	for (int i = 0; i < DCP_SWAP_SURFACES; i++)
		request.surface_null[i] = 1;
	for (int i = 0; i < 5; i++)
		request.surface2_null[i] = 1;
	request.unknown_u32_pointer_null = 1;
	request.unknown_u32_out_null = 1;

	if (clear) {
		request.swap.swap_enabled = DCP_SET_BACKGROUND | 0xf;
		request.swap.background_color = 0xff000000;
	}
	if (layer) {
		// a linear 10 bit surface, as Linux describes its frame buffers
		// (plane.c: apple_plane_atomic_update())
		const uint32 kSurfaceId = 1;
		uint32 size = fFrameBufferStride * fFrameBufferHeight;
		request.swap.swap_enabled |= 1;
		request.swap.surface_ids[0] = kSurfaceId;
		request.swap.source[0].width = fFrameBufferWidth;
		request.swap.source[0].height = fFrameBufferHeight;
		request.swap.destination[0] = request.swap.source[0];

		dcp_surface* surface = (dcp_surface*)request.surfaces[0];
		surface->plane_count = 1;
		surface->plane_count2 = 1;
		surface->format = fLayerFormat;
		surface->transfer_function = DCP_XFER_FUNC_SDR;
		surface->colorspace = DCP_COLORSPACE_NATIVE;
		surface->stride = fFrameBufferStride;
		surface->pixel_size = 1;
		surface->pel_width = 1;
		surface->pel_height = 1;
		surface->width = fFrameBufferWidth;
		surface->height = fFrameBufferHeight;
		surface->buffer_size = size;
		surface->surface_id = kSurfaceId;
		surface->has_components = 1;
		surface->planes[0].width = fFrameBufferWidth;
		surface->planes[0].height = fFrameBufferHeight;
		surface->planes[0].stride = fFrameBufferStride;
		surface->planes[0].size = size;
		surface->planes[0].tile_size = 1;
		surface->planes[0].tile_width = 1;
		surface->planes[0].tile_height = 1;
		surface->planes[0].address_format = DCP_ADDRESS_FORMAT_LINEAR;
		surface->has_planes = 1;
		surface->has_compression_info = 1;
		request.surface_addresses[0] = fFrameBufferDevice;
		request.surface_null[0] = 0;
	}
	request.swap.swap_completed = request.swap.swap_enabled;

	dcp_swap_submit_response response = {};
	uint32 completed = fSwapsCompleted;
	status = _Call(DCP_SWAP_SUBMIT, &request, sizeof(request), &response,
		sizeof(response));
	if (status != B_OK)
		return status;
	if (response.result != 0) {
		TRACE_ALWAYS("swap %" B_PRIu32 "%s%s refused: %" B_PRIu32 "\n",
			startResponse.swap_id, what != NULL ? " " : "",
			what != NULL ? what : "", response.result);
		return B_ERROR;
	}

	// the swap completes at the next frame
	bigtime_t deadline = system_time() + 200000;
	while (fSwapsCompleted == completed && system_time() < deadline
		&& _Pump(20000) == B_OK) {
	}
	if (what != NULL) {
		TRACE_ALWAYS("swap %" B_PRIu32 " (%s): backlight %s, %" B_PRIu32
			" nits%s\n", startResponse.swap_id, what, on ? "on" : "off", nits,
			fSwapsCompleted != completed ? "" : ", not completed yet");
	} else {
		TRACE_ALWAYS("swap %" B_PRIu32 ": backlight %s, %" B_PRIu32 " nits "
			"(DAC %#" B_PRIx32 ")%s\n", startResponse.swap_id,
			on ? "on" : "off", nits, request.swap.backlight_value,
			fSwapsCompleted != completed ? "" : ", not completed yet");
	}
	return B_OK;
}


/*!	The display pipe off, as Linux' iomfb_poweroff() (iomfb_template.c,
	13.x firmware): a swap that clears every layer with the backlight off,
	abort_swaps_dcp, last_client_close, setPowerState(0). The coprocessor
	stays up (Linux keeps its power domains on in a sleep too).
*/
status_t
AppleDCP::_PipeOff()
{
	_ReadLayers("before the power off");
	bigtime_t start = system_time();
	status_t status = _Swap("clear", false, true, 0, false);
	if (status != B_OK)
		return status;
	// from here on the pipe is powered on again after the sleep
	fPipeOff = true;
	fAppliedPower = false;

	dcp_abort_swaps_request abort = {};
	abort.client.flag2 = 1;
	dcp_abort_swaps_response abortResult = {};
	status = _Call(DCP_ABORT_SWAPS, &abort, sizeof(abort), &abortResult,
		sizeof(abortResult));
	uint32 closeResult = 0;
	if (status == B_OK) {
		dcp_last_client_close_request close = {};
		status = _Call(DCP_LAST_CLIENT_CLOSE, &close, sizeof(close),
			&closeResult, sizeof(closeResult));
	}
	dcp_set_power_state_response powerResult = {};
	if (status == B_OK) {
		dcp_set_power_state_request power = {};
		power.state = 0;
		status = _Call(DCP_SET_POWER_STATE, &power, sizeof(power),
			&powerResult, sizeof(powerResult), 5000000);
	}
	TRACE_ALWAYS("display pipe off: %s in %" B_PRId64 " ms (abort_swaps %"
		B_PRIu32 ", last_client_close %" B_PRIu32 ", set_power_state %"
		B_PRIu32 ")\n", strerror(status), (system_time() - start) / 1000,
		abortResult.result, closeResult, powerResult.result);
	return status;
}


/*!	The display pipe on again, as Linux' iomfb_poweron() and the mode set
	and first swap after it: set_display_device(0), setPowerState(1),
	set_digital_out_mode, then a swap with the boot frame buffer as layer 0
	and the backlight as it was asked for (Linux: the firmware's idea of the
	brightness is lost in a power change, so it is sent again).
*/
status_t
AppleDCP::_PipeOn()
{
	bigtime_t start = system_time();
	uint32 device = 0;
	uint32 deviceResult = 0;
	status_t status = _Call(DCP_SET_DISPLAY_DEVICE, &device, sizeof(device),
		&deviceResult, sizeof(deviceResult));
	dcp_set_power_state_response powerResult = {};
	if (status == B_OK) {
		dcp_set_power_state_request power = {};
		power.state = 1;
		status = _Call(DCP_SET_POWER_STATE, &power, sizeof(power),
			&powerResult, sizeof(powerResult), 10000000);
	}
	if (status != B_OK) {
		TRACE_ALWAYS("display pipe on: %s\n", strerror(status));
		return status;
	}
	bigtime_t powered = system_time();
	fPipeOff = false;

	uint32 modeResult = 0;
	if (fModeSet) {
		uint32 mode[2] = { 1, 2 };
		status = _Call(DCP_SET_DIGITAL_OUT_MODE, mode, sizeof(mode),
			&modeResult, sizeof(modeResult), 8500000);
		if (status != B_OK)
			return status;
	}
	bigtime_t modeSet = system_time();

	bool on = fRequestedPower;
	uint32 nits = _RequestedNits();
	status = _Swap("frame buffer as layer 0", true, false, nits, on);
	if (status == B_ERROR && fLayerFormat == DCP_FORMAT_W30R) {
		// refused: Linux' format for its 10 bit frame buffers
		fLayerFormat = DCP_FORMAT_L10R;
		status = _Swap("frame buffer as layer 0, l10r", true, false, nits,
			on);
	}
	if (status == B_OK) {
		fApplied = true;
		fAppliedNits = nits;
		fAppliedPower = on;
	}
	fPipeCycles++;
	TRACE_ALWAYS("display pipe on: %s in %" B_PRId64 " ms (set_display_device "
		"%" B_PRIu32 ", set_power_state %" B_PRIu32 " after %" B_PRId64
		" ms, mode %#" B_PRIx32 " after %" B_PRId64 " ms), cycle %" B_PRIu32
		"\n", strerror(status), (system_time() - start) / 1000, deviceResult,
		powerResult.result, (powered - start) / 1000, modeResult,
		(modeSet - powered) / 1000, fPipeCycles);
	_ReadLayers("after the power on");
	return status;
}
