/*
 *	Driver for USB Audio Device Class devices.
 *	Copyright (c) 2009-13 S.Zharski <imker@gmx.li>
 *	Distributed under the terms of the MIT license.
 *
 */


// (the kernel's lock.h before Device.h: Debug.h, which it brings in, has its
// own ASSERT)
#include <AutoLock.h>
#include <lock.h>

#include "Device.h"

#include <kernel.h>
#include <usb/USB_audio.h>

#include "Driver.h"
#include "Settings.h"


// A buffer is 48 ms at most: this long without one, the transfers stopped.
static const bigtime_t kBufferExchangeTimeout = 1000000;


/*!	The device's product string, as the name of its audio device: "USB Audio"
	tells a webcam's microphone from a DAC by nothing.
*/
static void
get_product_name(usb_device device, uint8 index, char* name, size_t size)
{
	strlcpy(name, "USB Audio", size);
	if (index == 0)
		return;

	uint8 buffer[256];
	size_t length = 0;
	if (gUSBModule->get_descriptor(device, USB_DESCRIPTOR_STRING, 0, 0, buffer,
			sizeof(buffer), &length) != B_OK || length < 4) {
		return;
	}
	uint16 language = buffer[2] | buffer[3] << 8;
	if (gUSBModule->get_descriptor(device, USB_DESCRIPTOR_STRING, index,
			language, buffer, sizeof(buffer), &length) != B_OK || length < 4) {
		return;
	}
	length = min_c(length, (size_t)buffer[0]);

	// UTF-16 to UTF-8
	size_t used = 0;
	for (size_t i = 2; i + 1 < length; i += 2) {
		uint16 c = buffer[i] | buffer[i + 1] << 8;
		char utf8[3];
		size_t bytes;
		if (c >= 0xd800 && c < 0xe000) {
			// (a surrogate: not in a device name)
			utf8[0] = '?';
			bytes = 1;
		} else if (c < 0x80) {
			utf8[0] = c;
			bytes = 1;
		} else if (c < 0x800) {
			utf8[0] = 0xc0 | c >> 6;
			utf8[1] = 0x80 | (c & 0x3f);
			bytes = 2;
		} else {
			utf8[0] = 0xe0 | c >> 12;
			utf8[1] = 0x80 | ((c >> 6) & 0x3f);
			utf8[2] = 0x80 | (c & 0x3f);
			bytes = 3;
		}
		if (c == 0 || used + bytes >= size)
			break;
		memcpy(name + used, utf8, bytes);
		used += bytes;
	}
	while (used > 0 && name[used - 1] == ' ')
		used--;
	if (used == 0) {
		strlcpy(name, "USB Audio", size);
		return;
	}
	name[used] = '\0';
}


Device::Device(usb_device device)
	:
	fStatus(B_ERROR),
	fOpen(false),
	fRemoved(false),
	fDevice(device),
	fNonBlocking(false),
	fAudioControl(this),
	fBuffersReadySem(-1),
	fStreamLock(NULL)
{
	strlcpy(fName, "USB Audio", sizeof(fName));

	fStreamLock = new(std::nothrow) mutex;
	if (fStreamLock == NULL)
		return;
	mutex_init(fStreamLock, DRIVER_NAME " streams");

	const usb_device_descriptor* deviceDescriptor
		= gUSBModule->get_device_descriptor(device);

	if (deviceDescriptor == NULL) {
		TRACE(ERR, "Error of getting USB device descriptor.\n");
		return;
	}

	fVendorID = deviceDescriptor->vendor_id;
	fProductID = deviceDescriptor->product_id;
	fUSBVersion = deviceDescriptor->usb_version;

	fBuffersReadySem = create_sem(0, DRIVER_NAME "_buffers_ready");
	if (fBuffersReadySem < B_OK) {
		TRACE(ERR, "Error of creating ready "
			"buffers semaphore:%#010x\n", fBuffersReadySem);
		return;
	}

	if (_SetupEndpoints() != B_OK)
		return;

	// The driver is offered every USB device; ask for the product string
	// only once the device has shown it is an audio device, so hubs,
	// keyboards and the like get no string requests from us.
	get_product_name(device, deviceDescriptor->product, fName, sizeof(fName));

	// must be set in derived class constructor
	fStatus = B_OK;
}


