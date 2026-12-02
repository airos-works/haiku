/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_AOP_MODULE_H
#define APPLE_AOP_MODULE_H


/*!	The always-on processor (AOP) of Apple Silicon Macs, as a module
	(src/add-ons/kernel/generic/apple_aop): it starts the coprocessor once,
	when it is first asked for, and keeps it (B_KEEP_LOADED). Its services
	are published by thin legacy drivers, which may come and go (the device
	file system reloads an idle legacy driver whenever it finds it again):

	- apple_aop_audio: /dev/audio/hmulti/apple_aop/0, the built-in
	  microphones (multi_audio);
	- apple_aop_als: /dev/sensor/apple_als/0, the ambient light sensor (read
	  as acpi_als' devices: the illuminance in lux and a new line).

	"enable false" in the settings file "apple_aop" leaves the AOP alone,
	"microphones false" and "light_sensor false" leave out one service.
*/


#include <module.h>


#define APPLE_AOP_MODULE_NAME		"generic/apple_aop/v1"

#define APPLE_AOP_MICROPHONES_DEVICE	"audio/hmulti/apple_aop/0"
#define APPLE_AOP_LIGHT_SENSOR_DEVICE	"sensor/apple_als/0"


typedef struct apple_aop_module_info {
	module_info	info;

	// the microphones: a multi_audio device
	bool		(*has_microphones)(void);
	void		(*microphones_opened)(void);
	void		(*microphones_closed)(void);
	status_t	(*microphones_control)(uint32 op, void* buffer,
					size_t length);

	// the light sensor: runs while it is open
	bool		(*has_light_sensor)(void);
	status_t	(*light_sensor_open)(void);
	void		(*light_sensor_close)(void);
	status_t	(*light_sensor_read)(off_t position, void* buffer,
					size_t* _length);
	status_t	(*light_sensor_control)(uint32 op, void* buffer,
					size_t length);
} apple_aop_module_info;


#endif	// APPLE_AOP_MODULE_H
