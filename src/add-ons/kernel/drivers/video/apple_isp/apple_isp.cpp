/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The built-in camera of Apple Silicon Macs (M1: "apple,t8103-isp"), as
 * /dev/video/apple_isp/0 (headers/private/drivers/apple_isp.h). The work is
 * AppleISP's; this is the legacy driver around it.
 *
 * It attaches only to a firmware it knows (the device tree's
 * "apple,firmware-compat" 13.5.0) and a node the boot loader gave the
 * firmware's memory to. /boot/home/config/settings/kernel/drivers/apple_isp:
 *
 *	enable false	# leave the camera alone
 *	trace true		# the firmware's log and every command in the syslog
 *	buffers 4		# frame buffers given to the firmware (2 to 8)
 */


#include <new>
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

#include "AppleISP.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_isp: " x)
#define APPLE_ISP_SETTINGS	"apple_isp"
#define DEVICE_NAME			"video/apple_isp/0"

int32 api_version = B_CUR_DRIVER_API_VERSION;

extern void* gFDT;

static AppleISP* sISP;
static const char* sDeviceNames[] = { DEVICE_NAME, NULL };


struct isp_cookie {
	bool	streaming;
};


static int
find_node()
{
	if (gFDT == NULL)
		return -1;
	int node = -1;
	while ((node = fdt_node_offset_by_compatible(gFDT, node,
			"apple,t8103-isp")) >= 0) {
		const char* status = (const char*)fdt_getprop(gFDT, node, "status",
			NULL);
		if (status != NULL && strcmp(status, "okay") != 0)
			continue;
		int length;
		const fdt32_t* compat = (const fdt32_t*)fdt_getprop(gFDT, node,
			"apple,firmware-compat", &length);
		if (compat == NULL || length != 12)
			continue;
		uint32 version = (fdt32_to_cpu(compat[0]) << 16)
			| (fdt32_to_cpu(compat[1]) << 8) | fdt32_to_cpu(compat[2]);
		if (version != ISP_FIRMWARE_13_5) {
			dprintf("apple_isp: firmware %" B_PRIu32 ".%" B_PRIu32 ".%" B_PRIu32
				" is not one this driver knows (13.5.0)\n",
				fdt32_to_cpu(compat[0]), fdt32_to_cpu(compat[1]),
				fdt32_to_cpu(compat[2]));
			continue;
		}
		// the boot loaders give it its heap; without that there is nothing
		// to run the firmware with
		if (fdt_getprop(gFDT, node, "memory-region", NULL) == NULL)
			continue;
		return node;
	}
	return -1;
}


//	#pragma mark - device hooks


static status_t
isp_open(const char* name, uint32 flags, void** _cookie)
{
	isp_cookie* cookie = new(std::nothrow) isp_cookie;
	if (cookie == NULL)
		return B_NO_MEMORY;
	cookie->streaming = false;
	*_cookie = cookie;
	return B_OK;
}


static status_t
isp_close(void* _cookie)
{
	isp_cookie* cookie = (isp_cookie*)_cookie;
	if (cookie->streaming) {
		sISP->Stop();
		cookie->streaming = false;
	}
	return B_OK;
}


static status_t
isp_free(void* cookie)
{
	delete (isp_cookie*)cookie;
	return B_OK;
}


static status_t
isp_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_SUPPORTED;
}


static status_t
isp_write(void* cookie, off_t position, const void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_SUPPORTED;
}


static status_t
isp_control(void* _cookie, uint32 op, void* buffer, size_t length)
{
	isp_cookie* cookie = (isp_cookie*)_cookie;
	switch (op) {
		case APPLE_ISP_GET_INFO:
		{
			if (buffer == NULL || length < sizeof(apple_isp_info))
				return B_BAD_VALUE;
			apple_isp_info info;
			status_t status = sISP->GetInfo(&info);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &info, sizeof(info));
		}

		case APPLE_ISP_START:
		{
			apple_isp_start start;
			if (buffer == NULL || length < sizeof(start)
				|| user_memcpy(&start, buffer, sizeof(start)) != B_OK) {
				return B_BAD_VALUE;
			}
			if (cookie->streaming)
				return B_BUSY;
			status_t status = sISP->Start(start.preset, &start);
			if (status != B_OK)
				return status;
			cookie->streaming = true;
			return user_memcpy(buffer, &start, sizeof(start));
		}

		case APPLE_ISP_STOP:
			if (!cookie->streaming)
				return B_OK;
			cookie->streaming = false;
			return sISP->Stop();

		case APPLE_ISP_READ_FRAME:
		{
			apple_isp_frame frame;
			if (buffer == NULL || length < sizeof(frame)
				|| user_memcpy(&frame, buffer, sizeof(frame)) != B_OK) {
				return B_BAD_VALUE;
			}
			if (!cookie->streaming)
				return B_NO_INIT;
			if (!IS_USER_ADDRESS(frame.buffer))
				return B_BAD_ADDRESS;
			status_t status = sISP->ReadFrame(frame.buffer, frame.buffer_size,
				frame.timeout, &frame.sequence, &frame.dropped,
				&frame.timestamp);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &frame, sizeof(frame));
		}

		case APPLE_ISP_GET_STATS:
		{
			if (buffer == NULL || length < sizeof(apple_isp_stats))
				return B_BAD_VALUE;
			apple_isp_stats stats;
			sISP->GetStats(&stats);
			return user_memcpy(buffer, &stats, sizeof(stats));
		}
	}
	return B_DEV_INVALID_IOCTL;
}


static device_hooks sDeviceHooks = {
	isp_open,
	isp_close,
	isp_free,
	isp_control,
	isp_read,
	isp_write
};


static void
isp_shutdown_hook(bool reboot, void* cookie)
{
	if (sISP != NULL)
		sISP->Shutdown();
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

	void* settings = load_driver_settings(APPLE_ISP_SETTINGS);
	bool enabled = get_driver_boolean_parameter(settings, "enable", true,
		true);
	bool trace = get_driver_boolean_parameter(settings, "trace", false, true);
	const char* buffers = get_driver_parameter(settings, "buffers", "4", "4");
	uint32 bufferCount = strtoul(buffers, NULL, 10);
	unload_driver_settings(settings);
	if (!enabled) {
		dprintf("apple_isp: off (\"enable false\" in its settings)\n");
		return B_DEVICE_NOT_FOUND;
	}

	sISP = new(std::nothrow) AppleISP(node);
	if (sISP == NULL)
		return B_NO_MEMORY;
	status_t status = sISP->Init(trace, bufferCount);
	if (status != B_OK) {
		TRACE_ALWAYS("not used: %s\n", strerror(status));
		delete sISP;
		sISP = NULL;
		return status;
	}
	register_shutdown_hook(isp_shutdown_hook, NULL);
	return B_OK;
}


void
uninit_driver()
{
	if (sISP == NULL)
		return;
	unregister_shutdown_hook(isp_shutdown_hook, NULL);
	delete sISP;
	sISP = NULL;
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