Device::~Device()
{
	for (Vector<Stream*>::Iterator I = fStreams.Begin();
			I != fStreams.End(); I++)
		delete *I;

	fStreams.MakeEmpty();

	if (fBuffersReadySem > B_OK)
		delete_sem(fBuffersReadySem);
	if (fStreamLock != NULL) {
		mutex_destroy(fStreamLock);
		delete fStreamLock;
	}
}


status_t
Device::Open(uint32 flags)
{
	if (fOpen)
		return B_BUSY;
	if (fRemoved)
		return B_ERROR;

	status_t result = StartDevice();
	if (result != B_OK)
		return result;

	// TODO: are we need this???
	fNonBlocking = (flags & O_NONBLOCK) == O_NONBLOCK;
	fOpen = true;
	return result;
}


status_t
Device::Close()
{
	if (fRemoved) {
		fOpen = false;
		return B_OK;
	}

	{
		MutexLocker streamLocker(*fStreamLock);
		for (int i = 0; i < fStreams.Count(); i++)
			fStreams[i]->Stop();
	}

	fOpen = false;

	return StopDevice();
}


status_t
Device::Free()
{
	return B_OK;
}


status_t
Device::Read(uint8* buffer, size_t* numBytes)
{
	*numBytes = 0;
	return B_IO_ERROR;
}


status_t
Device::Write(const uint8* buffer, size_t* numBytes)
{
	*numBytes = 0;
	return B_IO_ERROR;
}


status_t
Device::Control(uint32 op, void* buffer, size_t length)
{
	// What starts, stops or rebuilds the streams' buffers must not run while
	// another thread does the same, or while the buffer exchange starts them
	// or reads them: a format change would free buffers that are being
	// queued. (B_MULTI_BUFFER_EXCHANGE locks for itself, but not while it
	// waits.)
	switch (op) {
		case B_MULTI_SET_GLOBAL_FORMAT:
		case B_MULTI_GET_GLOBAL_FORMAT:
		case B_MULTI_GET_ENABLED_CHANNELS:
		case B_MULTI_SET_ENABLED_CHANNELS:
		case B_MULTI_GET_BUFFERS:
		case B_MULTI_BUFFER_FORCE_STOP:
		{
			MutexLocker streamLocker(*fStreamLock);
			return _Control(op, buffer, length);
		}
		default:
			return _Control(op, buffer, length);
	}
}


