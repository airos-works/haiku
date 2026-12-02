/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The Intel HID event filter (INT33D5, INTC1051 and their successors): how
	the firmware of Intel 2-in-1s and tablets tells about the switches and
	buttons that are not on the keyboard.

	- The tablet mode switch: whether the keyboard is in reach. When the
	  keyboard of a detachable comes off (or a convertible is folded into a
	  tablet) the firmware notifies the device with 0xcc, and with 0xcd when
	  it is a laptop again; VGBS says which it is now (bit 6 set: a laptop).
	  It is published as sensor/tablet_switch/<n>, which works like the hinge
	  of a 2-in-1 that measures one (see <accelerometer.h>), for
	  tablet_server.
	- The volume buttons on the side of a tablet: 0xc4 and 0xc5 volume up
	  pressed and released, 0xc6 and 0xc7 volume down. They become presses of
	  the HID Consumer page's Volume Increment and Decrement keys on a
	  keyboard device of its own (input/keyboard/intel_hid/<n>), as acpi_video
	  does for the brightness keys; the Shortcuts preferences bind them to
	  setvolume.

	The firmware sends none of it until the operating system says it has a
	driver for the device: BTNL ("buttons loaded").

	Some firmware says "tablet" in VGBS on a machine that is none: the switch
	reports HINGE_MODE_UNKNOWN until it is believed, from the start when the
	SMBIOS says the machine is a convertible, a detachable or a tablet, and
	otherwise once the firmware has said it changed.
*/


#include <ACPI.h>
#include <accelerometer.h>
#include <drivers/smbios.h>
#include <keyboard_mouse_driver.h>
#include <usb/USB_hid.h>
#include <usb/USB_hid_page_consumer.h>

#include <fs/select_sync_pool.h>
#include <kdevice_manager.h>
#include <kernel.h>
#include <lock.h>
#include <util/AutoLock.h>

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define INTEL_HID_MODULE_NAME			"drivers/power/intel_hid/driver_v1"
#define INTEL_HID_DEVICE_MODULE_NAME	"drivers/power/intel_hid/device_v1"

#define INTEL_HID_KEYBOARD_BASENAME		"input/keyboard/intel_hid/%d"
#define INTEL_HID_KEYBOARD_GENERATOR	"intel_hid/path_id"
#define TABLET_SWITCH_BASENAME			"sensor/tablet_switch/%d"
#define TABLET_SWITCH_GENERATOR			"tablet_switch/path_id"

// notifications
#define NOTIFY_HID_EVENT			0xc0	// an event to fetch with HDEM
#define NOTIFY_VOLUME_UP_PRESS		0xc4
#define NOTIFY_VOLUME_UP_RELEASE	0xc5
#define NOTIFY_VOLUME_DOWN_PRESS	0xc6
#define NOTIFY_VOLUME_DOWN_RELEASE	0xc7
#define NOTIFY_TABLET_MODE			0xcc
#define NOTIFY_LAPTOP_MODE			0xcd

// VGBS: the "virtual GPIO button status"
#define VGBS_LAPTOP_MODE			(1 << 6)

#define KEY_VOLUME_UP	((B_HID_USAGE_PAGE_CONSUMER << 16) \
	| B_HID_UID_CON_VOLUME_INCREMENT)
#define KEY_VOLUME_DOWN	((B_HID_USAGE_PAGE_CONSUMER << 16) \
	| B_HID_UID_CON_VOLUME_DECREMENT)

// key events (a press and a release each) waiting for a reader
#define QUEUE_SIZE	32

//#define TRACE_INTEL_HID
#ifdef TRACE_INTEL_HID
#	define TRACE(x...) dprintf("intel_hid: " x)
#else
#	define TRACE(x...)
#endif
#define INFO(x...) dprintf("intel_hid: " x)


static const char* const kDeviceIds[] = {
	"INT33D5", "INTC1051", "INTC1054", "INTC1070", "INTC1076", "INTC1077",
	"INTC1078", "INTC107B", "INTC10CB", "INTC10CC", "INTC10F1"
};

