/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The video decoder of Apple's M1 ("apple,t8103-avd"), as
 * /dev/video/apple_avd/0 (headers/private/drivers/apple_avd.h). The work is
 * AppleAVD's; this is the legacy driver around it.
 *
 * On by default (since 2026-12-04); off if
 * /boot/home/config/settings/kernel/drivers/apple_avd says
 *
 *	enable false
 *
 * "interrupts false" there leaves the block's Cortex-M3 off and polls the
 * status register while a picture decodes (as before #293).
 */


#include <new>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <Drivers.h>
#include <KernelExport.h>
#include <driver_settings.h>
#include <kernel.h>
#include <shutdown_hooks.h>

extern "C" {
#include <libfdt.h>
}

#include "AppleAVD.h"


#define APPLE_AVD_SETTINGS	"apple_avd"
#define DEVICE_NAME			"video/apple_avd/0"

int32 api_version = B_CUR_DRIVER_API_VERSION;

extern void* gFDT;

static AppleAVD* sAVD;
static const char* sDeviceNames[] = { DEVICE_NAME, NULL };


static int
find_node()
{
	if (gFDT == NULL)
		return -1;
	int node = -1;
	while ((node = fdt_node_offset_by_compatible(gFDT, node,
			"apple,t8103-avd")) >= 0) {
		const char* status = (const char*)fdt_getprop(gFDT, node, "status",
			NULL);
		if (status != NULL && strcmp(status, "okay") != 0)
			continue;
		return node;
	}
	return -1;
}


//	#pragma mark - device hooks


static status_t
avd_open(const char* name, uint32 flags, void** _cookie)
{
	uint32 client;
	status_t status = sAVD->Open(&client);
	if (status != B_OK)
		return status;
	*_cookie = (void*)(addr_t)client;
	return B_OK;
}


static status_t
avd_close(void* cookie)
{
	sAVD->Close((uint32)(addr_t)cookie);
	return B_OK;
}


static status_t
avd_free(void* cookie)
{
	return B_OK;
}


static status_t
avd_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_SUPPORTED;
}


static status_t
avd_write(void* cookie, off_t position, const void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_SUPPORTED;
}


static status_t
avd_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	uint32 client = (uint32)(addr_t)cookie;
	switch (op) {
		case APPLE_AVD_GET_INFO:
		{
			if (buffer == NULL || length < sizeof(apple_avd_info))
				return B_BAD_VALUE;
			apple_avd_info info;
			status_t status = sAVD->GetInfo(client, &info);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &info, sizeof(info));
		}

		case APPLE_AVD_ALLOCATE:
		{
			apple_avd_allocate request;
			if (buffer == NULL || length < sizeof(request)
				|| user_memcpy(&request, buffer, sizeof(request)) != B_OK) {
				return B_BAD_VALUE;
			}
			status_t status = sAVD->Allocate(client, &request);
			if (status != B_OK)
				return status;
			if (user_memcpy(buffer, &request, sizeof(request)) != B_OK) {
				sAVD->Free(client, request.buffer);
				return B_BAD_ADDRESS;
			}
			return B_OK;
		}

		case APPLE_AVD_FREE:
		{
			uint32 index;
			if (buffer == NULL || length < sizeof(index)
				|| user_memcpy(&index, buffer, sizeof(index)) != B_OK) {
				return B_BAD_VALUE;
			}
			return sAVD->Free(client, index);
		}

		case APPLE_AVD_SYNC:
		{
			apple_avd_sync request;
			if (buffer == NULL || length < sizeof(request)
				|| user_memcpy(&request, buffer, sizeof(request)) != B_OK) {
				return B_BAD_VALUE;
			}
			return sAVD->Sync(client, request);
		}

		case APPLE_AVD_DECODE:
		{
			// (without "submits": the structure of the first driver)
			apple_avd_decode request;
			memset(&request, 0, sizeof(request));
			size_t size = min_c(length, sizeof(request));
			if (buffer == NULL
				|| size < offsetof(apple_avd_decode, submits)
				|| user_memcpy(&request, buffer, size) != B_OK) {
				return B_BAD_VALUE;
			}
			status_t status = sAVD->Decode(client, request.pipe, request.words,
				request.count, request.submits, request.timeout,
				&request.status, &request.pipe_time);
			if (status != B_OK && status != B_TIMED_OUT)
				return status;
			if (user_memcpy(buffer, &request, size) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}
	}
	return B_DEV_INVALID_IOCTL;
}


static device_hooks sDeviceHooks = {
	avd_open,
	avd_close,
	avd_free,
	avd_control,
	avd_read,
	avd_write
};


static void
avd_shutdown_hook(bool reboot, void* cookie)
{
	if (sAVD != NULL)
		sAVD->Shutdown();
}


//	#pragma mark - driver


status_t
init_hardware()
{
	return find_node() >= 0 ? B_OK : B_DEVICE_NOT_FOUND;
}


status_t
init_driver()
{
	int node = find_node();
	if (node < 0)
		return B_DEVICE_NOT_FOUND;

	void* settings = load_driver_settings(APPLE_AVD_SETTINGS);
	bool enabled = get_driver_boolean_parameter(settings, "enable", true,
		true);
	// "interrupts false": the status register is polled instead (#293)
	bool interrupts = get_driver_boolean_parameter(settings, "interrupts",
		true, true);
	unload_driver_settings(settings);
	if (!enabled) {
		dprintf("apple_avd: off (\"enable false\" in its settings)\n");
		return B_DEVICE_NOT_FOUND;
	}

	sAVD = new(std::nothrow) AppleAVD(node, interrupts);
	if (sAVD == NULL)
		return B_NO_MEMORY;
	status_t status = sAVD->Init();
	if (status != B_OK) {
		dprintf("apple_avd: not used: %s\n", strerror(status));
		delete sAVD;
		sAVD = NULL;
		return status;
	}
	register_shutdown_hook(avd_shutdown_hook, NULL);
	return B_OK;
}


void
uninit_driver()
{
	if (sAVD == NULL)
		return;
	unregister_shutdown_hook(avd_shutdown_hook, NULL);
	delete sAVD;
	sAVD = NULL;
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
