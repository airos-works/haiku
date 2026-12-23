/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

#include "driver.h"
#include "i915_audio.h"

#include <syscalls.h>


static status_t
display_request(hda_controller* controller, i915_audio_request& request)
{
	return _kern_ioctl(controller->display_fd, I915_AUDIO_V1, &request,
		sizeof(request));
}


void
hda_close_display(hda_controller* controller)
{
	if (controller->display_fd >= 0) {
		_kern_close(controller->display_fd);
		controller->display_fd = -1;
	}
}


// Before resetting the HDA link, take the graphics audio power well and
// pulse the codec wake signal. Keep the file open to pin this instance of
// i915, but drop the power reference between probing and actual playback.
void
hda_open_display(hda_controller* controller)
{
	controller->display_fd = _kern_open(-1, "/dev/graphics/i915_drm_0",
		O_RDONLY, 0);
	if (controller->display_fd < 0)
		return;

	i915_audio_request request = {};
	request.operation = I915_AUDIO_ACQUIRE;
	status_t status = display_request(controller, request);
	if (status != B_OK) {
		dprintf("hda: i915 display audio unavailable: %s\n", strerror(status));
		hda_close_display(controller);
	}
}


void
hda_release_display(hda_controller* controller)
{
	if (controller->display_fd >= 0) {
		i915_audio_request request = {};
		request.operation = I915_AUDIO_RELEASE;
		display_request(controller, request);
	}
}


// Tiger Lake's vendor node 2 enables all converters and DP 1.2. Set
// these bits before powering up the function, including after power loss.
void
hda_enable_display_pins(hda_codec* codec)
{
	uint32 value;
	if (hda_verb_read(codec, 2, 0xf8100, &value) == B_OK && value != UINT32_MAX
		&& (value & 3) != 3)
		hda_verb_write(codec, 2, 0x78100, (value & 0xff) | 3);
}


static void
disconnect_pin(hda_audio_group* group)
{
	if (group->display_pin == 0)
		return;

	hda_codec* codec = group->codec;
	hda_verb_write(codec, group->display_pin,
		VID_SET_DATA_ISLAND_PACKET_XMITCTRL, 0);
	hda_verb_write(codec, group->display_pin, VID_SET_PIN_WIDGET_CONTROL, 0);
	hda_verb_write(codec, group->playback_stream->io_widgets[0],
		VID_SET_CONVERTER_STREAM_CHANNEL, 0);
	group->display_pin = 0;
}


void
hda_stop_display(hda_audio_group* group)
{
	disconnect_pin(group);
	hda_release_display(group->codec->controller);
}


