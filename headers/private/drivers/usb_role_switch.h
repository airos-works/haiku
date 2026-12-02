/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _USB_ROLE_SWITCH_H
#define _USB_ROLE_SWITCH_H


#include <module.h>


/*	What a USB Type-C port controller tells the USB controller behind its
	port: that something was plugged in or pulled, and which data role the
	port has taken. The xHCI driver offers this for the controllers whose
	port cannot go without it (the DWC3 cores of Apple Silicon Macs, which
	have to be reset and set up again for every new connection); the port
	controller's driver (apple_cd321x) asks for the module when it has
	something to say. A controller the module does not know is not an
	error: the port then works as it does without a port controller driver.
*/

#define USB_ROLE_SWITCH_MODULE_NAME "busses/usb/xhci/role_switch/v1"

enum {
	USB_PORT_ROLE_NONE = 0,
		// nothing is plugged in
	USB_PORT_ROLE_HOST,
		// the port is a downstream facing port: devices attach to it
	USB_PORT_ROLE_DEVICE
		// the port is an upstream facing port: a host is on the other end
};

// the plug is in upside down (matters to the SuperSpeed lanes only)
#define USB_PORT_ROLE_FLIPPED	0x1
// what the port controller's driver found at its start, told once: not a
// change (the USB controller has already seen what is plugged in)
#define USB_PORT_ROLE_INITIAL	0x2

struct usb_role_switch_module_info {
	module_info	info;

	/*!	\a fdtNode is the offset of the USB controller's node in the
		kernel's device tree, \a role the port's new role, to be called on
		changes only, from a thread.
		B_ENTRY_NOT_FOUND: no controller with that node is known here.
		B_NOT_ALLOWED: the controller's settings say to leave it alone.
	*/
	status_t	(*set_role)(uint32 fdtNode, uint32 role, uint32 flags);
};


#endif	// _USB_ROLE_SWITCH_H
