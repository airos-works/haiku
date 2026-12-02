/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The AOP's audio service ("aop-audio"): every call is an EPIC "wrapped
 * call" with a call type and, for properties, a device and a property
 * number. The layouts, the PDM clock settings and the decimation filter
 * are Linux' (sound/soc/apple/aop_audio.rs, "GPL-2.0-only OR MIT", used
 * under MIT), the same as m1n1's experiments/aop_audio.py (MIT) reads from
 * Apple's device tree for these machines.
 */


#include "apple_aop.h"

#include <stdio.h>
#include <string.h>

#include <util/AutoLock.h>


#define CALL_ATTACH_DEVICE		0xc3000002
#define CALL_GET_PROPERTY		0xc3000004
#define CALL_SET_PROPERTY		0xc3000005

// the service's devices
#define DEVICE_PDM0				0x70646d30	// 'pdm0': the PDM interface
#define DEVICE_HPAI				0x68706169	// 'hpai': high power audio input
#define DEVICE_LPAI				0x6c706169	// 'lpai': low power (voice trigger)

// properties
#define PROPERTY_STATE			200
#define PROPERTY_PDM_CONFIG		200
#define PROPERTY_POWER			202
#define PROPERTY_DECIMATOR		210
#define PROPERTY_LPAI_CHANNELS	301

// power states of 'hpai': off, powered, capturing
#define POWER_IDLE				0x69646c65	// 'idle'
#define POWER_PW1				0x70773120	// 'pw1 '
#define POWER_PWRD				0x70777264	// 'pwrd'

#define CLOCK_SOURCE_PLL		0x706c6c20	// 'pll '

#define DECIMATOR_COEFFICIENTS	120


struct aop_attach_device {
	uint32	zero0;
	uint32	unknown0;		// 0xffffffff
	uint32	call;
	uint8	zero1[16];
	uint32	pad0;
	uint64	length;			// 0x2c
	uint32	device;
	uint32	pad1;
} _PACKED;

struct aop_property_header {
	uint32	zero0;
	uint32	unknown0;		// 0xffffffff
	uint32	call;
	uint8	zero1[16];
	uint32	pad0;
	uint32	length;			// of the data + 0x30
	uint32	pad1;
	uint32	device;
	uint32	property;
	uint32	data_length;
} _PACKED;

struct aop_decimator_config {
	uint32	latency;
	uint8	ratio1;
	uint8	ratio2;
	uint8	ratio3;
	uint8	pad;
	uint32	filter_lengths;
	uint32	coefficient_count;
	int32	coefficients[DECIMATOR_COEFFICIENTS];
} _PACKED;

struct aop_pdm_config {
	uint32	bytes_per_sample;
	uint32	clock_source;
	uint32	pdm_frequency;
	uint32	pdmc_frequency;
	uint32	slow_clock_speed;
	uint32	fast_clock_speed;
	uint32	channel_polarity_select;
	uint8	unknown1;
	uint32	channel_phase_select;
	uint8	unknown2;
	aop_decimator_config decimator;
	uint32	mic_turn_on_time_valid;
	uint32	mic_turn_on_time_ms;
	uint8	zero0[16];
	uint32	mic_settle_time_valid;
	uint32	mic_settle_time_ms;
	uint8	zero1[70];
} _PACKED;

struct aop_lpai_channels {
	uint32	enabled;
	uint32	supported;
	uint32	voice_trigger;
	uint32	unknown;
} _PACKED;

struct aop_power_setting {
	uint32	device;
	uint32	cookie;
	uint32	unknown0;
	uint8	zero0[8];
	uint32	target_state;
	uint32	unknown1;
	uint8	zero1[20];
} _PACKED;

struct aop_get_property {
	uint32	zero0;
	uint32	unknown0;		// 0xffffffff
	uint32	call;
	uint8	zero1[16];
	uint32	cookie;
	uint64	length;			// 0x30
	uint32	device;
	uint32	property;
	uint32	data;			// 1
} _PACKED;