status_t
Device::_Control(uint32 op, void* buffer, size_t length)
{
	switch (op) {
		case B_MULTI_GET_DESCRIPTION:
		{
			// _MultiGetDescription() copies the channel entries straight to
			// the caller's array, as many as it asked for, so that array
			// must be in user space.
			multi_description description;
			if (user_memcpy(&description, buffer, sizeof(multi_description))
					!= B_OK)
				return B_BAD_ADDRESS;
			if (description.request_channel_count > 0
					&& !IS_USER_ADDRESS(description.channels))
				return B_BAD_ADDRESS;

			status_t status = _MultiGetDescription(&description);
			if (status != B_OK)
				return status;

			return user_memcpy(buffer, &description, sizeof(multi_description));
		}
		case B_MULTI_GET_EVENT_INFO:
			TRACE(ERR, "B_MULTI_GET_EVENT_INFO n/i\n");
			return B_ERROR;

		case B_MULTI_SET_EVENT_INFO:
			TRACE(ERR, "B_MULTI_SET_EVENT_INFO n/i\n");
			return B_ERROR;

		case B_MULTI_GET_EVENT:
			TRACE(ERR, "B_MULTI_GET_EVENT n/i\n");
			return B_ERROR;

		case B_MULTI_GET_ENABLED_CHANNELS:
		case B_MULTI_SET_ENABLED_CHANNELS:
		{
			multi_channel_enable enable;
			if (user_memcpy(&enable, buffer, sizeof(enable)) != B_OK
					|| !IS_USER_ADDRESS(enable.enable_bits)) {
				return B_BAD_ADDRESS;
			}

			// The streams set or test one bit per channel, numbered across
			// all of them, and the caller's array holds a bit for each of
			// those channels. Bounce through a buffer of that size: a fixed
			// one is overrun on a device with more channels than it holds.
			size_t size = _EnableBitsSize();
			uchar* bits = (uchar*)calloc(1, max_c(size, 1));
			if (bits == NULL)
				return B_NO_MEMORY;

			uchar* userBits = enable.enable_bits;
			status_t status = B_OK;
			if (op == B_MULTI_SET_ENABLED_CHANNELS
					&& user_memcpy(bits, userBits, size) != B_OK)
				status = B_BAD_ADDRESS;

			if (status == B_OK) {
				enable.enable_bits = bits;
				status = op == B_MULTI_GET_ENABLED_CHANNELS
					? _MultiGetEnabledChannels(&enable)
					: _MultiSetEnabledChannels(&enable);
				enable.enable_bits = userBits;
			}

			if (status == B_OK && (user_memcpy(userBits, bits, size) != B_OK
					|| user_memcpy(buffer, &enable, sizeof(enable)) != B_OK))
				status = B_BAD_ADDRESS;

			free(bits);
			return status;
		}
		case B_MULTI_GET_GLOBAL_FORMAT:
		{
			multi_format_info info;
			if (user_memcpy(&info, buffer, sizeof(multi_format_info)) != B_OK)
				return B_BAD_ADDRESS;

			status_t status = _MultiGetGlobalFormat(&info);
			if (status != B_OK)
				return status;
			if (user_memcpy(buffer, &info, sizeof(multi_format_info)) != B_OK)
				return B_BAD_ADDRESS;
			return B_OK;
		}
		case B_MULTI_SET_GLOBAL_FORMAT:
		{
			multi_format_info info;
			if (user_memcpy(&info, buffer, sizeof(multi_format_info)) != B_OK)
				return B_BAD_ADDRESS;

			status_t status = _MultiSetGlobalFormat(&info);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &info, sizeof(multi_format_info));
		}
		case B_MULTI_GET_CHANNEL_FORMATS:
			TRACE(ERR, "B_MULTI_GET_CHANNEL_FORMATS n/i\n");
			return B_ERROR;

		case B_MULTI_SET_CHANNEL_FORMATS:
			TRACE(ERR, "B_MULTI_SET_CHANNEL_FORMATS n/i\n");
			return B_ERROR;

		case B_MULTI_GET_MIX:
		case B_MULTI_SET_MIX: {
			multi_mix_value_info info;
			if (user_memcpy(&info, buffer, sizeof(multi_mix_value_info)) != B_OK)
				return B_BAD_ADDRESS;

			// item_count comes from the caller: bound it, and keep the
			// values off the kernel stack.
			if (info.item_count < 0 || info.item_count > kMaxMixItems)
				return B_BAD_VALUE;
			if (info.item_count == 0)
				return B_OK;

			multi_mix_value* originalValues = info.values;
			size_t mixValueSize = info.item_count * sizeof(multi_mix_value);
			if (!IS_USER_ADDRESS(originalValues))
				return B_BAD_ADDRESS;
			multi_mix_value* values = (multi_mix_value*)malloc(mixValueSize);
			if (values == NULL)
				return B_NO_MEMORY;
			if (user_memcpy(values, originalValues, mixValueSize) != B_OK) {
				free(values);
				return B_BAD_ADDRESS;
			}
			info.values = values;

			status_t status;
			if (op == B_MULTI_GET_MIX)
				status = _MultiGetMix(&info);
			else
				status = _MultiSetMix(&info);
			// the multi_mix_value_info is not modified
			if (status == B_OK
				&& user_memcpy(originalValues, values, mixValueSize) != B_OK)
				status = B_BAD_ADDRESS;
			free(values);
			return status;
		}

		case B_MULTI_LIST_MIX_CHANNELS:
			TRACE(ERR, "B_MULTI_LIST_MIX_CHANNELS n/i\n");
			return B_ERROR;

		case B_MULTI_LIST_MIX_CONTROLS:
		{
			multi_mix_control_info info;
			multi_mix_control* original_controls;
			size_t allocSize;
			multi_mix_control *controls;

			if (user_memcpy(&info, buffer, sizeof(multi_mix_control_info))
				!= B_OK) {
				return B_BAD_ADDRESS;
			}

			if (info.control_count < 0 || info.control_count > kMaxMixItems)
				return B_BAD_VALUE;

			original_controls = info.controls;
			allocSize = sizeof(multi_mix_control) * info.control_count;
			controls = (multi_mix_control *)malloc(allocSize);
			if (controls == NULL)
				return B_NO_MEMORY;

			if (!IS_USER_ADDRESS(info.controls)
				|| user_memcpy(controls, info.controls, allocSize) < B_OK) {
				free(controls);
				return B_BAD_ADDRESS;
			}
			info.controls = controls;

			status_t status = _MultiListMixControls(&info);
			if (status != B_OK) {
				free(controls);
				return status;
			}

			info.controls = original_controls;
			status = user_memcpy(info.controls, controls, allocSize);
			if (status == B_OK) {
				status = user_memcpy(buffer, &info,
					sizeof(multi_mix_control_info));
			}
			if (status != B_OK)
				status = B_BAD_ADDRESS;
			free(controls);
			return status;
		}
		case B_MULTI_LIST_MIX_CONNECTIONS:
			TRACE(ERR, "B_MULTI_LIST_MIX_CONNECTIONS n/i\n");
			return B_ERROR;

		case B_MULTI_GET_BUFFERS:
			// Fill out the struct for the first time; doesn't start anything.
		{
			multi_buffer_list list;
			if (user_memcpy(&list, buffer, sizeof(multi_buffer_list)) != B_OK)
				return B_BAD_ADDRESS;
			buffer_desc **original_playback_descs = list.playback_buffers;
			buffer_desc **original_record_descs = list.record_buffers;

			// The row pointer arrays live on the kernel stack and their
			// sizes come from the caller: bound them. The streams fill
			// kSamplesBufferCount rows at most.
			if (list.request_playback_buffers < 0
				|| list.request_record_buffers < 0)
				return B_BAD_VALUE;
			int32 originalPlaybackRequest = list.request_playback_buffers;
			int32 originalRecordRequest = list.request_record_buffers;
			list.request_playback_buffers = min_c(
				list.request_playback_buffers, kMaxRequestBuffers);
			list.request_record_buffers = min_c(
				list.request_record_buffers, kMaxRequestBuffers);

			buffer_desc *playback_descs[kMaxRequestBuffers];
			buffer_desc *record_descs[kMaxRequestBuffers];

			if (!IS_USER_ADDRESS(list.playback_buffers)
				|| user_memcpy(playback_descs, list.playback_buffers,
					sizeof(buffer_desc*) * list.request_playback_buffers)
					< B_OK
				|| !IS_USER_ADDRESS(list.record_buffers)
				|| user_memcpy(record_descs, list.record_buffers,
					sizeof(buffer_desc*) * list.request_record_buffers)
					< B_OK) {
				return B_BAD_ADDRESS;
			}

			list.playback_buffers = playback_descs;
			list.record_buffers = record_descs;
			status_t status = _MultiGetBuffers(&list);
			if (status != B_OK)
				return status;

			list.playback_buffers = original_playback_descs;
			list.record_buffers = original_record_descs;
			int32 playbackCount = list.request_playback_buffers;
			int32 recordCount = list.request_record_buffers;
			list.request_playback_buffers = originalPlaybackRequest;
			list.request_record_buffers = originalRecordRequest;

			if (user_memcpy(buffer, &list, sizeof(multi_buffer_list)) < B_OK
				|| user_memcpy(original_playback_descs, playback_descs,
					sizeof(buffer_desc*) * playbackCount) < B_OK
				|| user_memcpy(original_record_descs, record_descs,
					sizeof(buffer_desc*) * recordCount) < B_OK) {
				status = B_BAD_ADDRESS;
			}

			return status;
		}

		case B_MULTI_SET_BUFFERS:
			// Set what buffers to use, if the driver supports soft buffers.
			TRACE(ERR, "B_MULTI_SET_BUFFERS n/i\n");
			return B_ERROR; /* we do not support soft buffers */

		case B_MULTI_SET_START_TIME:
			// When to actually start
			TRACE(ERR, "B_MULTI_SET_START_TIME n/i\n");
			return B_ERROR;

		case B_MULTI_BUFFER_EXCHANGE:
			// stop and go are derived from this being called
			return _MultiBufferExchange((multi_buffer_info*)buffer);

		case B_MULTI_BUFFER_FORCE_STOP:
			// force stop of playback, nothing in data
			return _MultiBufferForceStop();

		default:
			TRACE(ERR, "Unhandled IOCTL catched: %#010x\n", op);
	}

	return B_DEV_INVALID_IOCTL;
}


