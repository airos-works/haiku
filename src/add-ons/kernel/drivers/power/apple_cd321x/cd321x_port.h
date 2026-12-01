/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef CD321X_PORT_H
#define CD321X_PORT_H


/*!	What of the driver needs neither the kernel nor the chip: the meaning of
	the status registers, and the way from a port controller's node in the
	device tree to the USB controller behind its port. Apart, so that it
	can be tried on a build machine (test/).
*/


#include <stddef.h>
#include <stdint.h>


// Status register (0x1a)
#define TPS_STATUS_PLUG_PRESENT			(1u << 0)
#define TPS_STATUS_CONNECTION_STATE(s)	(((s) >> 1) & 7)
#define  TPS_CONNECTION_NONE			0
#define  TPS_CONNECTION_DISABLED		1
#define  TPS_CONNECTION_AUDIO			2
#define  TPS_CONNECTION_DEBUG			3
#define  TPS_CONNECTION_NONE_RA			4	// a cable with nothing behind it
#define  TPS_CONNECTION_CONNECTED		6
#define  TPS_CONNECTION_CONNECTED_RA	7
#define TPS_STATUS_PLUG_FLIPPED			(1u << 4)
#define TPS_STATUS_PORT_ROLE_SOURCE		(1u << 5)
#define TPS_STATUS_DATA_ROLE_DFP		(1u << 6)

// Data Status register (0x5f)
#define TPS_DATA_STATUS_CONNECTION		(1u << 0)
#define TPS_DATA_STATUS_USB2			(1u << 4)
#define TPS_DATA_STATUS_USB3			(1u << 5)
#define TPS_DATA_STATUS_DATA_ROLE_UFP	(1u << 7)

enum cd321x_role {
	CD321X_ROLE_NONE = 0,	// nothing plugged in
	CD321X_ROLE_HOST,		// we are the host of what is plugged in
	CD321X_ROLE_DEVICE		// anything else that is plugged in
};


/*!	The port's role for the USB controller. Host only if everything says so:
	a plug, a connection, the Status register's data role "downstream facing
	port", and a Data Status register that was read and does not say
	"upstream facing port". Whatever is plugged in otherwise (a host, a
	charger, an accessory, a controller that could not be read) counts as
	"device": the one role for which the USB controller is left alone.
*/
cd321x_role cd321x_port_role(uint32_t status, bool dataStatusValid,
	uint32_t dataStatus);

/*!	The USB controller behind the port of the port controller at \a node of
	the device tree \a fdt: the remote end of the connector's port 0 (its
	high speed lines), from there upwards to the first node with a
	"compatible". Negative if the tree does not say.
*/
int cd321x_fdt_usb_controller(const void* fdt, int node);

//!	The connector's "label" ("USB-C Back-left"), or NULL.
const char* cd321x_fdt_label(const void* fdt, int node);


#endif	// CD321X_PORT_H
