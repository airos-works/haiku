/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The ambient light sensor of Apple Silicon Macs, /dev/sensor/apple_als/0:
 * read as acpi_als' devices are (the illuminance in lux, a whole number,
 * and a new line). The sensor runs while the device is open. Only the
 * device: the always-on processor and its light sensor service are the
 * module's (generic/apple_aop), which stays when this driver is reloaded.
 */


#include <Drivers.h>
#include <KernelExport.h>

#include "apple_aop_module.h"


int32 api_version = B_CUR_DRIVER_API_VERSION;

static apple_aop_module_info* sAOP;
static const char* sDeviceNames[] = { APPLE_AOP_LIGHT_SENSOR_DEVICE, NULL };


static status_t
als_open(const char* name, uint32 flags, void** _cookie)
{
	*_cookie = NULL;
	if (sAOP == NULL)
		return B_NO_INIT;
	return sAOP->light_sensor_open();
}


static status_t
als_close(void* cookie)
{
	if (sAOP != NULL)
		sAOP->light_sensor_close();
	return B_OK;
}


static status_t
als_free(void* cookie)
{
	return B_OK;
}


static status_t
als_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	if (sAOP == NULL) {
		*_length = 0;
		return B_NO_INIT;
	}
	return sAOP->light_sensor_read(position, buffer, _length);
}


static status_t
als_write(void* cookie, off_t position, const void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
als_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	if (sAOP == NULL)
		return B_NO_INIT;
	return sAOP->light_sensor_control(op, buffer, length);
}


static device_hooks sDeviceHooks = {
	als_open,
	als_close,
	als_free,
	als_control,
	als_read,
	als_write,
};


status_t
init_hardware()
{
	return B_OK;
}


status_t
init_driver()
{
	apple_aop_module_info* module;
	if (get_module(APPLE_AOP_MODULE_NAME, (module_info**)&module) != B_OK)
		return B_DEVICE_NOT_FOUND;
	if (!module->has_light_sensor()) {
		put_module(APPLE_AOP_MODULE_NAME);
		return B_DEVICE_NOT_FOUND;
	}
	sAOP = module;
	return B_OK;
}


void
uninit_driver()
{
	if (sAOP != NULL) {
		put_module(APPLE_AOP_MODULE_NAME);
		sAOP = NULL;
	}
}


const char**
publish_devices()
{
	return sDeviceNames;
}


device_hooks*
find_device(const char* name)
{
	return &sDeviceHooks;
}