void
Device::Removed()
{
	fRemoved = true;

	for (int i = 0; i < fStreams.Count(); i++)
		fStreams[i]->OnRemove();

	// a buffer exchange waiting for buffers that will never come
	release_sem(fBuffersReadySem);
}


/*!	Before an unplugged device is deleted at its free: devfs disconnects
	its users when it goes, while one may still write into its buffers.
*/
void
Device::OrphanBuffers()
{
	for (int i = 0; i < fStreams.Count(); i++)
		fStreams[i]->OrphanBuffers();
}


status_t
Device::SetupDevice(bool deviceReplugged)
{
	return B_OK;
}


status_t
Device::_MultiGetDescription(multi_description* multiDescription)
{
	multi_description Description;
	if (user_memcpy(&Description, multiDescription,
			sizeof(multi_description)) != B_OK)
		return B_BAD_ADDRESS;

	Description.interface_version = B_CURRENT_INTERFACE_VERSION;
	Description.interface_minimum = B_CURRENT_INTERFACE_VERSION;

	strlcpy(Description.friendly_name, fName,
		sizeof(Description.friendly_name));

	strlcpy(Description.vendor_info, "S.Zharski",
		sizeof(Description.vendor_info));

	Description.output_channel_count = 0;
	Description.input_channel_count = 0;
	Description.output_bus_channel_count = 0;
	Description.input_bus_channel_count = 0;
	Description.aux_bus_channel_count = 0;

	Description.output_rates = 0;
	Description.input_rates = 0;

	Description.min_cvsr_rate = 0;
	Description.max_cvsr_rate = 0;

	Description.output_formats = 0;
	Description.input_formats = 0;
	Description.lock_sources = B_MULTI_LOCK_INTERNAL;
	Description.timecode_sources = 0;
	Description.interface_flags = 0;
	Description.start_latency = 3000;

	Description.control_panel[0] = '\0';

	Vector<multi_channel_info> Channels;

	// channels (USB I/O terminals) are already in fStreams in outputs->inputs order.
	for (int i = 0; i < fStreams.Count(); i++) {
		Vector<_AudioControl*> USBTerminal;
		USBTerminal.PushBack(fAudioControl.Find(fStreams[i]->TerminalLink()));

		fAudioControl.GetChannelsDescription(Channels, &Description, USBTerminal,
			fStreams[i]->IsInput(), fStreams[i]->ChannelCount());
		fStreams[i]->GetFormatsAndRates(&Description);
	}

	// Streams that cannot run at different rates get one "Input & Output"
	// rate in the media node (B_SR_SAME_AS_INPUT, as ice1712 does): with two,
	// the last one set would win. That is streams on one USB Audio 2.0 clock,
	// and those that can only run at one rate, the same in both directions
	// (a USB Audio 1.0 device has no clock descriptors to tell).
	uint8 inputClock = 0;
	uint8 outputClock = 0;
	for (int i = 0; i < fStreams.Count(); i++) {
		if (!fStreams[i]->IsUAC2())
			continue;
		if (fStreams[i]->IsInput())
			inputClock = fStreams[i]->_ClockID();
		else
			outputClock = fStreams[i]->_ClockID();
	}
	if (inputClock != 0 && inputClock == outputClock) {
		uint32 common = Description.input_rates & Description.output_rates;
		if (common != 0) {
			Description.input_rates = common;
			Description.output_rates = common | B_SR_SAME_AS_INPUT;
		} else {
			TRACE(ERR, "Input and output on clock %d have no rate in common "
				"(%#" B_PRIx32 ", %#" B_PRIx32 ")\n", inputClock,
				Description.input_rates, Description.output_rates);
		}
	} else if (Description.input_rates != 0
		&& Description.input_rates == Description.output_rates
		&& (Description.input_rates & (Description.input_rates - 1)) == 0) {
		Description.output_rates |= B_SR_SAME_AS_INPUT;
	}

	fAudioControl.GetBusChannelsDescription(Channels, &Description);

	// Description.request_channel_count = channels + bus_channels;

	TraceMultiDescription(&Description, Channels);

	if (user_memcpy(multiDescription, &Description,
			sizeof(multi_description)) != B_OK)
		return B_BAD_ADDRESS;

	// Hand out as many entries as the caller has room for. The counts above
	// still describe every channel, so a caller that asked for too few can
	// see that and ask again.
	int32 copyCount = min_c(Channels.Count(),
		max_c(Description.request_channel_count, 0));
	if (copyCount > 0 && user_memcpy(Description.channels, &Channels[0],
			sizeof(multi_channel_info) * copyCount) != B_OK)
		return B_BAD_ADDRESS;

	return B_OK;
}


