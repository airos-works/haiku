/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*	The sensors of Apple Silicon Macs' system management controller, read
	through the apple_smc module:

	- /dev/power/apple_smc_thermal/<n>, one for each temperature, in the
	  text form of the other thermal drivers (acpi_thermal, rpi_thermal):
	  programs like AirTop read them as they read those;
	- /dev/power/apple_smc/sensors, every sensor as a line of text
	  ("PSTR Total System Power: 17.600 W"), for whoever looks.

	Which sensors: those the device tree lists (the node "hwmon" of the
	controller: on the M1 iMac total system power, AC input power, voltage
	and current, the NAND flash's temperature, a 3.8 V rail it does not
	have), and a few keys more if the machine has them: the fan's speed
	and the temperatures OpenBSD's aplsmc(4) reads. A key is used only if
	the controller says it is a 32 bit float ("flt "). Each read asks the
	controller; nothing is written to it, and the fan is not steered.

	Settings (/boot/home/config/settings/kernel/drivers/apple_smc_sensors):
		enable false	publish nothing
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Drivers.h>
#include <KernelExport.h>
#include <driver_settings.h>

#include "apple_smc.h"

extern "C" {
#include <libfdt.h>
}


extern void* gFDT;

int32 api_version = B_CUR_DRIVER_API_VERSION;

#define TRACE(x...) dprintf("apple_smc_sensors: " x)

#define MAX_SENSORS			16
#define SMC_TYPE_FLOAT		APPLE_SMC_KEY('f', 'l', 't', ' ')


enum sensor_kind {
	KIND_POWER,
	KIND_TEMPERATURE,
	KIND_VOLTAGE,
	KIND_CURRENT,
	KIND_FAN
};

struct sensor {
	uint32		key;
	char		key_name[5];
	char		label[48];
	sensor_kind	kind;
	int32		thermal_index;
		// its /dev/power/apple_smc_thermal/<n>, or -1
};

// keys beyond the device tree's: OpenBSD's aplsmc(4) reads these where a
// Mac has them
static const struct {
	const char*	key;
	const char*	label;
	sensor_kind	kind;
} kExtraSensors[] = {
	{ "F0Ac", "Fan Speed", KIND_FAN },
	{ "TW0P", "Wireless Temperature", KIND_TEMPERATURE },
	{ "Ts0P", "Palm Rest Temperature", KIND_TEMPERATURE },
	{ "Ts1P", "Palm Rest Temperature 2", KIND_TEMPERATURE },
	{ "TB0T", "Battery Temperature", KIND_TEMPERATURE },
	{ "TCHP", "Charger Temperature", KIND_TEMPERATURE },
};

static apple_smc_module_info* sSMC;
static sensor sSensors[MAX_SENSORS];
static int32 sSensorCount;
static int32 sThermalCount;
static char sNames[MAX_SENSORS + 1][48];
static const char* sDeviceNames[MAX_SENSORS + 2];


/*!	An IEEE 754 single as thousandths, without floating point. */
static int64
float_to_milli(uint32 bits)
{
	int exponent = (int)((bits >> 23) & 0xff) - 127;
	if (exponent < -20)
		return 0;
	if (exponent > 30)
		exponent = 30;
	int64 mantissa = (int64)((bits & 0x7fffff) | 0x800000) * 1000;
	int64 value = exponent < 23 ? mantissa >> (23 - exponent)
		: mantissa << (exponent - 23);
	return (bits >> 31) != 0 ? -value : value;
}


static status_t
read_sensor(const sensor& sensor, int64* _milli)
{
	uint32 bits = 0;
	size_t size = 0;
	status_t status = sSMC->read_key(sensor.key, &bits, sizeof(bits), &size);
	if (status != B_OK)
		return status;
	if (size != sizeof(bits))
		return B_BAD_DATA;
	*_milli = float_to_milli(bits);
	return B_OK;
}


static const char*
unit_of(sensor_kind kind)
{
	switch (kind) {
		case KIND_POWER:
			return "W";
		case KIND_TEMPERATURE:
			return "C";
		case KIND_VOLTAGE:
			return "V";
		case KIND_CURRENT:
			return "A";
		case KIND_FAN:
			return "rpm";
	}
	return "";
}


