/*
 * Copyright 2008-2013, Jérôme Duval, korli@users.berlios.de.
 *
 * Distributed under the terms of the MIT License.
 */


#include <ACPI.h>

#include <fs/select_sync_pool.h>
#include <kdevice_manager.h>
#include <lock.h>
#include <util/AutoLock.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define ACPI_LID_MODULE_NAME "drivers/power/acpi_lid/driver_v1"

#define ACPI_LID_DEVICE_MODULE_NAME "drivers/power/acpi_lid/device_v1"

#define ACPI_NOTIFY_STATUS_CHANGED		0x80

/* Base Namespace devices are published to */
#define ACPI_LID_BASENAME "power/acpi_lid/%d"

// name of pnp generator of path ids
#define ACPI_LID_PATHID_GENERATOR "acpi_lid/path_id"

//#define TRACE_LID
#ifdef TRACE_LID
#	define TRACE(x...) dprintf("acpi_lid: " x)
#else
#	define TRACE(x...)
#endif
#define ERROR(x...)	dprintf("acpi_lid: " x)


static device_manager_info *sDeviceManager;


typedef struct acpi_ns_device_info {
	device_node *node;
	acpi_device_module_info *acpi;
	acpi_device acpi_cookie;
	mutex lock;
	uint32 resumes;
	uint32 sequence;
	uint8 last_status;
	bool updated;
	select_sync_pool* select_pool;
} acpi_lid_device_info;


// Called with the status lock held. Only cache a successful sample.
static bool
acpi_lid_read_status(acpi_lid_device_info *device)
{
	uint32 resumes = device_manager_resumes_finished();
	acpi_data buf;
	buf.pointer = NULL;
	buf.length = ACPI_ALLOCATE_BUFFER;
	if (device->acpi->evaluate_method(device->acpi_cookie, "_LID", NULL, &buf) != B_OK
		|| buf.pointer == NULL
		|| ((acpi_object_type*)buf.pointer)->object_type != ACPI_TYPE_INTEGER) {
		ERROR("couldn't get status\n");
		free(buf.pointer);
		return false;
	}

	acpi_object_type* object = (acpi_object_type*)buf.pointer;
	device->last_status = object->integer.integer != 0;
	device->resumes = resumes;
	device->sequence++;
	device->updated = true;
	TRACE("status %d\n", device->last_status);
	free(buf.pointer);
	return true;
}


static void
acpi_lid_notify_handler(acpi_handle _device, uint32 value, void *context)
{
	acpi_lid_device_info *device = (acpi_lid_device_info *)context;
	if (value == ACPI_NOTIFY_STATUS_CHANGED) {
		TRACE("status changed\n");
		MutexLocker locker(device->lock);
		if (!acpi_lid_read_status(device))
			return;
		bool open = device->last_status != 0;
		locker.Unlock();
		if (open)
			device_manager_wakeup_event("lid opened");
		if (device->select_pool != NULL)
			notify_select_event_pool(device->select_pool, B_SELECT_READ);
	} else {
		ERROR("unknown notification\n");
	}

}


//	#pragma mark - device module API


static status_t
acpi_lid_init_device(void *driverCookie, void **cookie)
{
	*cookie = driverCookie;
	return B_OK;
}


static void
acpi_lid_uninit_device(void *_cookie)
{

}


static status_t
acpi_lid_open(void *_cookie, const char *path, int flags, void** cookie)
{
	acpi_lid_device_info *device = (acpi_lid_device_info *)_cookie;
	*cookie = device;
	return B_OK;
}


static status_t
acpi_lid_read(void* _cookie, off_t position, void *buf, size_t* num_bytes)
{
	acpi_lid_device_info* device = (acpi_lid_device_info*)_cookie;
	if (*num_bytes < 1)
		return B_IO_ERROR;

	MutexLocker locker(device->lock);
	// The periodic _LID check can wake the system even if firmware missed
	// the change notification. A stale closed value would send it straight
	// back to sleep. Refresh once on the first read after each resume.
	if (device->sequence == 0
		|| device->resumes != device_manager_resumes_finished()) {
		acpi_lid_read_status(device);
	}
	uint8 status = device->last_status;
	uint32 sequence = device->sequence;
	locker.Unlock();

	if (user_memcpy(buf, &status, sizeof(uint8)) < B_OK)
		return B_BAD_ADDRESS;

	*num_bytes = 1;
	locker.Lock();
	if (sequence == device->sequence)
		device->updated = false;
	return B_OK;
}


static status_t
acpi_lid_write(void* cookie, off_t position, const void* buffer, size_t* num_bytes)
{
	return B_ERROR;
}


static status_t
acpi_lid_control(void* _cookie, uint32 op, void* arg, size_t len)
{
	return B_ERROR;
}


static status_t
acpi_lid_select(void *_cookie, uint8 event, selectsync *sync)
{
	acpi_lid_device_info* device = (acpi_lid_device_info*)_cookie;

	if (event != B_SELECT_READ)
		return B_BAD_VALUE;

	// add the event to the pool
	status_t error = add_select_sync_pool_entry(&device->select_pool, sync,
		event);
	if (error != B_OK) {
		ERROR("add_select_sync_pool_entry() failed: %#" B_PRIx32 "\n", error);
		return error;
	}

	MutexLocker locker(device->lock);
	bool updated = device->updated;
	locker.Unlock();
	if (updated)
		notify_select_event(sync, event);

	return B_OK;
}


