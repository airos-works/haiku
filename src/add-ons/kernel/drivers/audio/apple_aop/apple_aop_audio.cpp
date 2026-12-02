/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The built-in microphones of Apple Silicon Macs as a multi_audio device,
 * /dev/audio/hmulti/apple_aop/0. Only the device: the always-on processor
 * and its audio service are the module's (generic/apple_aop), which stays
 * when this driver is reloaded.
 */


#include <Drivers.h>
#include <KernelExport.h>

#include "apple_aop_module.h"


int32 api_version = B_CUR_DRIVER_API_VERSION;

static apple_aop_module_info* sAOP;
static const char* sDeviceNames[] = { APPLE_AOP_MICROPHONES_DEVICE, NULL };


static status_t
mics_open(const char* name, uint32 flags, void** _cookie)
{
	*_cookie = NULL;
	if (sAOP == NULL)
		return B_NO_INIT;
	sAOP->microphones_opened();
	return B_OK;
}


static status_t
mics_close(void* cookie)
{
	if (sAOP != NULL)
		sAOP->microphones_closed();
	return B_OK;
}


static status_t
mics_free(void* cookie)
{
	return B_OK;
}


static status_t
mics_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
mics_write(void* cookie, off_t position, const void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
mics_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	if (sAOP == NULL)
		return B_NO_INIT;
	return sAOP->microphones_control(op, buffer, length);
}


static device_hooks sDeviceHooks = {
	mics_open,
	mics_close,
	mics_free,
	mics_control,
	mics_read,
	mics_write,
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
	if (!module->has_microphones()) {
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