static bool
add_sensor(const char* key, const char* label, sensor_kind kind)
{
	if (sSensorCount >= MAX_SENSORS || strlen(key) != 4)
		return false;
	uint32 smcKey = APPLE_SMC_KEY(key[0], key[1], key[2], key[3]);
	for (int32 i = 0; i < sSensorCount; i++) {
		if (sSensors[i].key == smcKey)
			return false;
	}

	uint8 size = 0;
	uint32 type = 0;
	status_t status = sSMC->get_key_info(smcKey, &size, &type);
	if (status != B_OK || type != SMC_TYPE_FLOAT || size != 4) {
		TRACE("%s (%s): not used: %s\n", key, label, status != B_OK
			? strerror(status) : "not a 32 bit float");
		return false;
	}

	sensor& sensor = sSensors[sSensorCount++];
	sensor.key = smcKey;
	strlcpy(sensor.key_name, key, sizeof(sensor.key_name));
	strlcpy(sensor.label, label, sizeof(sensor.label));
	sensor.kind = kind;
	sensor.thermal_index = kind == KIND_TEMPERATURE ? sThermalCount++ : -1;
	return true;
}


//! The device tree's sensors: the subnodes of the controller's "hwmon".
static void
add_tree_sensors()
{
	int smc = fdt_node_offset_by_compatible(gFDT, -1, "apple,smc");
	int hwmon = smc < 0 ? -1 : fdt_subnode_offset(gFDT, smc, "hwmon");
	if (hwmon < 0)
		return;
	int node;
	fdt_for_each_subnode(node, gFDT, hwmon) {
		int length;
		const char* key = (const char*)fdt_getprop(gFDT, node,
			"apple,key-id", &length);
		if (key == NULL || length != 5 || key[4] != '\0')
			continue;
		const char* label = (const char*)fdt_getprop(gFDT, node, "label",
			&length);
		if (label == NULL || length <= 0 || label[length - 1] != '\0')
			label = key;
		const char* name = fdt_get_name(gFDT, node, NULL);
		if (name == NULL)
			continue;
		sensor_kind kind;
		if (strncmp(name, "power-", 6) == 0)
			kind = KIND_POWER;
		else if (strncmp(name, "temperature-", 12) == 0)
			kind = KIND_TEMPERATURE;
		else if (strncmp(name, "voltage-", 8) == 0)
			kind = KIND_VOLTAGE;
		else if (strncmp(name, "current-", 8) == 0)
			kind = KIND_CURRENT;
		else if (strncmp(name, "fan-", 4) == 0)
			kind = KIND_FAN;
		else
			continue;
		add_sensor(key, label, kind);
	}
}


//	#pragma mark - device


#define ALL_SENSORS		-1


static status_t
sensors_open(const char* name, uint32 flags, void** _cookie)
{
	for (int32 i = 0; sDeviceNames[i] != NULL; i++) {
		if (strcmp(name, sDeviceNames[i]) != 0)
			continue;
		// the first name is the list of all, then the temperatures
		int32 index = ALL_SENSORS;
		if (i > 0) {
			for (int32 j = 0; j < sSensorCount; j++) {
				if (sSensors[j].thermal_index == i - 1)
					index = j;
			}
		}
		*_cookie = (void*)(addr_t)(index + 1);
		return B_OK;
	}
	return B_ENTRY_NOT_FOUND;
}


static status_t
sensors_close(void* cookie)
{
	return B_OK;
}


static status_t
sensors_free(void* cookie)
{
	return B_OK;
}


static int32
sensor_index(void* cookie)
{
	return (int32)(addr_t)cookie - 1;
}


static status_t
sensors_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	int32 index = sensor_index(cookie);
	if (op == B_GET_DEVICE_NAME && index >= 0) {
		// what ActivityMonitor shows as the thermal zone's name
		const char* label = sSensors[index].label;
		return user_strlcpy((char*)buffer, label, length) >= B_OK
			? B_OK : B_BAD_ADDRESS;
	}
	return B_DEV_INVALID_IOCTL;
}


