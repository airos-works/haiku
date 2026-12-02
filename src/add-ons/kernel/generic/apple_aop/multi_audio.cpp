/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The multi audio interface (hmulti) of the built-in microphones: an input
	only, three channels at 48 kHz as 32 bit integers (the Media Kit's
	multi_audio add-on does not take floats), with a gain. The microphones
	are switched on with the first exchange and off when the add-on stops
	the device, the last client closes it, or no exchange came for two
	seconds.
*/


#include "apple_aop.h"

#include <string.h>

#include <kernel.h>
#include <util/AutoLock.h>


enum {
	CONTROL_INPUT_GROUP = 1000,
	CONTROL_GAIN,
};


// One input of three channels (left, centre, right of one bus, so that the
// add-on makes one output of them). Which microphone is where is not
// known; Linux, too, hands them out as they come.
static const multi_channel_info kChannels[] = {
	{ 0, B_MULTI_INPUT_CHANNEL, B_CHANNEL_LEFT | B_CHANNEL_STEREO_BUS, 0 },
	{ 1, B_MULTI_INPUT_CHANNEL, B_CHANNEL_CENTER | B_CHANNEL_STEREO_BUS, 0 },
	{ 2, B_MULTI_INPUT_CHANNEL, B_CHANNEL_RIGHT | B_CHANNEL_STEREO_BUS, 0 },
};


float
apple_aop_gain_factor(int32 dB)
{
	// 10 ^ (dB / 20) without a math library
	float factor = 1.0f;
	for (int32 i = 0; i < dB; i++)
		factor *= 1.1220184543f;
	return factor;
}


status_t
AppleAOP::_GetDescription(multi_description* userData)
{
	multi_description description;
	if (user_memcpy(&description, userData, sizeof(description)) != B_OK)
		return B_BAD_ADDRESS;

	description.interface_version = B_CURRENT_INTERFACE_VERSION;
	description.interface_minimum = B_CURRENT_INTERFACE_VERSION;
	strlcpy(description.friendly_name, fFriendlyName,
		sizeof(description.friendly_name));
	strlcpy(description.vendor_info, "Apple AOP (always-on processor)",
		sizeof(description.vendor_info));
	description.output_channel_count = 0;
	description.input_channel_count = MIC_CHANNELS;
	description.output_bus_channel_count = 0;
	description.input_bus_channel_count = 0;
	description.aux_bus_channel_count = 0;
	description.output_rates = 0;
	description.input_rates = B_SR_48000;
	description.max_cvsr_rate = 0;
	description.min_cvsr_rate = 0;
	description.output_formats = 0;
	description.input_formats = B_FMT_32BIT;
	description.lock_sources = B_MULTI_LOCK_INTERNAL;
	description.timecode_sources = 0;
	description.interface_flags = B_MULTI_INTERFACE_RECORD;
	description.start_latency = 100000;
		// the microphones' turn on and settle times (20 and 50 ms)
	description.control_panel[0] = '\0';
	if (user_memcpy(userData, &description, sizeof(description)) != B_OK)
		return B_BAD_ADDRESS;

	int32 count = B_COUNT_OF(kChannels);
	if (description.request_channel_count >= count
		&& (!IS_USER_ADDRESS(description.channels)
			|| user_memcpy(description.channels, kChannels,
				sizeof(kChannels)) != B_OK)) {
		return B_BAD_ADDRESS;
	}
	return B_OK;
}


status_t
AppleAOP::_GetEnabledChannels(multi_channel_enable* userData)
{
	multi_channel_enable data;
	if (user_memcpy(&data, userData, sizeof(data)) != B_OK)
		return B_BAD_ADDRESS;
	if (data.enable_bits != NULL && IS_USER_ADDRESS(data.enable_bits)) {
		uchar bits = (1 << MIC_CHANNELS) - 1;
		if (user_memcpy(data.enable_bits, &bits, 1) != B_OK)
			return B_BAD_ADDRESS;
	}
	data.lock_source = B_MULTI_LOCK_INTERNAL;
	return user_memcpy(userData, &data, sizeof(data));
}


status_t
AppleAOP::_GetGlobalFormat(multi_format_info* userData)
{
	multi_format_info data;
	memset(&data, 0, sizeof(data));
	data.info_size = sizeof(data);
	data.input.rate = B_SR_48000;
	data.input.format = B_FMT_32BIT;
	return user_memcpy(userData, &data, sizeof(data));
}