static_assert(sizeof(aop_attach_device) == 48, "layout");
static_assert(sizeof(aop_property_header) == 52, "layout");
static_assert(sizeof(aop_decimator_config) == 16 + 4 * 120, "layout");
static_assert(sizeof(aop_pdm_config) == 34 + sizeof(aop_decimator_config)
	+ 32 + 70, "layout");
static_assert(sizeof(aop_power_setting) == 48, "layout");


// The decimation filter for 2.4 MHz PDM to 48 kHz (15 x 5 x 2 = 100,
// "filter lengths" 0x542c47): Linux' COEFFICIENTS, as 32 bit words; the
// remaining 20 of the 120 are zero.
static const int32 kCoefficients[] = {
	904, 2178, 4689, 8970, 15822, 26263,
	41539, 63132, 92755, 132326, 183934, 249774,
	332078, 433021, 554613, 698584, 866258, 1058434,
	1275270, 1516183, 1779769, 2063753, 2364974, 2679401,
	3002198, 3327825, 3650176, 3962759, 4258892, 4531929,
	4775495, 4983712, 5151425, 5274399, 5349480, 5374726,
	9546, 44876, 133056, 301381, 558234, 866429,
	1120863, 1147353, 738432, -268914, -1887542, -3881134,
	-5718874, -6625661, -5743688, -2380181, 3725543, 12206628,
	22028339, 31644782, 39330626, 43601964, -1329, -62893,
	-318618, -770400, -1021722, -576072, 322646, 631607,
	-76800, -679048, -82173, 775556, 265150, -895918,
	-508051, 1015749, 827110, -1113223, -1231915, 1167852,
	1730941, -1157674, -2333048, 1058391, 3050951, -840062,
	-3905181, 461005, 4928565, 139695, -6179197, -1059358,
	7773076, 2480115, -9962241, -4805405, 13376338, 9144892,
	-20116321, -20158372, 43566413, 117165954,
};
static_assert(B_COUNT_OF(kCoefficients) == 100, "layout");


static void
fill_decimator(aop_decimator_config& config)
{
	memset(&config, 0, sizeof(config));
	config.latency = 15;
	config.ratio1 = 15;
	config.ratio2 = 5;
	config.ratio3 = 2;
	config.filter_lengths = 0x542c47;
	config.coefficient_count = DECIMATOR_COEFFICIENTS;
	memcpy(config.coefficients, kCoefficients, sizeof(kCoefficients));
}


static void
fill_property_header(aop_property_header& header, uint32 device,
	uint32 property, uint32 dataLength)
{
	memset(&header, 0, sizeof(header));
	header.unknown0 = 0xffffffff;
	header.call = CALL_SET_PROPERTY;
	header.length = dataLength + 0x30;
	header.device = device;
	header.property = property;
	header.data_length = dataLength;
}


static const char*
fourcc_name(uint32 code, char* buffer)
{
	for (int i = 0; i < 4; i++) {
		char c = (char)(code >> (24 - 8 * i));
		buffer[i] = c >= 0x20 && c < 0x7f ? c : '?';
	}
	buffer[4] = '\0';
	return buffer;
}


