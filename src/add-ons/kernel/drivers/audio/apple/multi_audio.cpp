/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The multi audio interface (hmulti) of the headphone jack: what the
	Media Kit's multi_audio add-on asks of the driver. Two buffers that the
	DMA controller plays in turn; the one it finished is the one the
	add-on fills next. With capture, the headset's microphone comes in the
	same way, a buffer for each played one.
*/


#include "apple_audio.h"

#include <string.h>

#include <kernel.h>
#include <util/AutoLock.h>


enum {
	CONTROL_OUTPUT_GROUP = 1000,
	CONTROL_VOLUME_LEFT,
	CONTROL_VOLUME_RIGHT,
	CONTROL_MUTE,
	CONTROL_INPUT_GROUP,
	CONTROL_MICROPHONE_GAIN,
};

#define VOLUME_MIN			-62.0f
#define VOLUME_MAX			0.0f
#define MICROPHONE_MIN		-12.0f
#define MICROPHONE_MAX		32.0f


static const multi_channel_info kChannels[] = {
	{ 0, B_MULTI_OUTPUT_CHANNEL, B_CHANNEL_LEFT | B_CHANNEL_STEREO_BUS, 0 },
	{ 1, B_MULTI_OUTPUT_CHANNEL, B_CHANNEL_RIGHT | B_CHANNEL_STEREO_BUS, 0 },
	{ 2, B_MULTI_INPUT_CHANNEL, B_CHANNEL_LEFT | B_CHANNEL_STEREO_BUS, 0 },
	{ 3, B_MULTI_INPUT_CHANNEL, B_CHANNEL_RIGHT | B_CHANNEL_STEREO_BUS, 0 },
	{ 4, B_MULTI_OUTPUT_BUS, B_CHANNEL_LEFT | B_CHANNEL_STEREO_BUS,
		B_CHANNEL_MINI_JACK_STEREO },
	{ 5, B_MULTI_OUTPUT_BUS, B_CHANNEL_RIGHT | B_CHANNEL_STEREO_BUS,
		B_CHANNEL_MINI_JACK_STEREO },
	{ 6, B_MULTI_INPUT_BUS, B_CHANNEL_LEFT | B_CHANNEL_STEREO_BUS,
		B_CHANNEL_MINI_JACK_STEREO },
	{ 7, B_MULTI_INPUT_BUS, B_CHANNEL_RIGHT | B_CHANNEL_STEREO_BUS,
		B_CHANNEL_MINI_JACK_STEREO },
};
static const multi_channel_info kOutputChannels[] = {
	{ 0, B_MULTI_OUTPUT_CHANNEL, B_CHANNEL_LEFT | B_CHANNEL_STEREO_BUS, 0 },
	{ 1, B_MULTI_OUTPUT_CHANNEL, B_CHANNEL_RIGHT | B_CHANNEL_STEREO_BUS, 0 },
	{ 2, B_MULTI_OUTPUT_BUS, B_CHANNEL_LEFT | B_CHANNEL_STEREO_BUS,
		B_CHANNEL_MINI_JACK_STEREO },
	{ 3, B_MULTI_OUTPUT_BUS, B_CHANNEL_RIGHT | B_CHANNEL_STEREO_BUS,
		B_CHANNEL_MINI_JACK_STEREO },
};


static int32
round_gain(float gain)
{
	return (int32)(gain < 0 ? gain - 0.5f : gain + 0.5f);
}


static status_t
get_description(audio_device* device, multi_description* userData)
{
	multi_description description;
	if (user_memcpy(&description, userData, sizeof(description)) != B_OK)
		return B_BAD_ADDRESS;
	bool input = device->capture_enabled;

	description.interface_version = B_CURRENT_INTERFACE_VERSION;
	description.interface_minimum = B_CURRENT_INTERFACE_VERSION;
	strlcpy(description.friendly_name, "Headphones",
		sizeof(description.friendly_name));
	strlcpy(description.vendor_info, "Apple MCA / Cirrus Logic CS42L83",
		sizeof(description.vendor_info));
	description.output_channel_count = AUDIO_CHANNELS;
	description.input_channel_count = input ? AUDIO_CHANNELS : 0;
	description.output_bus_channel_count = AUDIO_CHANNELS;
	description.input_bus_channel_count = input ? AUDIO_CHANNELS : 0;
	description.aux_bus_channel_count = 0;
	description.output_rates = B_SR_48000;
	description.input_rates = input ? B_SR_48000 : 0;
	description.max_cvsr_rate = 0;
	description.min_cvsr_rate = 0;
	description.output_formats = B_FMT_24BIT;
	description.input_formats = input ? B_FMT_24BIT : 0;
	description.lock_sources = B_MULTI_LOCK_INTERNAL;
	description.timecode_sources = 0;
	description.interface_flags = B_MULTI_INTERFACE_PLAYBACK
		| (input ? B_MULTI_INTERFACE_RECORD : 0);
	description.start_latency = 30000;
	description.control_panel[0] = '\0';
	if (user_memcpy(userData, &description, sizeof(description)) != B_OK)
		return B_BAD_ADDRESS;

	const multi_channel_info* channels = input ? kChannels : kOutputChannels;
	int32 count = input ? B_COUNT_OF(kChannels) : B_COUNT_OF(kOutputChannels);
	if (description.request_channel_count >= count
		&& (!IS_USER_ADDRESS(description.channels)
			|| user_memcpy(description.channels, channels,
				count * sizeof(multi_channel_info)) != B_OK)) {
		return B_BAD_ADDRESS;
	}
	return B_OK;
}


