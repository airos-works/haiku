/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The ambient light sensor of Apple Silicon Macs: a service ("als") of the
 * always-on processor's firmware, which drives the sensor itself (on the M1
 * iMac an ST VD6286) and sends its readings as reports. The main CPU names
 * the sensor's calibration (Apple's data, aop-als-cal.bin: from the Mac's
 * vendor firmware archive, which apple_firmware_import installs) and the
 * interval of the reports; each report has the illuminance in lux as a
 * float, at a place that depends on the sensor.
 *
 * References: Linux' drivers/iio/light/aop_als.rs and rust/kernel/iio/
 * common/aop_sensors.rs ("GPL-2.0-only OR MIT", used under MIT), m1n1's
 * proxyclient/experiments/aop_als.py and m1n1/fw/aop/ipc.py (MIT).
 *
 * Published as /dev/sensor/apple_als/0, read as acpi_als' devices are: the
 * illuminance in lux, a whole number (cut, as Linux' IIO device gives it)
 * and a new line. The sensor runs while the device is open. Without the
 * calibration the firmware sends no reports: the device cannot be opened
 * then ("Device not ready").
 */


#include "apple_aop.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <FindDirectory.h>
#include <kernel.h>
#include <util/AutoLock.h>


// EPIC subtypes of the calls
#define ALS_GET_PROPERTY			0x0a	// a property of the AOP's driver
#define ALS_SET_PROPERTY			0x04	// one of the light sensor's

// AOP properties
#define AOP_PROPERTY_MANUFACTURER	0x0f	// the sensor's name

// the light sensor's properties
#define ALS_PROPERTY_INTERVAL		0x00	// us between reports; 0: off
#define ALS_PROPERTY_CALIBRATION	0x0b

#define ALS_DEFAULT_INTERVAL		200000
#define ALS_MAX_CALIBRATION			4096
#define ALS_FIRST_REPORT_TIMEOUT	2000000

#define CALIBRATION_FILE			"aop-als-cal.bin"
#define CALIBRATION_PATH			"/firmware/apple_aop/" CALIBRATION_FILE


static const struct {
	const char*	name;
	const char*	part;
	uint32		lux_offset;
} kSensors[] = {
	// what the firmware calls them, and where the lux are in a report
	{ "Redbird", "ST VD6286", 0x28 },
	{ "FireFish2", "CT720", 0x1d },
};


//!	As Linux' IIO device gives it: cut to a whole number, 0 for anything odd.
static uint32
lux_value(float lux)
{
	if (!(lux >= 0.0f))
		return 0;
	if (lux >= 4294967295.0f)
		return 0xffffffff;
	return (uint32)lux;
}


AOPLightSensor::AOPLightSensor(AppleAOP& aop, const aop_service& service)
	:
	fAOP(aop),
	fService(service),
	fLuxOffset(0),
	fOpenCount(0),
	fEnabled(false),
	fEnableCount(0),
	fCalibrated(false),
	fCalibrationMissingLogged(false),
	fInterval(ALS_DEFAULT_INTERVAL),
	fLux(0.0f),
	fReports(0),
	fReportsSinceEnable(0),
	fLastReport(0),
	fBadReports(0)
{
	mutex_init(&fLock, "apple_aop light sensor");
	B_INITIALIZE_SPINLOCK(&fReportLock);
	fReportCondition.Init(this, "apple_aop light sensor report");
	fSensorName[0] = '\0';
}


AOPLightSensor::~AOPLightSensor()
{
	mutex_destroy(&fLock);
}


status_t
AOPLightSensor::_GetProperty(uint32 key, void* output, size_t* _length)
{
	uint32 call[2] = { 0, key };
	uint32 retcode;
	status_t status = fAOP.Call(fService, ALS_GET_PROPERTY, call,
		sizeof(call), &retcode, output, _length);
	if (status != B_OK)
		return status;
	if (retcode != 0) {
		INFO("light sensor: property %#" B_PRIx32 ": the firmware answers %#"
			B_PRIx32 "\n", key, retcode);
	}
	return B_OK;
}


/*!	The firmware's answer is passed on, not judged: the calibration is
	answered with an error code that does not mean it was refused (m1n1 saw
	0xe00002bc for a sensor that logged "ALS sensor is calibrated"), and
	Linux looks at no answer either.
*/
status_t
AOPLightSensor::_SetProperty(uint32 key, const void* data, size_t length,
	uint32* _retcode)
{
	uint8* call = (uint8*)malloc(8 + length);
	if (call == NULL)
		return B_NO_MEMORY;
	memset(call, 0, 8);
	memcpy(call + 4, &key, 4);
	memcpy(call + 8, data, length);
	status_t status = fAOP.Call(fService, ALS_SET_PROPERTY, call, 8 + length,
		_retcode);
	free(call);
	return status;
}


status_t
AOPLightSensor::Init()
{
	char name[20];
	memset(name, 0, sizeof(name));
	size_t length = sizeof(name) - 1;
	status_t status = _GetProperty(AOP_PROPERTY_MANUFACTURER, name, &length);
	if (status != B_OK)
		return status;
	name[min_c(length, sizeof(name) - 1)] = '\0';
	strlcpy(fSensorName, name, sizeof(fSensorName));

	const char* part = NULL;
	for (size_t i = 0; i < B_COUNT_OF(kSensors); i++) {
		if (strcmp(name, kSensors[i].name) == 0) {
			fLuxOffset = kSensors[i].lux_offset;
			part = kSensors[i].part;
			break;
		}
	}
	if (part == NULL) {
		INFO("light sensor: \"%s\" is a sensor of unknown reports\n", name);
		return B_NOT_SUPPORTED;
	}

	fAOP.SetReportHook(fService, &_Report, this);
	INFO("light sensor: \"%s\" (%s) on endpoint %#" B_PRIx32 ", channel %"
		B_PRIu32 ", lux at %#" B_PRIx32 " of its reports\n", name, part,
		fService.endpoint, fService.channel, fLuxOffset);
	return B_OK;
}


void
AOPLightSensor::Uninit()
{
	MutexLocker locker(fLock);
	if (fEnabled)
		_Enable(false);
	locker.Unlock();
	fAOP.SetReportHook(fService, NULL, NULL);
}


/*!	The sensor's calibration, from the file apple_firmware_import installs.
	Sent once: it stays with the firmware.
*/
status_t
AOPLightSensor::_SendCalibration()
{
	static const directory_which kPlaces[] = {
		B_SYSTEM_NONPACKAGED_DATA_DIRECTORY,
		B_SYSTEM_DATA_DIRECTORY
	};

	int fd = -1;
	char path[B_PATH_NAME_LENGTH];
	for (size_t i = 0; i < B_COUNT_OF(kPlaces) && fd < 0; i++) {
		if (find_directory(kPlaces[i], -1, false, path, sizeof(path)) != B_OK)
			continue;
		strlcat(path, CALIBRATION_PATH, sizeof(path));
		fd = open(path, O_RDONLY);
	}
	if (fd < 0) {
		if (!fCalibrationMissingLogged) {
			INFO("light sensor: no calibration (" CALIBRATION_FILE " in "
				"data/firmware/apple_aop, from the Mac's vendor firmware "
				"archive: apple_firmware_import installs it)\n");
			fCalibrationMissingLogged = true;
		}
		return B_ENTRY_NOT_FOUND;
	}

	struct stat stat;
	if (fstat(fd, &stat) != 0 || stat.st_size < 1
		|| stat.st_size > ALS_MAX_CALIBRATION) {
		close(fd);
		INFO("light sensor: %s is no calibration\n", path);
		return B_BAD_DATA;
	}
	uint8* data = (uint8*)malloc(stat.st_size);
	if (data == NULL) {
		close(fd);
		return B_NO_MEMORY;
	}
	ssize_t bytesRead = read(fd, data, stat.st_size);
	close(fd);
	if (bytesRead != stat.st_size) {
		free(data);
		return B_IO_ERROR;
	}

	uint32 retcode;
	status_t status = _SetProperty(ALS_PROPERTY_CALIBRATION, data,
		stat.st_size, &retcode);
	free(data);
	if (status != B_OK) {
		INFO("light sensor: calibration not sent: %s\n", strerror(status));
		return status;
	}
	INFO("light sensor: calibration sent (%s, %" B_PRIdOFF " bytes), the "
		"firmware answers %#" B_PRIx32 "\n", path, stat.st_size, retcode);
	fCalibrated = true;
	return B_OK;
}


/*!	fLock is held. */
status_t
AOPLightSensor::_Enable(bool enable)
{
	if (enable && !fCalibrated) {
		// Without it the firmware switches the sensor on and sends no
		// report (seen on the M1 iMac). The file may come later (the
		// importer runs at boot): tried again at every open.
		status_t status = _SendCalibration();
		if (status != B_OK)
			return B_DEV_NOT_READY;
	}

	{
		InterruptsSpinLocker locker(fReportLock);
		fReportsSinceEnable = 0;
	}

	uint32 interval = enable ? fInterval : 0;
	uint32 retcode;
	status_t status = _SetProperty(ALS_PROPERTY_INTERVAL, &interval,
		sizeof(interval), &retcode);
	if (status != B_OK) {
		INFO("light sensor: interval %" B_PRIu32 " us not set: %s\n",
			interval, strerror(status));
		return status;
	}
	fEnabled = enable;

	InterruptsSpinLocker locker(fReportLock);
	float lux = fLux;
	uint32 reports = fReports;
	locker.Unlock();
	// (the first time in the syslog, then only with "trace": a reader may
	// open the device every second)
	if (enable) {
		if (fEnableCount++ == 0 || gAppleAOPTrace) {
			INFO("light sensor on: a report every %" B_PRIu32 " ms (the "
				"firmware answers %#" B_PRIx32 ")\n", interval / 1000, retcode);
		}
	} else if (gAppleAOPTrace) {
		char luxString[32];
		snprintf(luxString, sizeof(luxString), "%" B_PRIu32 ".%02" B_PRIu32,
			lux_value(lux), lux_value(lux * 100.0f) % 100);
		INFO("light sensor off (the firmware answers %#" B_PRIx32 "): %"
			B_PRIu32 " reports so far, the last %s lux\n", retcode, reports,
			luxString);
	}
	return B_OK;
}


status_t
AOPLightSensor::Open()
{
	MutexLocker locker(fLock);
	if (fOpenCount == 0) {
		status_t status = _Enable(true);
		if (status != B_OK)
			return status;
	}
	fOpenCount++;
	return B_OK;
}


void
AOPLightSensor::Close()
{
	MutexLocker locker(fLock);
	if (fOpenCount > 0 && --fOpenCount == 0 && fEnabled)
		_Enable(false);
}


/*!	The latest reading; right after the sensor was switched on, the first
	report is waited for.
*/
status_t
AOPLightSensor::Read(off_t position, void* buffer, size_t* _length)
{
	if (position != 0 || *_length == 0) {
		*_length = 0;
		return B_OK;
	}

	bigtime_t deadline = system_time() + ALS_FIRST_REPORT_TIMEOUT;
	InterruptsSpinLocker locker(fReportLock);
	while (fReportsSinceEnable == 0) {
		bigtime_t timeout = deadline - system_time();
		if (timeout <= 0) {
			locker.Unlock();
			*_length = 0;
			return B_DEV_NOT_READY;
		}
		ConditionVariableEntry entry;
		fReportCondition.Add(&entry);
		locker.Unlock();
		status_t status = entry.Wait(B_RELATIVE_TIMEOUT | B_CAN_INTERRUPT,
			timeout);
		if (status == B_INTERRUPTED) {
			*_length = 0;
			return status;
		}
		locker.Lock();
	}
	float lux = fLux;
	locker.Unlock();

	char string[16];
	snprintf(string, sizeof(string), "%" B_PRIu32 "\n", lux_value(lux));
	size_t length = min_c(strlen(string), *_length);
	if (IS_USER_ADDRESS(buffer)) {
		if (user_memcpy(buffer, string, length) != B_OK)
			return B_BAD_ADDRESS;
	} else
		memcpy(buffer, string, length);
	*_length = length;
	return B_OK;
}


status_t
AOPLightSensor::Control(uint32 op, void* buffer, size_t length)
{
	return B_DEV_INVALID_IOCTL;
}


/*!	A report: the coprocessor's lock is held. */
void
AOPLightSensor::_Report(void* cookie, const uint8* data, size_t length)
{
	AOPLightSensor* sensor = (AOPLightSensor*)cookie;
	if (length < sensor->fLuxOffset + 4) {
		if (sensor->fBadReports++ == 0) {
			INFO("light sensor: a report of %" B_PRIuSIZE " bytes, too short "
				"for the lux at %#" B_PRIx32 "\n", length, sensor->fLuxOffset);
		}
		return;
	}
	float lux;
	memcpy(&lux, data + sensor->fLuxOffset, sizeof(lux));

	InterruptsSpinLocker locker(sensor->fReportLock);
	sensor->fLux = lux;
	uint32 reports = ++sensor->fReports;
	sensor->fReportsSinceEnable++;
	sensor->fLastReport = system_time();
	sensor->fReportCondition.NotifyAll();
	locker.Unlock();

	if (gAppleAOPTrace && (reports == 1 || reports % 300 == 0)) {
		// the whole first report, to see what else is in it
		char line[3 * 80 + 1];
		size_t used = 0;
		for (size_t i = 0; i < length && i < 80; i++)
			used += snprintf(line + used, sizeof(line) - used, " %02x", data[i]);
		TRACE("light sensor: report %" B_PRIu32 ", %" B_PRIuSIZE " bytes, %"
			B_PRIu32 ".%02" B_PRIu32 " lux:%s\n", reports, length,
			lux_value(lux), lux_value(lux * 100.0f) % 100, line);
	}
}