/*!	A call of the audio service; fLock is held. Reads the mailbox itself
	until the reply came.
*/
status_t
AppleAOP::_AudioCall(const char* what, const void* data, size_t length,
	bigtime_t timeout)
{
	if (fAudioEndpoint < 0)
		return B_NO_INIT;
	AppleAFKEndpoint& endpoint
		= fEndpoints[fAudioEndpoint - AFK_FIRST_ENDPOINT];

	int32 tag;
	status_t status = endpoint.Call(fAudioChannel, EPIC_SUBTYPE_WRAPPED_CALL,
		data, length, &tag);
	if (status != B_OK) {
		INFO("%s: not sent: %s\n", what, strerror(status));
		return status;
	}

	bigtime_t start = system_time();
	uint32 retcode;
	while (!endpoint.CallDone(tag, &retcode)) {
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
	if (retcode != 0) {
		INFO("%s: the firmware answers %#" B_PRIx32 "\n", what, retcode);
		return B_ERROR;
	}
	return B_OK;
}


status_t
AppleAOP::_AudioAttach(uint32 device)
{
	aop_attach_device call;
	memset(&call, 0, sizeof(call));
	call.unknown0 = 0xffffffff;
	call.call = CALL_ATTACH_DEVICE;
	call.length = 0x2c;
	call.device = device;
	char name[5];
	char what[32];
	snprintf(what, sizeof(what), "attach %s", fourcc_name(device, name));
	return _AudioCall(what, &call, sizeof(call));
}


/*!	What Linux does when it finds the service: the three devices attached,
	the voice trigger's channels, the PDM interface's clocks with the
	decimation filter, and the filter on its own once more.
*/
status_t
AppleAOP::_AudioSetup()
{
	static const uint32 kDevices[] = { DEVICE_PDM0, DEVICE_HPAI, DEVICE_LPAI };
	for (size_t i = 0; i < B_COUNT_OF(kDevices); i++) {
		status_t status = _AudioAttach(kDevices[i]);
		if (status != B_OK)
			return status;
	}

	struct {
		aop_property_header	header;
		aop_lpai_channels	data;
	} _PACKED channels;
	fill_property_header(channels.header, DEVICE_LPAI, PROPERTY_LPAI_CHANNELS,
		sizeof(channels.data));
	channels.data.enabled = 7;
	channels.data.supported = 7;
	channels.data.voice_trigger = 1;
	channels.data.unknown = 7;
	status_t status = _AudioCall("lpai channels", &channels, sizeof(channels));
	if (status != B_OK)
		return status;

	struct {
		aop_property_header	header;
		aop_pdm_config		data;
	} _PACKED pdm;
	fill_property_header(pdm.header, DEVICE_PDM0, PROPERTY_PDM_CONFIG,
		sizeof(pdm.data));
	memset(&pdm.data, 0, sizeof(pdm.data));
	pdm.data.bytes_per_sample = 2;
	pdm.data.clock_source = CLOCK_SOURCE_PLL;
	pdm.data.pdm_frequency = 2400000;
	pdm.data.pdmc_frequency = 24000000;
	pdm.data.slow_clock_speed = 24000000;
	pdm.data.fast_clock_speed = 24000000;
	pdm.data.channel_polarity_select = 256;
	fill_decimator(pdm.data.decimator);
	pdm.data.mic_turn_on_time_valid = 1;
	pdm.data.mic_turn_on_time_ms = 20;
	pdm.data.mic_settle_time_valid = 1;
	pdm.data.mic_settle_time_ms = 50;
	status = _AudioCall("PDM configuration", &pdm, sizeof(pdm));
	if (status != B_OK)
		return status;

	struct {
		aop_property_header		header;
		aop_decimator_config	data;
	} _PACKED decimator;
	fill_property_header(decimator.header, DEVICE_PDM0, PROPERTY_DECIMATOR,
		sizeof(decimator.data));
	fill_decimator(decimator.data);
	status = _AudioCall("decimator", &decimator, sizeof(decimator));
	if (status != B_OK)
		return status;

	uint32 state;
	if (_AudioState(DEVICE_HPAI, &state) == B_OK) {
		char name[5];
		INFO("audio service set up; the microphones' state is \"%s\"\n",
			fourcc_name(state, name));
	}
	return B_OK;
}


status_t
AppleAOP::_AudioSetPower(uint32 state, uint32 unknown)
{
	struct {
		aop_property_header	header;
		aop_power_setting	data;
	} _PACKED power;
	fill_property_header(power.header, DEVICE_HPAI, PROPERTY_POWER,
		sizeof(power.data));
	memset(&power.data, 0, sizeof(power.data));
	power.data.device = DEVICE_HPAI;
	power.data.cookie = fPowerCookie++;
	power.data.target_state = state;
	power.data.unknown1 = unknown;

	char name[5];
	char what[32];
	snprintf(what, sizeof(what), "power state \"%s\"",
		fourcc_name(state, name));
	status_t status = _AudioCall(what, &power, sizeof(power));
	if (status == B_OK)
		fPowerState = state;
	if (gAppleAOPTrace) {
		uint32 now;
		if (_AudioState(DEVICE_HPAI, &now) == B_OK)
			TRACE("the microphones are \"%s\"\n", fourcc_name(now, name));
	}
	return status;
}


/*!	The state of a device: a reply with a payload (its size, then the
	state).
*/
status_t
AppleAOP::_AudioState(uint32 device, uint32* _state)
{
	if (fAudioEndpoint < 0)
		return B_NO_INIT;
	AppleAFKEndpoint& endpoint
		= fEndpoints[fAudioEndpoint - AFK_FIRST_ENDPOINT];

	aop_get_property call;
	memset(&call, 0, sizeof(call));
	call.unknown0 = 0xffffffff;
	call.call = CALL_GET_PROPERTY;
	call.length = 0x30;
	call.device = device;
	call.property = PROPERTY_STATE;
	call.data = 1;

	int32 tag;
	status_t status = endpoint.Call(fAudioChannel, EPIC_SUBTYPE_WRAPPED_CALL,
		&call, sizeof(call), &tag);
	if (status != B_OK)
		return status;
	bigtime_t deadline = system_time() + 1000000;
	uint32 retcode;
	uint32 reply[2];
	size_t replyLength = sizeof(reply);
	while (!endpoint.CallDone(tag, &retcode, reply, &replyLength)) {
		if (system_time() > deadline) {
			endpoint.CancelCall(tag);
			return B_TIMED_OUT;
		}
		_WaitForMessages(2000);
		status = _Pump();
		if (status != B_OK)
			return status;
	}
	if (retcode != 0 || replyLength < sizeof(reply))
		return B_ERROR;
	*_state = reply[1];
	return B_OK;
}


/*!	Powers the microphones and starts their DMA; fStreamLock is held.
	Linux' order: "pw1 ", "pwrd", then the DMA channel.
*/
status_t
AppleAOP::_StartMicrophones()
{
	if (fCapturing)
		return B_OK;
	if (!fAudioReady || fFailed)
		return B_DEV_NOT_READY;
	if (fCapture.dma_area < 0)
		return B_NO_INIT;

	{
		MutexLocker locker(fLock);
		status_t status = _AudioSetPower(POWER_PW1, 0);
		if (status == B_OK)
			status = _AudioSetPower(POWER_PWRD, 1);
		if (status != B_OK) {
			_AudioSetPower(POWER_IDLE, 0);
			return status;
		}
	}

	status_t status = _CaptureStart();
	if (status != B_OK) {
		MutexLocker locker(fLock);
		_AudioSetPower(POWER_PW1, 1);
		_AudioSetPower(POWER_IDLE, 0);
		return status;
	}
	fCapturing = true;
	INFO("the microphones are on: %" B_PRIu32 " frames a buffer, %+" B_PRId32
		" dB\n", fCapture.buffer_frames, fGain);
	return B_OK;
}


/*!	fStreamLock is held. */
void
AppleAOP::_StopMicrophones(const char* why)
{
	if (!fCapturing)
		return;
	_CaptureStop();
	fCapturing = false;
	atomic_set64(&fIdleStop, 0);

	MutexLocker locker(fLock);
	_AudioSetPower(POWER_PW1, 1);
	_AudioSetPower(POWER_IDLE, 0);

	bigtime_t seconds = system_time() - fCapture.start_time;
	INFO("the microphones are off (%s): %" B_PRIu64 " buffers in %" B_PRId64
		".%03" B_PRId64 " s (%" B_PRIu64 " frames a second), %" B_PRIu32
		" overruns, %" B_PRId32 " ring errors, %" B_PRIu32 " interrupts\n",
		why, fCapture.completed, seconds / 1000000, (seconds / 1000) % 1000,
		seconds > 0 ? fCapture.completed * fCapture.buffer_frames * 1000000
			/ seconds : 0, fCapture.overruns, fCapture.ring_errors,
		fCapture.interrupts);
}