static status_t
get_enabled_channels(audio_device* device, multi_channel_enable* userData)
{
	multi_channel_enable data;
	if (user_memcpy(&data, userData, sizeof(data)) != B_OK)
		return B_BAD_ADDRESS;
	uint32 count = device->capture_enabled ? 4 : 2;
	if (data.enable_bits != NULL && IS_USER_ADDRESS(data.enable_bits)) {
		uchar bits = (1 << count) - 1;
		if (user_memcpy(data.enable_bits, &bits, 1) != B_OK)
			return B_BAD_ADDRESS;
	}
	data.lock_source = B_MULTI_LOCK_INTERNAL;
	return user_memcpy(userData, &data, sizeof(data));
}


static status_t
get_global_format(audio_device* device, multi_format_info* userData)
{
	multi_format_info data;
	memset(&data, 0, sizeof(data));
	data.info_size = sizeof(data);
	data.output.rate = B_SR_48000;
	data.output.format = B_FMT_24BIT;
	if (device->capture_enabled) {
		data.input.rate = B_SR_48000;
		data.input.format = B_FMT_24BIT;
	}
	return user_memcpy(userData, &data, sizeof(data));
}


static status_t
set_global_format(audio_device* device, const multi_format_info* userData)
{
	multi_format_info data;
	if (user_memcpy(&data, userData, sizeof(data)) != B_OK)
		return B_BAD_ADDRESS;
	if (data.output.rate != B_SR_48000 || data.output.format != B_FMT_24BIT)
		return B_NOT_SUPPORTED;
	return B_OK;
}


static status_t
hand_out_buffers(const audio_stream& stream, buffer_desc** userBuffers,
	uint32 frames)
{
	buffer_desc* buffers[AUDIO_BUFFER_COUNT];
	if (!IS_USER_ADDRESS(userBuffers)
		|| user_memcpy(buffers, userBuffers, sizeof(buffers)) != B_OK) {
		return B_BAD_ADDRESS;
	}
	const uint32 sampleBytes = 4;
	for (uint32 index = 0; index < AUDIO_BUFFER_COUNT; index++) {
		buffer_desc descriptors[AUDIO_CHANNELS];
		for (uint32 channel = 0; channel < AUDIO_CHANNELS; channel++) {
			descriptors[channel].base = (char*)stream.buffers
				+ index * stream.buffer_bytes + channel * sampleBytes;
			descriptors[channel].stride = AUDIO_CHANNELS * sampleBytes;
		}
		if (!IS_USER_ADDRESS(buffers[index])
			|| user_memcpy(buffers[index], descriptors, sizeof(descriptors))
				!= B_OK) {
			return B_BAD_ADDRESS;
		}
	}
	return B_OK;
}