void
Device::TraceMultiDescription(multi_description* Description,
		Vector<multi_channel_info>& Channels)
{
	TRACE(API, "interface_version:%d\n", Description->interface_version);
	TRACE(API, "interface_minimum:%d\n", Description->interface_minimum);
	TRACE(API, "friendly_name:%s\n", Description->friendly_name);
	TRACE(API, "vendor_info:%s\n", Description->vendor_info);
	TRACE(API, "output_channel_count:%d\n", Description->output_channel_count);
	TRACE(API, "input_channel_count:%d\n", Description->input_channel_count);
	TRACE(API, "output_bus_channel_count:%d\n",
		Description->output_bus_channel_count);
	TRACE(API, "input_bus_channel_count:%d\n",
		Description->input_bus_channel_count);
	TRACE(API, "aux_bus_channel_count:%d\n", Description->aux_bus_channel_count);
	TRACE(API, "output_rates:%#08x\n", Description->output_rates);
	TRACE(API, "input_rates:%#08x\n", Description->input_rates);
	TRACE(API, "min_cvsr_rate:%f\n", Description->min_cvsr_rate);
	TRACE(API, "max_cvsr_rate:%f\n", Description->max_cvsr_rate);
	TRACE(API, "output_formats:%#08x\n", Description->output_formats);
	TRACE(API, "input_formats:%#08x\n", Description->input_formats);
	TRACE(API, "lock_sources:%d\n", Description->lock_sources);
	TRACE(API, "timecode_sources:%d\n", Description->timecode_sources);
	TRACE(API, "interface_flags:%#08x\n", Description->interface_flags);
	TRACE(API, "start_latency:%d\n", Description->start_latency);
	TRACE(API, "control_panel:%s\n", Description->control_panel);

	// multi_channel_info* Channels = Description->channels;
	// for (int i = 0; i < Description->request_channel_count; i++) {
	for (int i = 0; i < Channels.Count(); i++) {
		TRACE(API, " channel_id:%d\n", Channels[i].channel_id);
		TRACE(API, "  kind:%#02x\n", Channels[i].kind);
		TRACE(API, "  designations:%#08x\n", Channels[i].designations);
		TRACE(API, "  connectors:%#08x\n", Channels[i].connectors);
	}

	TRACE(API, "request_channel_count:%d\n\n",
		Description->request_channel_count);
}


