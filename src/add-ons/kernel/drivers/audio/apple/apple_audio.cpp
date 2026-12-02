/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The headphone jack of Apple Silicon Macs (M1 family) as a multi audio
	device: the codec (CS42L83, cs42l83.cpp) on its I2C bus, the I2S
	controller and its clock (mca.cpp), the audio DMA controller behind its
	IOMMU (admac.cpp), and the way between them that the device tree gives
	(audio_tree.cpp). Playback at 48 kHz, stereo, 24 bit; the headset's
	microphone if the settings ask for it.

	Not yet run on hardware: the driver attaches only if its settings file
	(/boot/home/config/settings/kernel/drivers/apple_audio) says "enable
	true", and it needs the I2C controllers' driver (apple_i2c), which has
	a settings file of its own. docs/apple-silicon/LAB.md has the steps.

	The speakers: never. Their amplifiers (SSM3515 on the iMac) can destroy
	the speakers without a model of their voice coils' temperature, which
	nobody has for these machines. This driver binds to the headphone codec
	only, and refuses a device tree in which the jack's I2S cluster also
	feeds another link (audio_tree.cpp); it writes to no other I2C device
	and to no other cluster.

	Settings (all optional; on by default since 2026-12-02):
		enable false		do not attach
		trace true			log every codec register written, every start
		capture true		the headset microphone as an input
		headset omtp		its kind of plug (default ctia: Apple's)
		interrupt false		look at the jack every poll_interval ms only
		poll_interval 2000	how often the jack is looked at besides
		volume -30			the headphones' starting volume, dB (0 to -62)
*/


#include "apple_audio.h"

#include <new>
#include <stdlib.h>
#include <string.h>

#include <driver_settings.h>
#include <kernel.h>
#include <util/AutoLock.h>

extern "C" {
#include <libfdt.h>
}


extern void* gFDT;

bool gAppleAudioTrace = false;

static device_manager_info* sDeviceManager;


struct audio_settings {
	bool		enable;
	bool		trace;
	bool		capture;
	bool		interrupt;
	uint8		headset_type;
	bigtime_t	poll_interval;
	int32		volume;
};


static bool
load_settings(audio_settings* settings)
{
	settings->enable = false;
	settings->trace = false;
	settings->capture = false;
	settings->interrupt = true;
	settings->headset_type = 1;
	settings->poll_interval = 2000000;
	settings->volume = -30;

	// On by default since 2026-12-02: the M1 iMac's headphone jack plays
	// (a test tone heard, jack detection works). Never the speakers.
	// A NULL handle gives the defaults.
	void* handle = load_driver_settings(APPLE_AUDIO_SETTINGS);
	settings->enable = get_driver_boolean_parameter(handle, "enable", true,
		true);
	settings->trace = get_driver_boolean_parameter(handle, "trace", false,
		true);
	settings->capture = get_driver_boolean_parameter(handle, "capture", false,
		true);
	// polling the jack is what ran on hardware
	settings->interrupt = get_driver_boolean_parameter(handle, "interrupt",
		false, true);
	const char* value = get_driver_parameter(handle, "headset", "ctia",
		"ctia");
	settings->headset_type = strcmp(value, "omtp") == 0 ? 2 : 1;
	value = get_driver_parameter(handle, "poll_interval", "2000", "2000");
	settings->poll_interval = (bigtime_t)strtoul(value, NULL, 10) * 1000;
	if (settings->poll_interval < 200000)
		settings->poll_interval = 200000;
	value = get_driver_parameter(handle, "volume", "-30", "-30");
	settings->volume = strtol(value, NULL, 10);
	if (settings->volume > 0)
		settings->volume = 0;
	if (settings->volume < -62)
		settings->volume = -62;
	unload_driver_settings(handle);
	return settings->enable;
}


// #pragma mark - the stream


size_t
apple_audio_frame_bytes(audio_device* device)
{
	return AUDIO_CHANNELS * (device->format == B_FMT_16BIT ? 2 : 4);
}


/*!	Clocks, codec, serializers and DMA, in the order the hardware wants
	them: the bit clock before the codec leaves its oscillator, a
	serializer reset before its DMA channel starts, the serializer enabled
	last. The device's lock is held; the buffers are there.
*/
status_t
apple_audio_start(audio_device* device)
{
	if (device->running)
		return B_OK;
	if (device->playback.area < 0)
		return B_NO_INIT;
	bool capture = device->capture_enabled && device->record.area >= 0;

	status_t status = mca_start_clocks(device);
	if (status != B_OK) {
		ERROR("the I2S clocks do not start: %s\n", strerror(status));
		return status;
	}
	status = codec_start(device);
	if (status != B_OK) {
		ERROR("the codec does not start: %s\n", strerror(status));
		mca_stop_clocks(device);
		return status;
	}

	// nothing left over from an earlier run
	while (acquire_sem_etc(device->buffer_sem, 1, B_RELATIVE_TIMEOUT, 0)
			== B_OK) {
	}

	if (capture) {
		mca_prepare_stream(device, true);
		status = admac_start(device, device->record);
		if (status != B_OK)
			capture = false;
	}
	mca_prepare_stream(device, false);
	status = admac_start(device, device->playback);
	if (status != B_OK) {
		if (capture)
			admac_stop(device, device->record);
		codec_stop(device);
		mca_stop_clocks(device);
		return status;
	}
	if (capture)
		mca_start_stream(device, true);
	mca_start_stream(device, false);

	device->capturing = capture;
	device->running = true;
	TRACE("started: %" B_PRIu32 " frames a buffer%s\n", device->buffer_frames,
		capture ? ", recording" : "");
	return B_OK;
}


void
apple_audio_stop(audio_device* device)
{
	if (!device->running)
		return;
	mca_stop_stream(device, false);
	admac_stop(device, device->playback);
	if (device->capturing) {
		mca_stop_stream(device, true);
		admac_stop(device, device->record);
	}
	// the codec back to its oscillator while the bit clock still runs
	codec_stop(device);
	mca_stop_clocks(device);
	device->running = false;
	device->capturing = false;

	// whoever waits for a buffer is let go
	release_sem_etc(device->buffer_sem, 1, B_DO_NOT_RESCHEDULE);
	TRACE("stopped: %" B_PRId64 " frames played\n", device->playback.frames);
}


void
apple_audio_free_buffers(audio_device* device)
{
	admac_free(device, device->playback);
	admac_free(device, device->record);
}


// #pragma mark - the jack


static int32
jack_interrupt(void* data)
{
	audio_device* device = (audio_device*)data;

	acquire_spinlock(&device->jack_lock);
	if (!apple_gpio_interrupt_pending(&device->jack_interrupt)) {
		// another pin of the group
		release_spinlock(&device->jack_lock);
		return B_UNHANDLED_INTERRUPT;
	}
	// The line stays low until the codec's status is read, which takes
	// I2C: the pin's interrupt is off until the thread has done that.
	apple_gpio_interrupt_disable(&device->jack_interrupt);
	apple_gpio_interrupt_acknowledge(&device->jack_interrupt);
	release_spinlock(&device->jack_lock);

	atomic_add(&device->jack_interrupts, 1);
	release_sem_etc(device->jack_sem, 1, B_DO_NOT_RESCHEDULE);
	return B_INVOKE_SCHEDULER;
}


static void
jack_interrupt_enable(audio_device* device)
{
	if (!device->jack_interrupt_installed)
		return;
	InterruptsSpinLocker locker(device->jack_lock);
	apple_gpio_interrupt_enable(&device->jack_interrupt);
}


static int32
jack_thread(void* data)
{
	audio_device* device = (audio_device*)data;
	jack_interrupt_enable(device);

	while (true) {
		status_t status = acquire_sem_etc(device->jack_sem, 1,
			B_RELATIVE_TIMEOUT, device->jack_poll_interval);
		if (status != B_OK && status != B_TIMED_OUT)
			break;
		if (device->quitting)
			break;

		MutexLocker locker(device->lock);
		codec_acknowledge_interrupts(device);
		if (codec_update_jack(device)) {
			INFO("headphone jack: %s\n", device->jack_present
				? "something plugged in" : "empty");
			codec_jack_changed(device);
		}
		locker.Unlock();

		jack_interrupt_enable(device);
	}
	return 0;
}


static void
jack_init(audio_device* device, const audio_settings& settings)
{
	device->jack_poll_interval = settings.poll_interval;
	device->jack_sem = create_sem(0, "apple audio jack");
	if (device->jack_sem < 0)
		return;

	if (settings.interrupt) {
		status_t status = apple_gpio_interrupt_init(device->route.codec_node,
			0, &device->jack_interrupt, device->name);
		if (status == B_OK) {
			status = install_io_interrupt_handler(
				device->jack_interrupt.vector, jack_interrupt, device, 0);
			if (status != B_OK)
				apple_gpio_interrupt_uninit(&device->jack_interrupt);
		}
		if (status == B_OK)
			device->jack_interrupt_installed = true;
		else {
			INFO("the jack's interrupt is not used (%s): it is looked at "
				"every %" B_PRIdBIGTIME " ms\n", strerror(status),
				device->jack_poll_interval / 1000);
		}
	}

	device->jack_thread = spawn_kernel_thread(jack_thread, "apple audio jack",
		B_LOW_PRIORITY, device);
	if (device->jack_thread >= 0)
		resume_thread(device->jack_thread);
}


static void
jack_uninit(audio_device* device)
{
	device->quitting = true;
	if (device->jack_interrupt_installed) {
		{
			InterruptsSpinLocker locker(device->jack_lock);
			apple_gpio_interrupt_disable(&device->jack_interrupt);
		}
		remove_io_interrupt_handler(device->jack_interrupt.vector,
			jack_interrupt, device);
		apple_gpio_interrupt_uninit(&device->jack_interrupt);
		device->jack_interrupt_installed = false;
	}
	if (device->jack_sem >= 0) {
		delete_sem(device->jack_sem);
		device->jack_sem = -1;
	}
	if (device->jack_thread >= 0) {
		wait_for_thread(device->jack_thread, NULL);
		device->jack_thread = -1;
	}
}


// #pragma mark - driver


static void
free_device(audio_device* device)
{
	jack_uninit(device);
	{
		MutexLocker locker(device->lock);
		apple_audio_stop(device);
		apple_audio_free_buffers(device);
		codec_uninit(device);
	}
	admac_uninit(device);
	mca_uninit(device);
	if (device->buffer_sem >= 0)
		delete_sem(device->buffer_sem);
	mutex_destroy(&device->lock);
	delete device;
}


static float
supports_device(device_node* parent)
{
	// nothing for any other machine
	if (!apple_soc_present())
		return 0.0f;

	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "i2c") != 0) {
		return 0.0f;
	}

	// the headphone codec, and no other I2C device: one "fdt/compatible"
	// attribute for each string of the property
	bool compatible = false;
	device_attr* attr = NULL;
	while (sDeviceManager->get_next_attr(parent, &attr) == B_OK) {
		if (strcmp(attr->name, I2C_DEVICE_FDT_COMPATIBLE_ITEM) == 0
			&& attr->type == B_STRING_TYPE
			&& strcmp(attr->value.string, "cirrus,cs42l83") == 0) {
			compatible = true;
		}
	}
	if (!compatible)
		return 0.0f;

	// not yet run on hardware: only when asked for
	audio_settings settings;
	if (!load_settings(&settings))
		return 0.0f;
	return 0.8f;
}


