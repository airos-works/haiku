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
#define TPS_DATA_STATUS_DP_CONNECTION	(1u << 8)	// DisplayPort alternate mode
#define TPS_DATA_STATUS_DP_SINK			(1u << 9)	// we would be its sink
#define TPS_DATA_STATUS_DP_PIN(s)		(((s) >> 10) & 3)
	// with the USB 3 bit: the pin assignment (cd321x_dp_pin_assignment())
#define CD321X_DATA_STATUS_HPD_IRQ		(1u << 14)	// Apple's variant
#define CD321X_DATA_STATUS_HPD_LEVEL	(1u << 15)	// a display is there
#define TPS_DATA_STATUS_TBT_CONNECTION	(1u << 16)
#define CD321X_DATA_STATUS_USB4			(1u << 23)

// DP SID Status register (0x58): a mode status byte and four VDOs of the
// VESA DisplayPort Alt Mode standard, low byte first
#define TPS_DP_SID_STATUS				0x58
#define TPS_DP_SID_STATUS_SIZE			17

struct cd321x_dp_sid_status {
	uint8_t		mode_status;
	uint32_t	status_tx;	// DP Status VDO we sent
	uint32_t	status_rx;	// DP Status VDO of the partner (HPD state)
	uint32_t	configure;	// the Configure VDO (pin assignment chosen)
	uint32_t	mode_data;	// the partner's DP Capabilities VDO
};

// DP Status VDO (VESA DisplayPort Alt Mode on USB Type-C, 5.2.2)
#define DP_STATUS_CONNECTED(v)			((v) & 3)	// 1 DFP_D, 2 UFP_D, 3 both
#define DP_STATUS_POWER_LOW				(1u << 2)
#define DP_STATUS_ENABLED				(1u << 3)
#define DP_STATUS_MULTI_FUNCTION		(1u << 4)
#define DP_STATUS_USB_CONFIG_REQUEST	(1u << 5)
#define DP_STATUS_EXIT_REQUEST			(1u << 6)
#define DP_STATUS_HPD_STATE				(1u << 7)
#define DP_STATUS_IRQ_HPD				(1u << 8)
// Configure VDO (5.2.3)
#define DP_CONFIGURE_SELECT(v)			((v) & 3)	// 0 USB, 1 as DFP_D, 2 as UFP_D
#define DP_CONFIGURE_SIGNALLING(v)		(((v) >> 2) & 0xf)
#define DP_CONFIGURE_PINS(v)			(((v) >> 8) & 0xff)	// bit 0: A
// DP Capabilities VDO (5.2.1)
#define DP_CAPS_PORT(v)					((v) & 3)	// 1 UFP_D, 2 DFP_D, 3 both
#define DP_CAPS_SIGNALLING(v)			(((v) >> 2) & 0xf)
#define DP_CAPS_RECEPTACLE				(1u << 6)
#define DP_CAPS_DFP_D_PINS(v)			(((v) >> 8) & 0xff)
#define DP_CAPS_UFP_D_PINS(v)			(((v) >> 16) & 0xff)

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

/*!	The DisplayPort pin assignment the port controller entered ('A' to
	'F', TI's encoding: the two Data Status bits and its USB 3 bit), or 0
	without a DisplayPort connection. C and E put DisplayPort on all four
	lanes, D on two of them next to USB 3.
*/
char cd321x_dp_pin_assignment(uint32_t dataStatus);

//!	The DP SID Status register's bytes (TPS_DP_SID_STATUS_SIZE of them).
void cd321x_parse_dp_sid(const uint8_t* bytes, cd321x_dp_sid_status* status);

/*!	A line on the DisplayPort alternate mode: the Data Status register's
	part and, if \a sid is not NULL, what the VDOs say.
*/
void cd321x_describe_dp(uint32_t dataStatus, const cd321x_dp_sid_status* sid,
	char* buffer, size_t size);

//!	The connector's "label" ("USB-C Back-left"), or NULL.
const char* cd321x_fdt_label(const void* fdt, int node);


#endif	// CD321X_PORT_H