static const char* const kModeNames[] = {
	"unknown", "laptop", "stand", "tent", "tablet"
};


static device_manager_info* sDeviceManager;
static acpi_module_info* sACPI;


struct intel_hid_device {
	device_node*				node;
	acpi_device_module_info*	acpi;
	acpi_device					acpi_cookie;

	// the volume buttons
	spinlock					lock;
	raw_key_info				queue[QUEUE_SIZE];
	uint32						queue_start;
	uint32						queue_count;
	sem_id						queue_sem;
	int32						keyboard_open_count;

	// the tablet mode switch
	bool						has_switch;
	char						switch_path[B_DEV_NAME_LENGTH];
	mutex						switch_lock;
	bool						believed;
	uint32						mode;			// what the firmware said last
	uint32						override;		// HINGE_SET_OVERRIDE
	bigtime_t					mode_changed;
	uint32						generation;		// of the mode reported
	select_sync_pool*			select_pool;
};


struct intel_hid_cookie {
	intel_hid_device*			device;
	bool						is_switch;
	bool						closed;
	uint32						seen_generation;
};


// #pragma mark - the volume buttons


static void
queue_key(intel_hid_device* device, uint32 keycode, bool down, bigtime_t when)
{
	InterruptsSpinLocker locker(device->lock);

	if (device->queue_count == QUEUE_SIZE) {
		// nobody reads: the oldest press is of no use any more
		device->queue_start = (device->queue_start + 1) % QUEUE_SIZE;
		device->queue_count--;
	} else
		release_sem_etc(device->queue_sem, 1, B_DO_NOT_RESCHEDULE);

	raw_key_info& info = device->queue[
		(device->queue_start + device->queue_count) % QUEUE_SIZE];
	info.keycode = keycode;
	info.is_keydown = down;
	info.timestamp = when;
	device->queue_count++;
}


static void
press_key(intel_hid_device* device, uint32 keycode)
{
	if (atomic_get(&device->keyboard_open_count) == 0)
		return;

	// A press and its release at once, the release the firmware sends being
	// left alone: one that went missing would hold the key down.
	bigtime_t now = system_time();
	queue_key(device, keycode, true, now);
	queue_key(device, keycode, false, now);
}


static status_t
read_key(intel_hid_cookie* cookie, raw_key_info* _info)
{
	intel_hid_device* device = cookie->device;

	while (true) {
		status_t status = acquire_sem_etc(device->queue_sem, 1, B_CAN_INTERRUPT,
			0);
		if (status != B_OK)
			return status;

		InterruptsSpinLocker locker(device->lock);
		if (device->queue_count > 0) {
			*_info = device->queue[device->queue_start];
			device->queue_start = (device->queue_start + 1) % QUEUE_SIZE;
			device->queue_count--;
			return B_OK;
		}
		locker.Unlock();

		// woken by a close
		if (cookie->closed)
			return B_FILE_ERROR;
	}
}


// #pragma mark - the tablet mode switch


static uint32
read_firmware_mode(intel_hid_device* device)
{
	acpi_data buffer;
	buffer.pointer = NULL;
	buffer.length = ACPI_ALLOCATE_BUFFER;
	uint32 mode = HINGE_MODE_UNKNOWN;
	if (device->acpi->evaluate_method(device->acpi_cookie, "VGBS", NULL,
			&buffer) == B_OK && buffer.pointer != NULL) {
		acpi_object_type* object = (acpi_object_type*)buffer.pointer;
		if (object->object_type == ACPI_TYPE_INTEGER) {
			mode = (object->integer.integer & VGBS_LAPTOP_MODE) != 0
				? HINGE_MODE_LAPTOP : HINGE_MODE_TABLET;
		}
	}
	free(buffer.pointer);
	return mode;
}


static uint32
reported_mode(intel_hid_device* device)
{
	if (device->override != HINGE_MODE_UNKNOWN)
		return device->override;
	return device->believed ? device->mode : HINGE_MODE_UNKNOWN;
}