static status_t
connect_pin(hda_audio_group* group, hda_widget* pin, bool displayPort)
{
	hda_codec* codec = group->codec;
	hda_stream* stream = group->playback_stream;
	uint32 converter = stream->io_widgets[0];
	uint32 nid = pin->node_id;
	uint32 mux = 0;
	while (mux < pin->num_inputs && pin->inputs[mux] != converter)
		mux++;
	if (mux == pin->num_inputs)
		return B_BAD_VALUE;

	hda_enable_display_pins(codec);
	corb_t power[] = {
		MAKE_VERB(codec->addr, group->widget.node_id, VID_SET_POWER_STATE, 0),
		MAKE_VERB(codec->addr, converter, VID_SET_POWER_STATE, 0),
		MAKE_VERB(codec->addr, nid, VID_SET_POWER_STATE, 0)
	};
	status_t status = hda_send_verbs(codec, power, NULL, B_COUNT_OF(power));
	if (status != B_OK)
		return status;
	snooze(1000);
	if ((pin->capabilities.audio & AUDIO_CAP_OUTPUT_AMPLIFIER) != 0) {
		status = hda_verb_write(codec, nid, VID_SET_AMPLIFIER_GAIN_MUTE,
			AMP_SET_OUTPUT | AMP_SET_LEFT_CHANNEL | AMP_SET_RIGHT_CHANNEL);
		if (status != B_OK)
			return status;
	}

	// Select device zero (single stream). Left and right occupy slots
	// zero and one. Disable the remaining six slots with channel 0xf.
	corb_t setup[] = {
		MAKE_VERB(codec->addr, nid, 0x73500, 0),
		MAKE_VERB(codec->addr, nid, VID_SET_CONNECTION_SELECT, mux),
		MAKE_VERB(codec->addr, nid, VID_SET_PIN_WIDGET_CONTROL, (uint32)PIN_ENABLE_OUTPUT),
		MAKE_VERB(codec->addr, converter, VID_SET_CONVERTER_CHANNEL_COUNT, 1),
		MAKE_VERB(codec->addr, converter, VID_SET_DIGITAL_CONVERTER_CONTROL1,
			DIGITAL_CONVERTER_ENABLE),
		MAKE_VERB(codec->addr, converter, VID_SET_CONVERTER_FORMAT, stream->format),
		MAKE_VERB(codec->addr, converter, VID_SET_CONVERTER_STREAM_CHANNEL,
			stream->id << 4)
	};
	status = hda_send_verbs(codec, setup, NULL, B_COUNT_OF(setup));
	if (status != B_OK)
		return status;

	corb_t slots[8];
	for (unsigned i = 0; i < B_COUNT_OF(slots); i++) {
		slots[i] = MAKE_VERB(codec->addr, nid, VID_SET_ASP_CHANNEL_MAPPING,
			((i < 2 ? i : 15) << 4) | i);
	}
	status = hda_send_verbs(codec, slots, NULL, B_COUNT_OF(slots));
	if (status != B_OK)
		return status;

	// Audio InfoFrame, two channels, refer to stream header for format.
	// DP uses an SDP header. HDMI includes a checksum before the payload.
	uint8 packet[14] = {0x84, 0x01, 0x0a, 0x70, 1};
	if (displayPort) {
		packet[1] = 0x1b;
		packet[2] = 0x44;
		packet[3] = 1;
		packet[4] = 0;
	}
	corb_t data[16];
	data[0] = MAKE_VERB(codec->addr, nid, VID_SET_DATA_ISLAND_PACKET_XMITCTRL, 0);
	data[1] = MAKE_VERB(codec->addr, nid, VID_SET_DATA_ISLAND_PACKET_INDEX, 0);
	for (unsigned i = 0; i < sizeof(packet); i++)
		data[i + 2] = MAKE_VERB(codec->addr, nid, VID_SET_DATA_ISLAND_PACKET_DATA,
			packet[i]);
	status = hda_send_verbs(codec, data, NULL, B_COUNT_OF(data));
	if (status != B_OK)
		return status;

	hda_verb_write(codec, nid, VID_SET_DATA_ISLAND_PACKET_INDEX, 0);
	return hda_verb_write(codec, nid, VID_SET_DATA_ISLAND_PACKET_XMITCTRL, 0xc0);
}


status_t
hda_route_display(hda_audio_group* group, bool starting)
{
	bigtime_t now = system_time();
	if (!starting && now < group->next_display_check)
		return B_OK;
	group->next_display_check = now + 500000;

	hda_controller* controller = group->codec->controller;
	i915_audio_request request = {};

	// Tiger Lake's physical DDI number indexes this pin table. The DRM
	// connector number (e.g. DP-2) is unrelated to the port number.
	static const uint8 pins[] = {4, 6, 8, 10, 11, 12, 13, 14, 15};
	request.operation = I915_AUDIO_SINK;
	// Query cached ELD without powering up an unplugged port. Recheck
	// after acquiring power in case a modeset changed the active port.
	status_t status = display_request(controller, request);
	if (status != B_OK || request.port >= B_COUNT_OF(pins)) {
		// Keep DMA and the media time source ticking across unplug.
		if (group->display_pin != 0)
			hda_stop_display(group);
		return B_OK;
	}
	if (pins[request.port] == group->display_pin && !starting)
		return B_OK;

	disconnect_pin(group);
	request.operation = I915_AUDIO_ACQUIRE;
	status = display_request(controller, request);
	if (status != B_OK)
		return status;

	request.operation = I915_AUDIO_SINK;
	request.rate = 48000;
	status = display_request(controller, request);
	if (status != B_OK || request.port >= B_COUNT_OF(pins)
		|| request.eld_size < 20 || request.eld_size > sizeof(request.eld)) {
		hda_release_display(controller);
		return B_OK;
	}

	uint32 nid = pins[request.port];
	hda_widget* pin = hda_audio_group_get_widget(group, nid);
	if (pin == NULL || pin->type != WT_PIN_COMPLEX
		|| !PIN_CAP_IS_OUTPUT(pin->d.pin.capabilities)) {
		hda_release_display(controller);
		return B_BAD_VALUE;
	}

	group->display_pin = nid;
	bool dp = ((request.eld[5] >> 2) & 3) == 1;
	status = connect_pin(group, pin, dp);
	if (status != B_OK) {
		hda_stop_display(group);
		return status;
	}
	int length = min_c(request.eld[4] & 31, request.eld_size - 20);
	dprintf("hda: i915 %s port %u, pin %#" B_PRIx32 ", converter %#" B_PRIx32
		", 48 kHz stereo to %.*s\n", dp ? "DP" : "HDMI", request.port, nid,
		group->playback_stream->io_widgets[0], length, (char*)request.eld + 20);
	return B_OK;
}