// Bytes in a multi_channel_enable bitmap for this device: one bit for each
// channel of each stream, numbered in stream order, as
// Stream::GetEnabledChannels() and SetEnabledChannels() count them.
size_t
Device::_EnableBitsSize()
{
	size_t channels = 0;
	for (int i = 0; i < fStreams.Count(); i++)
		channels += fStreams[i]->DescribedChannels();

	return (channels + 7) / 8;
}


status_t
Device::_MultiGetEnabledChannels(multi_channel_enable* Enable)
{
	status_t status = B_OK;

	Enable->lock_source = B_MULTI_LOCK_INTERNAL;

	uint32 offset = 0;
	for (int i = 0; i < fStreams.Count() && status == B_OK; i++)
		status = fStreams[i]->GetEnabledChannels(offset, Enable);

	return status;
}


status_t
Device::_MultiSetEnabledChannels(multi_channel_enable* Enable)
{
	status_t status = B_OK;
	uint32 offset = 0;
	for (int i = 0; i < fStreams.Count() && status == B_OK; i++)
		status = fStreams[i]->SetEnabledChannels(offset, Enable);

	return status;
}


status_t
Device::_MultiGetGlobalFormat(multi_format_info* Format)
{
	status_t status = B_OK;

	Format->output_latency = 0;
	Format->input_latency = 0;
	Format->timecode_kind = 0;

	// uint32 offset = 0;
	for (int i = 0; i < fStreams.Count() && status == B_OK; i++)
		status = fStreams[i]->GetGlobalFormat(Format);

	return status;
}


status_t
Device::_MultiSetGlobalFormat(multi_format_info* Format)
{
	status_t status = B_OK;

	TRACE(API, "output_latency:%lld\n", Format->output_latency);
	TRACE(API, "input_latency:%lld\n",  Format->input_latency);
	TRACE(API, "timecode_kind:%#08x\n", Format->timecode_kind);

	// uint32 offset = 0;
	for (int i = 0; i < fStreams.Count() && status == B_OK; i++)
		status = fStreams[i]->SetGlobalFormat(Format);

	return status;
}