/*!	What the readers are told changed. switch_lock must be held. */
static void
mode_reported(intel_hid_device* device)
{
	INFO("%s%s\n", kModeNames[reported_mode(device)],
		device->override != HINGE_MODE_UNKNOWN ? " (set by hand)" : "");
	device->mode_changed = system_time();
	device->generation++;
	if (device->select_pool != NULL)
		notify_select_event_pool(device->select_pool, B_SELECT_READ);
}


/*!	Takes what the firmware says (HINGE_MODE_UNKNOWN: nothing new), and tells
	the readers when what they are told changed. switch_lock must be held.
*/
static void
update_switch(intel_hid_device* device, uint32 mode, bool believe)
{
	uint32 before = reported_mode(device);
	if (mode != HINGE_MODE_UNKNOWN)
		device->mode = mode;
	if (believe && !device->believed) {
		INFO("the tablet mode switch works: believed from now on\n");
		device->believed = true;
	}

	if (reported_mode(device) != before)
		mode_reported(device);
}


static void
get_switch_state(intel_hid_cookie* cookie, hinge_state& state)
{
	intel_hid_device* device = cookie->device;
	MutexLocker locker(device->switch_lock);

	// The firmware does not say what changed while the machine slept: ask.
	// Under the lock, so that it is not older than a notification taken
	// meanwhile.
	update_switch(device, read_firmware_mode(device), false);

	state.version = ACCELEROMETER_API_VERSION;
	state.mode = reported_mode(device);
	state.angle = -1;
	state.flags = HINGE_STATE_SWITCH;
	if (device->override != HINGE_MODE_UNKNOWN)
		state.flags |= HINGE_STATE_OVERRIDDEN;
	state.changed = device->mode_changed;

	cookie->seen_generation = device->generation;
}


// #pragma mark -


static void
intel_hid_notify_handler(acpi_handle handle, uint32 value, void* context)
{
	intel_hid_device* device = (intel_hid_device*)context;

	switch (value) {
		case NOTIFY_TABLET_MODE:
		case NOTIFY_LAPTOP_MODE:
		{
			if (!device->has_switch)
				break;
			MutexLocker locker(device->switch_lock);
			update_switch(device, value == NOTIFY_TABLET_MODE
				? HINGE_MODE_TABLET : HINGE_MODE_LAPTOP, true);
			break;
		}

		case NOTIFY_VOLUME_UP_PRESS:
			TRACE("volume up\n");
			press_key(device, KEY_VOLUME_UP);
			break;
		case NOTIFY_VOLUME_DOWN_PRESS:
			TRACE("volume down\n");
			press_key(device, KEY_VOLUME_DOWN);
			break;
		case NOTIFY_VOLUME_UP_RELEASE:
		case NOTIFY_VOLUME_DOWN_RELEASE:
			break;

		case NOTIFY_HID_EVENT:
		{
			// Taken, or the firmware's HPEM waits a second for it to be.
			// None of these events has a use here yet.
			acpi_data buffer;
			buffer.pointer = NULL;
			buffer.length = ACPI_ALLOCATE_BUFFER;
			device->acpi->evaluate_method(device->acpi_cookie, "HDEM", NULL,
				&buffer);
			acpi_object_type* object = (acpi_object_type*)buffer.pointer;
			if (object != NULL && object->object_type == ACPI_TYPE_INTEGER) {
				TRACE("event %#" B_PRIx64 " ignored\n",
					(uint64)object->integer.integer);
			}
			free(buffer.pointer);
			break;
		}

		default:
			TRACE("notification %#" B_PRIx32 " ignored\n", value);
			break;
	}
}


//	#pragma mark - device module API


static status_t
intel_hid_init_device(void* driverCookie, void** cookie)
{
	*cookie = driverCookie;
	return B_OK;
}


static void
intel_hid_uninit_device(void* cookie)
{
}