static int
format_milli(char* text, size_t size, int64 milli, int decimals)
{
	bool negative = milli < 0;
	if (negative)
		milli = -milli;
	if (decimals == 1) {
		return snprintf(text, size, "%s%" B_PRId64 ".%" B_PRId64,
			negative ? "-" : "", milli / 1000, (milli % 1000) / 100);
	}
	if (decimals == 0) {
		return snprintf(text, size, "%s%" B_PRId64, negative ? "-" : "",
			(milli + 500) / 1000);
	}
	return snprintf(text, size, "%s%" B_PRId64 ".%03" B_PRId64,
		negative ? "-" : "", milli / 1000, milli % 1000);
}


static status_t
sensors_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	if (position > 0) {
		*_length = 0;
		return B_OK;
	}

	char text[1536];
	size_t length = 0;
	int32 index = sensor_index(cookie);
	if (index >= 0) {
		// a thermal driver's form
		int64 milli;
		status_t status = read_sensor(sSensors[index], &milli);
		if (status != B_OK)
			return status;
		char value[32];
		format_milli(value, sizeof(value), milli, 1);
		length = snprintf(text, sizeof(text),
			"  Current Temperature: %s C\n", value);
	} else {
		for (int32 i = 0; i < sSensorCount && length < sizeof(text); i++) {
			const sensor& sensor = sSensors[i];
			int64 milli;
			status_t status = read_sensor(sensor, &milli);
			char value[32];
			if (status == B_OK) {
				format_milli(value, sizeof(value), milli,
					sensor.kind == KIND_FAN ? 0 : 3);
			} else
				strlcpy(value, strerror(status), sizeof(value));
			length += snprintf(text + length, sizeof(text) - length,
				"%s %s: %s%s%s\n", sensor.key_name, sensor.label, value,
				status == B_OK ? " " : "",
				status == B_OK ? unit_of(sensor.kind) : "");
		}
	}
	if (length > sizeof(text) - 1)
		length = sizeof(text) - 1;

	if (length > *_length)
		length = *_length;
	if (user_memcpy(buffer, text, length) != B_OK)
		return B_BAD_ADDRESS;
	*_length = length;
	return B_OK;
}


static status_t
sensors_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static device_hooks sDeviceHooks = {
	sensors_open,
	sensors_close,
	sensors_free,
	sensors_control,
	sensors_read,
	sensors_write
};


//	#pragma mark - driver


status_t
init_hardware()
{
	if (gFDT == NULL
		|| fdt_node_offset_by_compatible(gFDT, -1, "apple,smc") < 0)
		return B_DEVICE_NOT_FOUND;
	return B_OK;
}


status_t
init_driver()
{
	if (init_hardware() != B_OK)
		return B_DEVICE_NOT_FOUND;

	void* settings = load_driver_settings("apple_smc_sensors");
	bool enabled = get_driver_boolean_parameter(settings, "enable", true,
		true);
	unload_driver_settings(settings);
	if (!enabled)
		return B_DEVICE_NOT_FOUND;

	status_t status = get_module(APPLE_SMC_MODULE_NAME, (module_info**)&sSMC);
	if (status != B_OK)
		return status;

	sSensorCount = 0;
	sThermalCount = 0;
	add_tree_sensors();
	for (size_t i = 0; i < B_COUNT_OF(kExtraSensors); i++) {
		add_sensor(kExtraSensors[i].key, kExtraSensors[i].label,
			kExtraSensors[i].kind);
	}
	if (sSensorCount == 0) {
		TRACE("no sensors\n");
		put_module(APPLE_SMC_MODULE_NAME);
		sSMC = NULL;
		return B_DEVICE_NOT_FOUND;
	}

	int32 count = 0;
	strlcpy(sNames[count], "power/apple_smc/sensors", sizeof(sNames[0]));
	sDeviceNames[count] = sNames[count];
	count++;
	for (int32 i = 0; i < sThermalCount; i++) {
		snprintf(sNames[count], sizeof(sNames[0]),
			"power/apple_smc_thermal/%" B_PRId32, i);
		sDeviceNames[count] = sNames[count];
		count++;
	}
	sDeviceNames[count] = NULL;

	TRACE("%" B_PRId32 " sensors, %" B_PRId32 " of them temperatures\n",
		sSensorCount, sThermalCount);
	return B_OK;
}


void
uninit_driver()
{
	if (sSMC != NULL) {
		put_module(APPLE_SMC_MODULE_NAME);
		sSMC = NULL;
	}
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