status_t
Device::_MultiGetBuffers(multi_buffer_list* List)
{
	status_t status = B_OK;

	TRACE(API, "info_size:%d\n"
	"request_playback_buffers:%d\n"
	"request_playback_channels:%d\n"
	"request_playback_buffer_size:%d\n"
	"request_record_buffers:%d\n"
	"request_record_channels:%d\n"
	"request_record_buffer_size:%d\n",
		List->info_size,
		List->request_playback_buffers,
		List->request_playback_channels,
		List->request_playback_buffer_size,
		List->request_record_buffers,
		List->request_record_channels,
		List->request_record_buffer_size);

	List->flags = 0;
	List->return_playback_channels = 0;
	List->return_record_channels = 0;

	for (int i = 0; i < fStreams.Count() && status == B_OK; i++)
		status = fStreams[i]->GetBuffers(List);

	TRACE(API, "flags:%#x\n"
	"return_playback_buffers:%d\n"
	"return_playback_channels:%d\n"
	"return_playback_buffer_size:%d\n"
	"return_record_buffers:%d\n"
	"return_record_channels:%d\n"
	"return_record_buffer_size:%d\n",
		List->flags,
		List->return_playback_buffers,
		List->return_playback_channels,
		List->return_playback_buffer_size,
		List->return_record_buffers,
		List->return_record_channels,
		List->return_record_buffer_size);

#if 0
	TRACE(API, "playback buffers\n");
	for (int32_t b = 0; b <  List->return_playback_buffers; b++)
		for (int32 c = 0; c < List->return_playback_channels; c++)
			TRACE(API, "%d:%d %08x:%d\n", b, c, List->playback_buffers[b][c].base,
				List->playback_buffers[b][c].stride);

	TRACE(API, "record buffers:\n");
	for (int32_t b = 0; b <  List->return_record_buffers; b++)
		for (int32 c = 0; c < List->return_record_channels; c++)
			TRACE(API, "%d:%d %08x:%d\n", b, c, List->record_buffers[b][c].base,
				List->record_buffers[b][c].stride);
#endif
	return B_OK;
}


status_t
Device::_MultiBufferExchange(multi_buffer_info* multiInfo)
{
	multi_buffer_info Info;
	if (!IS_USER_ADDRESS(multiInfo)
		|| user_memcpy(&Info, multiInfo, sizeof(multi_buffer_info)) != B_OK) {
		return B_BAD_ADDRESS;
	}

	// An unplugged device fails at once. (The media node holds its buffer
	// lock while it exchanges: waiting here for buffers that never come
	// kept the mixer from ever being disconnected from it.)
	if (fRemoved)
		return B_DEV_NOT_READY;

	MutexLocker streamLocker(*fStreamLock);

	// Start what is not running, and what was parked once its time has come
	// (a stream whose transfers kept failing, or that could not start).
	bigtime_t now = system_time();
	bigtime_t parkedFor = B_INFINITE_TIMEOUT;
	bool running = false;
	for (int i = 0; i < fStreams.Count(); i++) {
		Stream* stream = fStreams[i];
		if (stream->IsParked()) {
			bigtime_t left = stream->ParkedUntil() - now;
			if (left > 0) {
				parkedFor = min_c(parkedFor, left);
				continue;
			}
			stream->Unpark();
		}
		if (!stream->IsRunning() && stream->Start() != B_OK) {
			stream->ParkAfterFailedStart();
			parkedFor = min_c(parkedFor, stream->ParkedUntil() - now);
			continue;
		}
		running = true;
	}

	streamLocker.Unlock();

	if (!running && parkedFor != B_INFINITE_TIMEOUT) {
		// nothing will complete before then
		snooze(min_c(max_c(parkedFor, 1000), kBufferExchangeTimeout));
		return B_TIMED_OUT;
	}

	// (the semaphore can count completions that a stopped run left behind:
	// those have nothing to take, and the wait goes on)
	bigtime_t timeout = system_time() + kBufferExchangeTimeout;
	status_t status;
	while (true) {
		status = acquire_sem_etc(fBuffersReadySem, 1,
			B_CAN_INTERRUPT | B_ABSOLUTE_TIMEOUT, timeout);
		if (fRemoved)
			return B_DEV_NOT_READY;

		streamLocker.Lock();

		if (status == B_TIMED_OUT) {
			// the transfers stopped: start them again with the next exchange
			TRACE(ERR, "Timeout during buffers exchange: restarting the "
				"streams.\n");
			for (int i = 0; i < fStreams.Count(); i++) {
				if (!fStreams[i]->IsParked())
					fStreams[i]->Stop();
			}
			return status;
		}
		if (status != B_OK)
			return status;

		bool exchanged = false;
		for (int i = 0; i < fStreams.Count(); i++) {
			if (fStreams[i]->ExchangeBuffer(&Info)) {
				exchanged = true;
				break;
			}
		}

		streamLocker.Unlock();
		if (exchanged)
			break;
	}

	if (status != B_OK) {
		TRACE(ERR, "Error processing buffers:%08x.\n", status);
		return status;
	}

	if (user_memcpy(multiInfo, &Info, sizeof(multi_buffer_info)) != B_OK)
		return B_BAD_ADDRESS;

	return status;
}