static status_t
intel_hid_open(void* _device, const char* path, int flags, void** _cookie)
{
	intel_hid_device* device = (intel_hid_device*)_device;

	intel_hid_cookie* cookie = new(std::nothrow) intel_hid_cookie;
	if (cookie == NULL)
		return B_NO_MEMORY;

	cookie->device = device;
	cookie->is_switch = device->has_switch
		&& strcmp(path, device->switch_path) == 0;
	cookie->closed = false;
	cookie->seen_generation = 0;
	if (!cookie->is_switch)
		atomic_add(&device->keyboard_open_count, 1);

	*_cookie = cookie;
	return B_OK;
}


static status_t
intel_hid_close(void* _cookie)
{
	intel_hid_cookie* cookie = (intel_hid_cookie*)_cookie;
	intel_hid_device* device = cookie->device;

	if (cookie->is_switch)
		return B_OK;

	cookie->closed = true;
	atomic_add(&device->keyboard_open_count, -1);

	// wake up a reader, which sees no key and the close
	release_sem_etc(device->queue_sem, 1, B_RELEASE_ALL);
	return B_OK;
}


static status_t
intel_hid_free(void* _cookie)
{
	delete (intel_hid_cookie*)_cookie;
	return B_OK;
}


static status_t
intel_hid_read(void* _cookie, off_t position, void* buffer, size_t* _length)
{
	intel_hid_cookie* cookie = (intel_hid_cookie*)_cookie;
	if (!cookie->is_switch) {
		*_length = 0;
		return B_NOT_ALLOWED;
	}

	if (position != 0) {
		*_length = 0;
		return B_OK;
	}

	// as a hinge reads, "<mode> <angle>"
	hinge_state state;
	get_switch_state(cookie, state);
	char line[32];
	snprintf(line, sizeof(line), "%s %" B_PRId32 "\n", kModeNames[state.mode],
		state.angle);

	size_t length = min_c(strlen(line), *_length);
	if (user_memcpy(buffer, line, length) != B_OK) {
		*_length = 0;
		return B_BAD_ADDRESS;
	}
	*_length = length;
	return B_OK;
}


static status_t
intel_hid_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
intel_hid_control(void* _cookie, uint32 op, void* buffer, size_t length)
{
	intel_hid_cookie* cookie = (intel_hid_cookie*)_cookie;
	intel_hid_device* device = cookie->device;

	if (cookie->is_switch) {
		switch (op) {
			case HINGE_GET_STATE:
			{
				hinge_state state;
				get_switch_state(cookie, state);
				return user_memcpy(buffer, &state, sizeof(state));
			}

			case HINGE_SET_OVERRIDE:
			{
				uint32 mode;
				if (user_memcpy(&mode, buffer, sizeof(mode)) != B_OK)
					return B_BAD_ADDRESS;
				if (mode > HINGE_MODE_TABLET)
					return B_BAD_VALUE;

				MutexLocker locker(device->switch_lock);
				uint32 before = reported_mode(device);
				device->override = mode;
				if (reported_mode(device) != before)
					mode_reported(device);
				return B_OK;
			}
		}
		return B_DEV_INVALID_IOCTL;
	}

	switch (op) {
		case KB_READ:
		{
			if (!IS_USER_ADDRESS(buffer))
				return B_BAD_ADDRESS;

			raw_key_info info;
			status_t status = read_key(cookie, &info);
			if (status != B_OK)
				return status;

			return user_memcpy(buffer, &info, sizeof(info));
		}

		case KB_GET_KEYBOARD_ID:
			// not a keyboard of its own: leave the layout to the real one
			return B_NOT_SUPPORTED;

		case KB_SET_LEDS:
		case KB_SET_KEY_REPEATING:
		case KB_SET_KEY_NONREPEATING:
		case KB_SET_KEY_REPEAT_RATE:
		case KB_SET_KEY_REPEAT_DELAY:
		case KB_SET_CONTROL_ALT_DEL_TIMEOUT:
		case KB_CANCEL_CONTROL_ALT_DEL:
		case KB_DELAY_CONTROL_ALT_DEL:
			// nothing that repeats, no lights
			return B_OK;
	}

	return B_DEV_INVALID_IOCTL;
}