status_t
AppleAOP::_SetGlobalFormat(const multi_format_info* userData)
{
	multi_format_info data;
	if (user_memcpy(&data, userData, sizeof(data)) != B_OK)
		return B_BAD_ADDRESS;
	if ((data.input.rate != 0 && data.input.rate != B_SR_48000)
		|| (data.input.format != 0 && data.input.format != B_FMT_32BIT)) {
		return B_NOT_SUPPORTED;
	}
	return B_OK;
}


status_t
AppleAOP::_GetBuffers(multi_buffer_list* userData)
{
	multi_buffer_list data;
	if (user_memcpy(&data, userData, sizeof(data)) != B_OK)
		return B_BAD_ADDRESS;
	if (data.request_record_buffers < CLIENT_BUFFERS
		|| data.request_record_channels < MIC_CHANNELS
		|| data.record_buffers == NULL
		|| !IS_USER_ADDRESS(data.record_buffers)) {
		return B_BAD_VALUE;
	}

	uint32 frames = data.request_record_buffer_size;
	if (frames < MIN_FRAMES || frames > MAX_FRAMES)
		frames = DEFAULT_FRAMES;
	frames = ROUNDDOWN(frames, 16);

	if (fCapturing)
		_StopMicrophones("new buffers");
	status_t status = _CaptureAllocate(frames);
	if (status != B_OK)
		return status;

	data.flags = B_MULTI_BUFFER_RECORD;
	data.return_playback_buffers = 0;
	data.return_playback_channels = 0;
	data.return_playback_buffer_size = 0;
	data.return_record_buffers = CLIENT_BUFFERS;
	data.return_record_channels = MIC_CHANNELS;
	data.return_record_buffer_size = frames;

	buffer_desc* buffers[CLIENT_BUFFERS];
	if (user_memcpy(buffers, data.record_buffers, sizeof(buffers)) != B_OK)
		return B_BAD_ADDRESS;
	for (uint32 index = 0; index < CLIENT_BUFFERS; index++) {
		buffer_desc descriptors[MIC_CHANNELS];
		for (uint32 channel = 0; channel < MIC_CHANNELS; channel++) {
			descriptors[channel].base = (char*)(fCapture.client
				+ (size_t)index * frames * MIC_CHANNELS + channel);
			descriptors[channel].stride = MIC_CHANNELS * sizeof(int32);
		}
		if (!IS_USER_ADDRESS(buffers[index])
			|| user_memcpy(buffers[index], descriptors, sizeof(descriptors))
				!= B_OK) {
			return B_BAD_ADDRESS;
		}
	}
	return user_memcpy(userData, &data, sizeof(data));
}


status_t
AppleAOP::_BufferExchange(multi_buffer_info* userInfo)
{
	multi_buffer_info info;
	if (user_memcpy(&info, userInfo, sizeof(info)) != B_OK)
		return B_BAD_ADDRESS;

	{
		MutexLocker locker(fStreamLock);
		if (fShutDown)
			return B_DEV_NOT_READY;
		if (!fCapturing) {
			status_t status = _StartMicrophones();
			if (status != B_OK)
				return status;
		}
		// the microphones stay on while exchanges come
		atomic_set64(&fIdleStop, system_time() + 2000000);
	}

	status_t status = _CaptureExchange(&info);
	if (status != B_OK)
		return status;
	return user_memcpy(userInfo, &info, sizeof(info));
}


status_t
AppleAOP::_ListMixControls(multi_mix_control_info* userData)
{
	multi_mix_control_info info;
	if (user_memcpy(&info, userData, sizeof(info)) != B_OK)
		return B_BAD_ADDRESS;

	multi_mix_control controls[2];
	memset(controls, 0, sizeof(controls));
	controls[0].id = CONTROL_INPUT_GROUP;
	controls[0].flags = B_MULTI_MIX_GROUP;
	controls[0].string = S_MIC;
	controls[1].id = CONTROL_GAIN;
	controls[1].parent = CONTROL_INPUT_GROUP;
	controls[1].flags = B_MULTI_MIX_GAIN;
	controls[1].gain.min_gain = GAIN_MIN;
	controls[1].gain.max_gain = GAIN_MAX;
	controls[1].gain.granularity = 1.0f;
	controls[1].string = S_GAIN;

	int32 count = min_c(info.control_count, 2);
	if (count > 0 && (!IS_USER_ADDRESS(info.controls)
			|| user_memcpy(info.controls, controls,
				count * sizeof(multi_mix_control)) != B_OK)) {
		return B_BAD_ADDRESS;
	}
	info.control_count = count;
	return user_memcpy(userData, &info, sizeof(info));
}