static status_t
register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Apple headphone jack (CS42L83)" } },
		// the jack is watched also while nothing plays
		{ B_DEVICE_FLAGS, B_UINT32_TYPE, { .ui32 = B_KEEP_DRIVER_LOADED } },
		{}
	};
	return sDeviceManager->register_node(parent,
		APPLE_AUDIO_DRIVER_MODULE_NAME, attrs, NULL, NULL);
}


static status_t
init_driver(device_node* node, void** _cookie)
{
	if (gFDT == NULL)
		return B_NO_INIT;
	audio_settings settings;
	load_settings(&settings);
	gAppleAudioTrace = settings.trace;

	audio_device* device = new(std::nothrow) audio_device;
	if (device == NULL)
		return B_NO_MEMORY;
	memset((void*)device, 0, sizeof(*device));
	device->node = node;
	device->mca_area = device->switch_area = device->admac_area
		= device->nco_area = -1;
	device->playback.area = device->record.area = -1;
	device->buffer_sem = device->jack_sem = -1;
	device->jack_thread = -1;
	B_INITIALIZE_SPINLOCK(&device->stream_lock);
	B_INITIALIZE_SPINLOCK(&device->jack_lock);
	mutex_init(&device->lock, "apple audio");
	device->format = B_FMT_24BIT;
	device->buffer_frames = AUDIO_DEFAULT_FRAMES;
	device->volume[0] = device->volume[1] = settings.volume;
	device->microphone_gain = 0;
	device->headset_type = settings.headset_type;

	device_node* parent = sDeviceManager->get_parent_node(node);
	status_t status = sDeviceManager->get_driver(parent,
		(driver_module_info**)&device->i2c, (void**)&device->i2c_cookie);
	uint32 fdtNode = 0;
	if (status == B_OK) {
		status = sDeviceManager->get_attr_uint32(parent,
			I2C_DEVICE_FDT_NODE_ITEM, &fdtNode, false);
	}
	const char* name = NULL;
	if (status == B_OK) {
		sDeviceManager->get_attr_string(parent, I2C_DEVICE_FDT_NAME_ITEM,
			&name, false);
	}
	strlcpy(device->name, name != NULL ? name : "codec",
		sizeof(device->name));
	sDeviceManager->put_node(parent);
	if (status != B_OK) {
		device->i2c = NULL;
		free_device(device);
		return status;
	}

	// the way from the codec to the I2S cluster, its clock and its DMA
	// channels: nothing is touched unless the whole of it is as expected
	const char* problem = apple_audio_find_route(gFDT, (int)fdtNode,
		&device->route);
	if (problem != NULL) {
		ERROR("%s: not used: %s\n", device->name, problem);
		device->i2c = NULL;
		free_device(device);
		return B_DEVICE_NOT_FOUND;
	}
	const apple_audio_route& route = device->route;
	INFO("%s: \"%s\", link \"%s\": I2S cluster %" B_PRIu32 ", DMA channels %"
		B_PRIu32 " and %" B_PRIu32 ", clock %" B_PRIu32 " from %" B_PRIu32
		" Hz\n", device->name, route.model, route.link_name, route.cluster,
		route.tx_channel, route.rx_channel, route.nco_channel,
		route.nco_parent_rate);
	device->capture_enabled = settings.capture && route.has_rx_channel;

	device->buffer_sem = create_sem(0, "apple audio buffer");
	status = device->buffer_sem >= 0 ? B_OK : device->buffer_sem;
	// the block's power and reset first: the DMA controller shares them
	if (status == B_OK)
		status = mca_init(device);
	if (status == B_OK)
		status = admac_init(device);
	bool codecTouched = false;
	if (status == B_OK) {
		codecTouched = true;
		status = codec_init(device);
	}
	if (status != B_OK) {
		ERROR("%s: not used: %s\n", device->name, strerror(status));
		if (!codecTouched)
			device->i2c = NULL;
				// (nothing to undo at the codec)
		free_device(device);
		return status;
	}

	jack_init(device, settings);
	*_cookie = device;
	return B_OK;
}