status_t
Device::_MultiBufferForceStop()
{
	for (int i = 0; i < fStreams.Count(); i++)
		fStreams[i]->Stop();
	return B_OK;
}


status_t
Device::_MultiGetMix(multi_mix_value_info* Info)
{
	if (fRemoved)
		return B_DEV_NOT_READY;
	return fAudioControl.GetMix(Info);
}


status_t
Device::_MultiSetMix(multi_mix_value_info* Info)
{
	if (fRemoved)
		return B_DEV_NOT_READY;
	return fAudioControl.SetMix(Info);
}


status_t
Device::_MultiListMixControls(multi_mix_control_info* Info)
{
	status_t status = fAudioControl.ListMixControls(Info);
	TraceListMixControls(Info);
	return status;
}


void
Device::TraceListMixControls(multi_mix_control_info* Info)
{
	TRACE(MIX, "control_count:%d\n.", Info->control_count);

	int32 i = 0;
	while (Info->controls[i].id > 0) {
		multi_mix_control &c = Info->controls[i];
		TRACE(MIX, "id:%#08x\n",		c.id);
		TRACE(MIX, "flags:%#08x\n",	c.flags);
		TRACE(MIX, "master:%#08x\n", c.master);
		TRACE(MIX, "parent:%#08x\n", c.parent);
		TRACE(MIX, "string:%d\n",	c.string);
		TRACE(MIX, "name:%s\n",		c.name);
		i++;
	}
}


status_t
Device::_SetupEndpoints()
{
	const usb_configuration_info* config
		= gUSBModule->get_nth_configuration(fDevice, 0);

	if (config == NULL) {
		TRACE(ERR, "Error of getting USB device configuration.\n");
		return B_ERROR;
	}

	if (config->interface_count <= 0) {
		TRACE(ERR, "Error:no interfaces found in USB device configuration\n");
		return B_ERROR;
	}

	for (size_t i = 0; i < config->interface_count; i++) {
		usb_interface_info* Interface = config->interface[i].active;
		if (Interface == NULL || Interface->descr == NULL)
			continue;
		if (Interface->descr->interface_class != USB_AUDIO_INTERFACE_AUDIO_CLASS)
			continue;

		switch (Interface->descr->interface_subclass) {
			case USB_AUDIO_INTERFACE_AUDIOCONTROL_SUBCLASS:
				fAudioControl.Init(i, Interface);
				break;
			case USB_AUDIO_INTERFACE_AUDIOSTREAMING_SUBCLASS:
				{
					Stream* stream = new(std::nothrow) Stream(this, i,
						&config->interface[i]);
					if (stream->Init() == B_OK) {
						// put the stream in the correct order:
						// first output that input ones.
						if (stream->IsInput())
							fStreams.PushBack(stream);
						else
							fStreams.PushFront(stream);
					} else
						delete stream;
				}
				break;
			default:
				TRACE(ERR, "Ignore interface of unsupported subclass %#x.\n",
					Interface->descr->interface_subclass);
				break;
		}
	}

	if (fAudioControl.InitCheck() == B_OK && fStreams.Count() > 0) {
		TRACE(ERR, "Found device %#06x:%#06x \"%s\"\n", fVendorID, fProductID,
			fName);

		status_t status = gUSBModule->set_configuration(fDevice, config);
		if (status != B_OK)
			return status;

		for (int i = 0; i < fStreams.Count(); i++)
			fStreams[i]->OnSetConfiguration(fDevice, config);

		return B_OK;
	}

	return B_NO_INIT;
}


status_t
Device::StopDevice()
{
	status_t result = B_OK;

	if (result != B_OK)
		TRACE(ERR, "Error of writing %#04x RX Control:%#010x\n", 0, result);

	//TRACE_RET(result);
	return result;
}

