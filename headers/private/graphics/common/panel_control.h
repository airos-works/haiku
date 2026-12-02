/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef PANEL_CONTROL_H
#define PANEL_CONTROL_H


/*!	A built-in panel's backlight, for a display whose picture is drawn by
	someone else: a frame buffer the firmware set up, with a driver of its
	own for the backlight (Apple Silicon Macs' display coprocessor, say).
	Such a driver publishes a device under PANEL_CONTROL_DIRECTORY; the
	frame buffer accelerant opens the first one it finds and offers its
	brightness and power as the accelerant's brightness and DPMS hooks.
*/


#include <Drivers.h>


#define PANEL_CONTROL_DIRECTORY		"/dev/panel"
#define PANEL_CONTROL_VERSION		1

enum {
	PANEL_GET_INFO = B_DEVICE_OP_CODES_END + 0x5000,
	PANEL_GET_BRIGHTNESS,		// float, 0 (dim, never off) to 1
	PANEL_SET_BRIGHTNESS,		// float
	PANEL_GET_POWER,			// uint32: 1 on, 0 the backlight off
	PANEL_SET_POWER,			// uint32
};

enum {
	PANEL_HAS_BRIGHTNESS	= 1 << 0,
	PANEL_HAS_POWER			= 1 << 1,
	PANEL_READY				= 1 << 2,
		// what is set is applied at once; before that it is kept and
		// applied when the driver is ready
};

typedef struct panel_info {
	uint32	version;
	uint32	flags;
	uint32	maximum_nits;
	uint32	nits;
		// what the panel shows now, if known (0 if not)
	char	name[32];
} panel_info;


#endif	// PANEL_CONTROL_H