static void
uninit_driver(void* cookie)
{
	free_device((audio_device*)cookie);
}


static status_t
publish_devices(void* cookie)
{
	audio_device* device = (audio_device*)cookie;
	return sDeviceManager->publish_device(device->node,
		APPLE_AUDIO_DEVICE_PATH, APPLE_AUDIO_DEVICE_MODULE_NAME);
}


// #pragma mark - device


static status_t
init_device(void* driverCookie, void** _deviceCookie)
{
	*_deviceCookie = driverCookie;
	return B_OK;
}


static void
uninit_device(void* cookie)
{
}


static status_t
device_open(void* cookie, const char* path, int openMode, void** _handle)
{
	audio_device* device = (audio_device*)cookie;
	if (atomic_add(&device->open_count, 1) != 0) {
		atomic_add(&device->open_count, -1);
		return B_BUSY;
	}
	*_handle = device;
	return B_OK;
}


static status_t
device_close(void* cookie)
{
	audio_device* device = (audio_device*)cookie;
	MutexLocker locker(device->lock);
	apple_audio_stop(device);
	return B_OK;
}


static status_t
device_free(void* cookie)
{
	audio_device* device = (audio_device*)cookie;
	{
		MutexLocker locker(device->lock);
		apple_audio_stop(device);
		apple_audio_free_buffers(device);
	}
	atomic_add(&device->open_count, -1);
	return B_OK;
}


static status_t
device_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
device_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
device_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	return apple_audio_control((audio_device*)cookie, op, buffer, length);
}


static status_t
std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
		case B_MODULE_UNINIT:
			return B_OK;
		default:
			return B_ERROR;
	}
}


static driver_module_info sAppleAudioDriver = {
	{
		APPLE_AUDIO_DRIVER_MODULE_NAME,
		0,
		std_ops
	},

	supports_device,
	register_device,
	init_driver,
	uninit_driver,
	publish_devices,	// register_child_devices
	NULL,	// rescan_child_devices
	NULL,	// device_removed
};


static struct device_module_info sAppleAudioDevice = {
	{
		APPLE_AUDIO_DEVICE_MODULE_NAME,
		0,
		std_ops
	},

	init_device,
	uninit_device,
	NULL,	// device_removed

	device_open,
	device_close,
	device_free,
	device_read,
	device_write,
	NULL,	// io
	device_control,

	NULL,	// select
	NULL,	// deselect
};


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};

module_info* modules[] = {
	(module_info*)&sAppleAudioDriver,
	(module_info*)&sAppleAudioDevice,
	NULL
};