static status_t
acpi_lid_deselect(void *_cookie, uint8 event, selectsync *sync)
{
	acpi_lid_device_info* device = (acpi_lid_device_info*)_cookie;

	if (event != B_SELECT_READ)
		return B_BAD_VALUE;

	return remove_select_sync_pool_entry(&device->select_pool, sync, event);
}


static status_t
acpi_lid_close (void* cookie)
{
	return B_OK;
}


static status_t
acpi_lid_free (void* cookie)
{
	return B_OK;
}


//	#pragma mark - driver module API


static float
acpi_lid_support(device_node *parent)
{
	const char *bus;
	uint32 device_type;
	const char *hid;

	// make sure parent is really the ACPI bus manager
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false))
		return -1;

	if (strcmp(bus, "acpi"))
		return 0.0;

	// check whether it's really a device
	if (sDeviceManager->get_attr_uint32(parent, ACPI_DEVICE_TYPE_ITEM,
			&device_type, false) != B_OK
		|| device_type != ACPI_TYPE_DEVICE) {
		return 0.0;
	}

	// check whether it's a lid device
	if (sDeviceManager->get_attr_string(parent, ACPI_DEVICE_HID_ITEM, &hid,
		false) != B_OK || strcmp(hid, "PNP0C0D")) {
		return 0.0;
	}

	dprintf("acpi_lid_support lid device found\n");

	return 0.6;
}


static status_t
acpi_lid_register_device(device_node *node)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE, { .string = "ACPI Lid" }},
		{ NULL }
	};

	return sDeviceManager->register_node(node, ACPI_LID_MODULE_NAME, attrs,
		NULL, NULL);
}


static status_t
acpi_lid_init_driver(device_node *node, void **_driverCookie)
{
	acpi_lid_device_info *device;
	device_node *parent;
	status_t status;

	device = (acpi_lid_device_info *)calloc(1, sizeof(*device));
	if (device == NULL)
		return B_NO_MEMORY;

	device->node = node;

	parent = sDeviceManager->get_parent_node(node);
	sDeviceManager->get_driver(parent, (driver_module_info **)&device->acpi,
		(void **)&device->acpi_cookie);
	sDeviceManager->put_node(parent);

	mutex_init(&device->lock, "ACPI lid status");
	device->last_status = 0;
	device->updated = false;
	device->select_pool = NULL;

	status = device->acpi->install_notify_handler(device->acpi_cookie, ACPI_DEVICE_NOTIFY,
		acpi_lid_notify_handler, device);
	if (status != B_OK) {
		ERROR("can't install notify handler\n");
	}

	// The firmware only notifies changes: what it is now (a reader that
	// took 0 for a closed lid would put the machine to sleep at boot)
	MutexLocker locker(device->lock);
	acpi_lid_read_status(device);

	*_driverCookie = device;
	return B_OK;
}


static void
acpi_lid_uninit_driver(void *driverCookie)
{
	acpi_lid_device_info *device = (acpi_lid_device_info *)driverCookie;

	device->acpi->remove_notify_handler(device->acpi_cookie, ACPI_DEVICE_NOTIFY,
		acpi_lid_notify_handler);

	mutex_destroy(&device->lock);
	free(device);
}


static status_t
acpi_lid_register_child_devices(void *_cookie)
{
	acpi_lid_device_info *device = (acpi_lid_device_info *)_cookie;
	char name[B_DEV_NAME_LENGTH];

	int id = sDeviceManager->create_id(ACPI_LID_PATHID_GENERATOR);
	if (id < 0) {
		ERROR("register_child_devices: couldn't create a path_id\n");
		return B_ERROR;
	}

	snprintf(name, sizeof(name), ACPI_LID_BASENAME, id);

	status_t status = sDeviceManager->publish_device(device->node, name,
		ACPI_LID_DEVICE_MODULE_NAME);
	if (status != B_OK)
		sDeviceManager->free_id(ACPI_LID_PATHID_GENERATOR, id);
	return status;
}


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info **)&sDeviceManager },
	{}
};


driver_module_info acpi_lid_driver_module = {
	{
		ACPI_LID_MODULE_NAME,
		0,
		NULL
	},

	acpi_lid_support,
	acpi_lid_register_device,
	acpi_lid_init_driver,
	acpi_lid_uninit_driver,
	acpi_lid_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};


struct device_module_info acpi_lid_device_module = {
	{
		ACPI_LID_DEVICE_MODULE_NAME,
		0,
		NULL
	},

	acpi_lid_init_device,
	acpi_lid_uninit_device,
	NULL,

	acpi_lid_open,
	acpi_lid_close,
	acpi_lid_free,
	acpi_lid_read,
	acpi_lid_write,
	NULL,
	acpi_lid_control,
	acpi_lid_select,
	acpi_lid_deselect
};

module_info *modules[] = {
	(module_info *)&acpi_lid_driver_module,
	(module_info *)&acpi_lid_device_module,
	NULL
};