static status_t
intel_hid_select(void* _cookie, uint8 event, selectsync* sync)
{
	intel_hid_cookie* cookie = (intel_hid_cookie*)_cookie;
	intel_hid_device* device = cookie->device;

	if (event != B_SELECT_READ || !cookie->is_switch)
		return B_BAD_VALUE;

	MutexLocker locker(device->switch_lock);
	status_t status = add_select_sync_pool_entry(&device->select_pool, sync,
		event);
	if (status != B_OK)
		return status;

	if (cookie->seen_generation != device->generation)
		notify_select_event(sync, event);
	return B_OK;
}


static status_t
intel_hid_deselect(void* _cookie, uint8 event, selectsync* sync)
{
	intel_hid_cookie* cookie = (intel_hid_cookie*)_cookie;
	intel_hid_device* device = cookie->device;

	if (event != B_SELECT_READ || !cookie->is_switch)
		return B_BAD_VALUE;

	MutexLocker locker(device->switch_lock);
	return remove_select_sync_pool_entry(&device->select_pool, sync, event);
}


//	#pragma mark - driver module API


static float
intel_hid_support(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK
		|| strcmp(bus, "acpi") != 0) {
		return 0.0f;
	}

	uint32 type;
	if (sDeviceManager->get_attr_uint32(parent, ACPI_DEVICE_TYPE_ITEM, &type,
			false) != B_OK
		|| type != ACPI_TYPE_DEVICE) {
		return 0.0f;
	}

	const char* hid;
	if (sDeviceManager->get_attr_string(parent, ACPI_DEVICE_HID_ITEM, &hid,
			false) != B_OK) {
		return 0.0f;
	}

	for (size_t i = 0; i < B_COUNT_OF(kDeviceIds); i++) {
		if (strcmp(hid, kDeviceIds[i]) == 0)
			return 0.6f;
	}
	return 0.0f;
}


static status_t
intel_hid_register_device(device_node* node)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Intel HID Event Filter" }},
		{ NULL }
	};

	return sDeviceManager->register_node(node, INTEL_HID_MODULE_NAME, attrs,
		NULL, NULL);
}


static bool
is_two_in_one()
{
	smbios_module_info* smbios;
	if (get_module(SMBIOS_MODULE_NAME, (module_info**)&smbios) != B_OK)
		return false;
	uint8 chassis = smbios->chassis_type();
	put_module(SMBIOS_MODULE_NAME);

	return chassis == SMBIOS_CHASSIS_TABLET
		|| chassis == SMBIOS_CHASSIS_CONVERTIBLE
		|| chassis == SMBIOS_CHASSIS_DETACHABLE;
}