static status_t
get_buffers(audio_device* device, multi_buffer_list* userData)
{
	multi_buffer_list data;
	if (user_memcpy(&data, userData, sizeof(data)) != B_OK)
		return B_BAD_ADDRESS;
	if (data.request_playback_buffers < AUDIO_BUFFER_COUNT
		|| data.request_playback_channels < AUDIO_CHANNELS
		|| data.playback_buffers == NULL) {
		return B_BAD_VALUE;
	}

	// the size the add-on asks for, within what makes sense here
	uint32 frames = data.request_playback_buffer_size;
	if (frames < AUDIO_MIN_FRAMES || frames > AUDIO_MAX_FRAMES)
		frames = AUDIO_DEFAULT_FRAMES;
	bool record = device->capture_enabled
		&& data.request_record_buffers >= AUDIO_BUFFER_COUNT
		&& data.request_record_channels >= AUDIO_CHANNELS
		&& data.record_buffers != NULL;

	apple_audio_stop(device);
	apple_audio_free_buffers(device);
	size_t bufferBytes = frames * apple_audio_frame_bytes(device);
	status_t status = admac_allocate(device, device->playback, bufferBytes);
	if (status != B_OK)
		return status;
	if (record && admac_allocate(device, device->record, bufferBytes) != B_OK)
		record = false;
	device->buffer_frames = frames;

	data.flags = B_MULTI_BUFFER_PLAYBACK | (record ? B_MULTI_BUFFER_RECORD : 0);
	data.return_playback_buffers = AUDIO_BUFFER_COUNT;
	data.return_playback_channels = AUDIO_CHANNELS;
	data.return_playback_buffer_size = frames;
	data.return_record_buffers = record ? AUDIO_BUFFER_COUNT : 0;
	data.return_record_channels = record ? AUDIO_CHANNELS : 0;
	data.return_record_buffer_size = record ? frames : 0;

	status = hand_out_buffers(device->playback, data.playback_buffers, frames);
	if (status == B_OK && record)
		status = hand_out_buffers(device->record, data.record_buffers, frames);
	if (status == B_OK)
		status = user_memcpy(userData, &data, sizeof(data));
	if (status != B_OK)
		apple_audio_free_buffers(device);
	return status;
}


/*!	Starts the stream with the first exchange, waits for the next buffer
	the controller finishes, and tells which one that was: the add-on fills
	it while the other one plays.
*/
static status_t
buffer_exchange(audio_device* device, multi_buffer_info* userInfo)
{
	multi_buffer_info info;
	if (user_memcpy(&info, userInfo, sizeof(info)) != B_OK)
		return B_BAD_ADDRESS;

	{
		MutexLocker locker(device->lock);
		status_t status = apple_audio_start(device);
		if (status != B_OK)
			return status;
	}

	status_t status = acquire_sem_etc(device->buffer_sem, 1,
		B_CAN_INTERRUPT | B_RELATIVE_TIMEOUT, 500000);
	if (status == B_TIMED_OUT) {
		ERROR("no buffer finished for 0.5 s (%" B_PRId64 " frames so far, "
			"%" B_PRId32 " ring errors)\n", device->playback.frames,
			device->playback.ring_errors);
	}
	if (status != B_OK)
		return status;
	if (!device->running)
		return B_INTERRUPTED;

	InterruptsSpinLocker locker(device->stream_lock);
	info.flags = B_MULTI_BUFFER_PLAYBACK;
	info.playback_buffer_cycle = device->playback.done_buffer;
	info.played_frames_count = device->playback.frames;
	info.played_real_time = device->playback.real_time;
	info.record_buffer_cycle = -1;
	if (device->capturing && device->record.first_done) {
		info.flags |= B_MULTI_BUFFER_RECORD;
		info.record_buffer_cycle = device->record.done_buffer;
		info.recorded_frames_count = device->record.frames;
		info.recorded_real_time = device->record.real_time;
	}
	locker.Unlock();

	return user_memcpy(userInfo, &info, sizeof(info));
}


// #pragma mark - mixer


static status_t
list_mix_controls(audio_device* device, multi_mix_control_info* userData)
{
	multi_mix_control_info info;
	if (user_memcpy(&info, userData, sizeof(info)) != B_OK)
		return B_BAD_ADDRESS;

	multi_mix_control controls[6];
	memset(controls, 0, sizeof(controls));
	int32 count = 0;

	multi_mix_control* control = &controls[count++];
	control->id = CONTROL_OUTPUT_GROUP;
	control->flags = B_MULTI_MIX_GROUP;
	control->string = S_HEADPHONE;

	control = &controls[count++];
	control->id = CONTROL_VOLUME_LEFT;
	control->parent = CONTROL_OUTPUT_GROUP;
	control->flags = B_MULTI_MIX_GAIN;
	control->gain.min_gain = VOLUME_MIN;
	control->gain.max_gain = VOLUME_MAX;
	control->gain.granularity = 1.0f;
	control->string = S_VOLUME;

	control = &controls[count++];
	*control = controls[count - 2];
	control->id = CONTROL_VOLUME_RIGHT;
	control->master = CONTROL_VOLUME_LEFT;

	control = &controls[count++];
	control->id = CONTROL_MUTE;
	control->parent = CONTROL_OUTPUT_GROUP;
	control->flags = B_MULTI_MIX_ENABLE;
	control->string = S_MUTE;

	if (device->capture_enabled) {
		control = &controls[count++];
		control->id = CONTROL_INPUT_GROUP;
		control->flags = B_MULTI_MIX_GROUP;
		control->string = S_MIC;

		control = &controls[count++];
		control->id = CONTROL_MICROPHONE_GAIN;
		control->parent = CONTROL_INPUT_GROUP;
		control->flags = B_MULTI_MIX_GAIN;
		control->gain.min_gain = MICROPHONE_MIN;
		control->gain.max_gain = MICROPHONE_MAX;
		control->gain.granularity = 1.0f;
		control->string = S_GAIN;
	}

	if (info.control_count < count)
		count = info.control_count;
	if (count > 0 && (!IS_USER_ADDRESS(info.controls)
			|| user_memcpy(info.controls, controls,
				count * sizeof(multi_mix_control)) != B_OK)) {
		return B_BAD_ADDRESS;
	}
	info.control_count = count;
	return user_memcpy(userData, &info, sizeof(info));
}