status_t
AppleAOP::_GetOrSetMix(multi_mix_value_info* userData, bool set)
{
	multi_mix_value_info info;
	if (user_memcpy(&info, userData, sizeof(info)) != B_OK)
		return B_BAD_ADDRESS;
	if (info.item_count < 0 || info.item_count > 32
		|| (info.item_count > 0 && !IS_USER_ADDRESS(info.values))) {
		return B_BAD_VALUE;
	}

	for (int32 i = 0; i < info.item_count; i++) {
		multi_mix_value value;
		if (user_memcpy(&value, &info.values[i], sizeof(value)) != B_OK)
			return B_BAD_ADDRESS;
		if (value.id != CONTROL_GAIN)
			continue;
		if (set) {
			float gain = value.gain;
			int32 dB = (int32)(gain < 0 ? gain - 0.5f : gain + 0.5f);
			dB = max_c(min_c(dB, GAIN_MAX), GAIN_MIN);
			fGain = dB;
			fGainFactor = apple_aop_gain_factor(dB);
		} else {
			value.gain = fGain;
			if (user_memcpy(&info.values[i], &value, sizeof(value)) != B_OK)
				return B_BAD_ADDRESS;
		}
	}
	return B_OK;
}


status_t
AppleAOP::Control(uint32 op, void* buffer, size_t length)
{
	if (!fReady)
		return B_DEV_NOT_READY;
	if (fFailed)
		return B_DEV_NOT_READY;
	switch (op) {
		case B_MULTI_GET_DESCRIPTION:
			return _GetDescription((multi_description*)buffer);
		case B_MULTI_GET_ENABLED_CHANNELS:
			return _GetEnabledChannels((multi_channel_enable*)buffer);
		case B_MULTI_SET_ENABLED_CHANNELS:
			return B_OK;
		case B_MULTI_GET_GLOBAL_FORMAT:
			return _GetGlobalFormat((multi_format_info*)buffer);
		case B_MULTI_SET_GLOBAL_FORMAT:
			return _SetGlobalFormat((const multi_format_info*)buffer);
		case B_MULTI_GET_BUFFERS:
		{
			MutexLocker locker(fStreamLock);
			return _GetBuffers((multi_buffer_list*)buffer);
		}
		case B_MULTI_BUFFER_EXCHANGE:
			return _BufferExchange((multi_buffer_info*)buffer);
		case B_MULTI_BUFFER_FORCE_STOP:
		{
			MutexLocker locker(fStreamLock);
			_StopMicrophones("stopped by the client");
			return B_OK;
		}
		case B_MULTI_LIST_MIX_CONTROLS:
			return _ListMixControls((multi_mix_control_info*)buffer);
		case B_MULTI_GET_MIX:
			return _GetOrSetMix((multi_mix_value_info*)buffer, false);
		case B_MULTI_SET_MIX:
			return _GetOrSetMix((multi_mix_value_info*)buffer, true);
		case B_MULTI_GET_EVENT_INFO:
		case B_MULTI_SET_EVENT_INFO:
		case B_MULTI_GET_EVENT:
		case B_MULTI_GET_CHANNEL_FORMATS:
		case B_MULTI_SET_CHANNEL_FORMATS:
		case B_MULTI_LIST_MIX_CHANNELS:
		case B_MULTI_LIST_MIX_CONNECTIONS:
		case B_MULTI_SET_BUFFERS:
		case B_MULTI_SET_START_TIME:
			return B_NOT_SUPPORTED;
	}
	return B_DEV_INVALID_IOCTL;
}


void
AppleAOP::Opened()
{
	atomic_add(&fOpenCount, 1);
}


/*!	The last client closed the device: the microphones go off (the idle
	timer would do that too).
*/
void
AppleAOP::Closed()
{
	if (atomic_add(&fOpenCount, -1) > 1)
		return;
	MutexLocker locker(fStreamLock);
	if (fCapturing)
		_StopMicrophones("closed");
}
