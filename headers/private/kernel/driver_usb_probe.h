/*
 * Copyright 2027, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_DRIVER_USB_PROBE_H
#define _KERNEL_DRIVER_USB_PROBE_H

#include <USB3.h>


#define USB_DRIVER_PROBE_MODULE_NAME "bus_managers/usb/driver_probe/v1"

struct usb_driver_probe_module {
	module_info info;
	bool (*can_defer)(const char* name, usb_support_descriptor* ids, size_t count);
};

#endif
