/*
 * Copyright 2020, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _SMBIOS_MODULE_H_
#define _SMBIOS_MODULE_H_


#include <OS.h>
#include <module.h>


typedef struct smbios_module_info {
	module_info	info;

	bool	(*match_vendor_product)(const char* vendor, const char* product);
	uint8	(*chassis_type)();
		// the System Enclosure's type (SMBIOS_CHASSIS_*), 0 when unknown
} smbios_module_info;


// SMBIOS 3.x, 7.4.1: the types of a system enclosure
enum {
	SMBIOS_CHASSIS_OTHER		= 0x01,
	SMBIOS_CHASSIS_UNKNOWN		= 0x02,
	SMBIOS_CHASSIS_DESKTOP		= 0x03,
	SMBIOS_CHASSIS_PORTABLE		= 0x08,
	SMBIOS_CHASSIS_LAPTOP		= 0x09,
	SMBIOS_CHASSIS_NOTEBOOK		= 0x0a,
	SMBIOS_CHASSIS_SUB_NOTEBOOK	= 0x0e,
	SMBIOS_CHASSIS_TABLET		= 0x1e,
	SMBIOS_CHASSIS_CONVERTIBLE	= 0x1f,
	SMBIOS_CHASSIS_DETACHABLE	= 0x20
};


#define SMBIOS_MODULE_NAME "generic/smbios/driver_v1"


#endif	// _SMBIOS_MODULE_H_
