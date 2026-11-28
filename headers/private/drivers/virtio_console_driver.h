/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _VIRTIO_CONSOLE_DRIVER_H
#define _VIRTIO_CONSOLE_DRIVER_H


#include <Drivers.h>


/*!	The virtio_console driver publishes every port of a VirtIO serial device
	("virtio-serial" in QEMU) as /dev/misc/virtio_ports/<name>, where <name> is
	the name the host gave the port (for example "com.redhat.spice.0"), or
	"port<n>" for a port without one.

	A port is a byte stream: read() blocks until the host has sent something,
	write() returns once the host has taken the data. Opening the port tells
	the host that a program in the guest is listening; closing it tells the
	host it has gone.
*/
#define VIRTIO_PORTS_DEVICE_DIRECTORY	"/dev/misc/virtio_ports"


enum {
	// Returns (uint32) whether the host side of the port is connected.
	VIRTIO_PORT_GET_HOST_CONNECTED = B_DEVICE_OP_CODES_END + 0x7600,
	// Blocks until the host side's connection state differs from the
	// (uint32) value passed in, then returns the new state like the call
	// above. Interrupted with B_INTERRUPTED when the port is closed.
	VIRTIO_PORT_WAIT_HOST_CONNECTED,
};


#endif	// _VIRTIO_CONSOLE_DRIVER_H