static status_t
intel_hid_init_driver(device_node* node, void** _driverCookie)
{
	intel_hid_device* device = new(std::nothrow) intel_hid_device;
	if (device == NULL)
		return B_NO_MEMORY;

	memset(device, 0, sizeof(*device));
	device->node = node;
	B_INITIALIZE_SPINLOCK(&device->lock);
	mutex_init(&device->switch_lock, "intel_hid switch");
	device->mode = HINGE_MODE_UNKNOWN;
	device->override = HINGE_MODE_UNKNOWN;
	device->generation = 1;

	device->queue_sem = create_sem(0, "intel_hid keys");
	if (device->queue_sem < 0) {
		status_t status = device->queue_sem;
		mutex_destroy(&device->switch_lock);
		delete device;
		return status;
	}

	device_node* parent = sDeviceManager->get_parent_node(node);
	sDeviceManager->get_driver(parent, (driver_module_info**)&device->acpi,
		(void**)&device->acpi_cookie);
	const char* path = NULL;
	acpi_handle handle = NULL;
	if (sDeviceManager->get_attr_string(parent, ACPI_DEVICE_PATH_ITEM, &path,
			false) != B_OK
		|| sACPI->get_handle(NULL, path, &handle) != B_OK) {
		handle = NULL;
	}

	acpi_handle method;
	device->has_switch = handle != NULL
		&& sACPI->get_handle(handle, "VGBS", &method) == B_OK;
	bool hasButtonsLoaded = handle != NULL
		&& sACPI->get_handle(handle, "BTNL", &method) == B_OK;
	sDeviceManager->put_node(parent);

	status_t status = device->acpi->install_notify_handler(device->acpi_cookie,
		ACPI_DEVICE_NOTIFY, intel_hid_notify_handler, device);
	if (status != B_OK) {
		INFO("can't install notify handler: %s\n", strerror(status));
		delete_sem(device->queue_sem);
		mutex_destroy(&device->switch_lock);
		delete device;
		return status;
	}

	// from now on the firmware tells
	if (hasButtonsLoaded
		&& device->acpi->evaluate_method(device->acpi_cookie, "BTNL", NULL,
			NULL) != B_OK) {
		INFO("BTNL failed: the firmware may not tell anything\n");
	}

	if (device->has_switch) {
		device->believed = is_two_in_one();
		device->mode = read_firmware_mode(device);
		INFO("tablet mode switch: %s (%s)\n", kModeNames[device->mode],
			device->believed ? "a 2-in-1"
				: "not believed before it changes");
	} else
		INFO("no tablet mode switch\n");

	*_driverCookie = device;
	return B_OK;
}


static void
intel_hid_uninit_driver(void* driverCookie)
{
	intel_hid_device* device = (intel_hid_device*)driverCookie;

	device->acpi->remove_notify_handler(device->acpi_cookie,
		ACPI_DEVICE_NOTIFY, intel_hid_notify_handler);
	delete_sem(device->queue_sem);
	mutex_destroy(&device->switch_lock);
	delete device;
}


static status_t
publish(intel_hid_device* device, const char* generator, const char* format,
	char* name)
{
	int id = sDeviceManager->create_id(generator);
	if (id < 0)
		return id;

	snprintf(name, B_DEV_NAME_LENGTH, format, id);
	status_t status = sDeviceManager->publish_device(device->node, name,
		INTEL_HID_DEVICE_MODULE_NAME);
	if (status != B_OK)
		sDeviceManager->free_id(generator, id);
	return status;
}


static status_t
intel_hid_register_child_devices(void* driverCookie)
{
	intel_hid_device* device = (intel_hid_device*)driverCookie;

	char name[B_DEV_NAME_LENGTH];
	status_t status = publish(device, INTEL_HID_KEYBOARD_GENERATOR,
		INTEL_HID_KEYBOARD_BASENAME, name);
	if (status != B_OK)
		return status;

	if (device->has_switch) {
		// (open() tells the two apart by the path)
		if (publish(device, TABLET_SWITCH_GENERATOR, TABLET_SWITCH_BASENAME,
				device->switch_path) != B_OK) {
			device->has_switch = false;
		}
	}
	return B_OK;
}


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{ B_ACPI_MODULE_NAME, (module_info**)&sACPI },
	{}
};


static driver_module_info sIntelHidDriverModule = {
	{
		INTEL_HID_MODULE_NAME,
		0,
		NULL
	},

	intel_hid_support,
	intel_hid_register_device,
	intel_hid_init_driver,
	intel_hid_uninit_driver,
	intel_hid_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};


static struct device_module_info sIntelHidDeviceModule = {
	{
		INTEL_HID_DEVICE_MODULE_NAME,
		0,
		NULL
	},

	intel_hid_init_device,
	intel_hid_uninit_device,
	NULL,	// removed

	intel_hid_open,
	intel_hid_close,
	intel_hid_free,
	intel_hid_read,
	intel_hid_write,
	NULL,	// io
	intel_hid_control,
	intel_hid_select,
	intel_hid_deselect
};


module_info* modules[] = {
	(module_info*)&sIntelHidDriverModule,
	(module_info*)&sIntelHidDeviceModule,
	NULL
};
