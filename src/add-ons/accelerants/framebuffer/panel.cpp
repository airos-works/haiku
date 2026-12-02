/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Brightness and DPMS for a frame buffer whose panel has a backlight
	driver of its own (panel_control.h): the first device under /dev/panel.
	Without one these hooks are not offered.
*/


#include "accelerant_protos.h"
#include "accelerant.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <panel_control.h>


static int sPanel = -1;
static uint32 sPanelFlags = 0;


void
framebuffer_open_panel(void)
{
	if (sPanel >= 0)
		return;
	DIR* directory = opendir(PANEL_CONTROL_DIRECTORY);
	if (directory == NULL)
		return;
	while (struct dirent* entry = readdir(directory)) {
		if (entry->d_name[0] == '.')
			continue;
		char path[B_PATH_NAME_LENGTH];
		snprintf(path, sizeof(path), "%s/%s", PANEL_CONTROL_DIRECTORY,
			entry->d_name);
		int fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			continue;
		panel_info info;
		if (ioctl(fd, PANEL_GET_INFO, &info, sizeof(info)) == 0
			&& info.version == PANEL_CONTROL_VERSION
			&& (info.flags & (PANEL_HAS_BRIGHTNESS | PANEL_HAS_POWER)) != 0) {
			sPanel = fd;
			sPanelFlags = info.flags;
			break;
		}
		close(fd);
	}
	closedir(directory);
}


void
framebuffer_close_panel(void)
{
	if (sPanel >= 0)
		close(sPanel);
	sPanel = -1;
	sPanelFlags = 0;
}


bool
framebuffer_has_panel_brightness(void)
{
	return sPanel >= 0 && (sPanelFlags & PANEL_HAS_BRIGHTNESS) != 0;
}


bool
framebuffer_has_panel_power(void)
{
	return sPanel >= 0 && (sPanelFlags & PANEL_HAS_POWER) != 0;
}


status_t
framebuffer_set_brightness(float brightness)
{
	if (sPanel < 0)
		return B_UNSUPPORTED;
	if (ioctl(sPanel, PANEL_SET_BRIGHTNESS, &brightness, sizeof(brightness))
			!= 0) {
		return errno;
	}
	return B_OK;
}


status_t
framebuffer_get_brightness(float* _brightness)
{
	if (sPanel < 0 || _brightness == NULL)
		return B_UNSUPPORTED;
	if (ioctl(sPanel, PANEL_GET_BRIGHTNESS, _brightness, sizeof(float)) != 0)
		return errno;
	return B_OK;
}


uint32
framebuffer_dpms_capabilities(void)
{
	return framebuffer_has_panel_power()
		? B_DPMS_ON | B_DPMS_STAND_BY | B_DPMS_SUSPEND | B_DPMS_OFF
		: B_DPMS_ON;
}


uint32
framebuffer_dpms_mode(void)
{
	uint32 on = 1;
	if (sPanel >= 0)
		ioctl(sPanel, PANEL_GET_POWER, &on, sizeof(on));
	return on != 0 ? B_DPMS_ON : B_DPMS_OFF;
}


/*!	Every "off" state is the backlight off: the picture stays, and comes
	back at once.
*/
status_t
framebuffer_set_dpms_mode(uint32 mode)
{
	if (!framebuffer_has_panel_power())
		return mode == B_DPMS_ON ? B_OK : B_UNSUPPORTED;
	uint32 on;
	switch (mode) {
		case B_DPMS_ON:
			on = 1;
			break;
		case B_DPMS_STAND_BY:
		case B_DPMS_SUSPEND:
		case B_DPMS_OFF:
			on = 0;
			break;
		default:
			return B_BAD_VALUE;
	}
	if (ioctl(sPanel, PANEL_SET_POWER, &on, sizeof(on)) != 0)
		return errno;
	return B_OK;
}