static status_t
get_or_set_mix(audio_device* device, multi_mix_value_info* userData, bool set)
{
	multi_mix_value_info info;
	if (user_memcpy(&info, userData, sizeof(info)) != B_OK)
		return B_BAD_ADDRESS;
	if (info.item_count < 0 || info.item_count > 32
		|| (info.item_count > 0 && !IS_USER_ADDRESS(info.values))) {
		return B_BAD_VALUE;
	}

	MutexLocker locker(device->lock);
	bool volumeChanged = false;
	bool gainChanged = false;

	for (int32 i = 0; i < info.item_count; i++) {
		multi_mix_value value;
		if (user_memcpy(&value, &info.values[i], sizeof(value)) != B_OK)
			return B_BAD_ADDRESS;

		switch (value.id) {
			case CONTROL_VOLUME_LEFT:
			case CONTROL_VOLUME_RIGHT:
			{
				int32 channel = value.id == CONTROL_VOLUME_LEFT ? 0 : 1;
				if (set) {
					int32 dB = round_gain(value.gain);
					dB = max_c(min_c(dB, (int32)VOLUME_MAX),
						(int32)VOLUME_MIN);
					volumeChanged |= dB != device->volume[channel];
					device->volume[channel] = dB;
				} else
					value.gain = device->volume[channel];
				break;
			}
			case CONTROL_MUTE:
				if (set) {
					volumeChanged |= value.enable != device->mute;
					device->mute = value.enable;
				} else
					value.enable = device->mute;
				break;
			case CONTROL_MICROPHONE_GAIN:
				if (!device->capture_enabled)
					continue;
				if (set) {
					int32 dB = round_gain(value.gain);
					dB = max_c(min_c(dB, (int32)MICROPHONE_MAX),
						(int32)MICROPHONE_MIN);
					gainChanged |= dB != device->microphone_gain;
					device->microphone_gain = dB;
				} else
					value.gain = device->microphone_gain;
				break;
			default:
				continue;
		}

		if (!set && user_memcpy(&info.values[i], &value, sizeof(value))
				!= B_OK) {
			return B_BAD_ADDRESS;
		}
	}

	// the codec takes them while it runs; codec_start() applies them
	// otherwise
	if (volumeChanged && device->codec_clocked) {
		codec_apply_volume(device);
		codec_jack_changed(device);
	}
	if (gainChanged && device->codec_recording)
		codec_apply_microphone_gain(device);
	return B_OK;
}


// #pragma mark -


status_t
apple_audio_control(audio_device* device, uint32 op, void* buffer,
	size_t length)
{
	// the exchange waits for the hardware without the lock
	if (op == B_MULTI_BUFFER_EXCHANGE)
		return buffer_exchange(device, (multi_buffer_info*)buffer);

	switch (op) {
		case B_MULTI_GET_DESCRIPTION:
			return get_description(device, (multi_description*)buffer);
		case B_MULTI_GET_ENABLED_CHANNELS:
			return get_enabled_channels(device,
				(multi_channel_enable*)buffer);
		case B_MULTI_SET_ENABLED_CHANNELS:
			return B_OK;
		case B_MULTI_GET_GLOBAL_FORMAT:
			return get_global_format(device, (multi_format_info*)buffer);
		case B_MULTI_SET_GLOBAL_FORMAT:
			return set_global_format(device,
				(const multi_format_info*)buffer);
		case B_MULTI_GET_BUFFERS:
		{
			MutexLocker locker(device->lock);
			return get_buffers(device, (multi_buffer_list*)buffer);
		}
		case B_MULTI_BUFFER_FORCE_STOP:
		{
			MutexLocker locker(device->lock);
			apple_audio_stop(device);
			return B_OK;
		}
		case B_MULTI_LIST_MIX_CONTROLS:
			return list_mix_controls(device, (multi_mix_control_info*)buffer);
		case B_MULTI_GET_MIX:
			return get_or_set_mix(device, (multi_mix_value_info*)buffer,
				false);
		case B_MULTI_SET_MIX:
			return get_or_set_mix(device, (multi_mix_value_info*)buffer,
				true);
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
