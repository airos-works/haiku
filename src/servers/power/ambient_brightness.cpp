/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "ambient_brightness.h"

#include <algorithm>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <Autolock.h>
#include <driver_settings.h>
#include <FindDirectory.h>
#include <File.h>
#include <Path.h>
#include <Screen.h>
#include <Server.h>
#include <String.h>


static const char* kOffsetSettingsName = "system/auto_brightness";

// The sensors, in the order they are looked for: an Apple Silicon Mac's
// (apple_aop_als), a PC's (acpi_als). Both read as the illuminance in lux,
// a whole number, and a new line.
static const char* kSensorDirectories[] = {
	"/dev/sensor/apple_als",
	"/dev/sensor/acpi_als",
};

static const bigtime_t kReadInterval = 1000000;
static const bigtime_t kStepInterval = 50000;
static const bigtime_t kOpenRetryInterval = 30000000;

// smoothing of log10(lux + 1): time constants, brighter and darker
static const float kBrighterSeconds = 2.0f;
static const float kDarkerSeconds = 6.0f;

// the display moves when the light changed by more than this since it was
// last set (log10(1.25): a quarter)
static const float kHysteresis = 0.097f;

// the mapping: level = kBase + kSlope * log10(lux + 1), with the user's
// offset, between kMinimum and the limit. On an Apple panel (nits rise with
// the square of the level, up to 500) that is about 13 nits in the dark,
// 75 at 10 lux, 175 at 100 lux, 330 at 1000 lux, all from 10000 lux on.
static const float kBase = 0.15f;
static const float kSlope = 0.22f;
static const float kMinimum = 0.05f;

// a level changes by at most this much per step (kStepInterval)
static const float kStep = 0.02f;

// what the display reads back may differ from what was set by this much
// without it being a change of the user's
static const float kSameLevel = 0.004f;


AmbientBrightness::AmbientBrightness(BServer* server)
	:
	fServer(server),
	fLock("ambient brightness"),
	fThread(-1),
	fWakeSem(-1),
	fQuit(false),
	fEnabled(false),
	fPaused(false),
	fLimit(1.0f),
	fSensor(-1),
	fSensorOpen(0),
	fNextOpenTry(0),
	fHaveLux(false),
	fLogLux(0),
	fLastRead(0),
	fAnchorLogLux(-1),
	fOffset(0),
	fLastSet(-1),
	fTarget(-1),
	fOffsetLoaded(false)
{
}


AmbientBrightness::~AmbientBrightness()
{
	if (fThread >= 0) {
		{
			BAutolock _(fLock);
			fQuit = true;
		}
		_Wake();
		status_t result;
		wait_for_thread(fThread, &result);
	}
	if (fWakeSem >= 0)
		delete_sem(fWakeSem);
	_CloseSensor();
}


void
AmbientBrightness::SetEnabled(bool enabled)
{
	{
		BAutolock _(fLock);
		if (enabled == fEnabled)
			return;
		fEnabled = enabled;
		printf("power_daemon: automatic brightness %s\n",
			enabled ? "on" : "off");
		if (enabled && fThread < 0) {
			fWakeSem = create_sem(0, "ambient brightness wake");
			fThread = spawn_thread(_Thread, "ambient brightness",
				B_LOW_PRIORITY, this);
			if (fThread >= 0)
				resume_thread(fThread);
		}
	}
	_Wake();
}


void
AmbientBrightness::SetLimit(float limit)
{
	{
		BAutolock _(fLock);
		if (limit == fLimit)
			return;
		fLimit = limit;
	}
	_Wake();
}


void
AmbientBrightness::SetPaused(bool paused)
{
	{
		BAutolock _(fLock);
		if (paused == fPaused)
			return;
		fPaused = paused;
	}
	_Wake();

	// The sensor is closed before the machine sleeps (a first read can take
	// up to two seconds on the Mac).
	for (int i = 0; paused && i < 60 && atomic_get(&fSensorOpen) != 0; i++)
		snooze(50000);
}


void
AmbientBrightness::SetSensorPath(const char* path)
{
	{
		BAutolock _(fLock);
		if (fSensorPath == (path != NULL ? path : ""))
			return;
		fSensorPath = path;
		// (the thread opens it anew)
		fNextOpenTry = -1;
	}
	_Wake();
}


/*static*/ bool
AmbientBrightness::HasSensor()
{
	for (size_t i = 0; i < B_COUNT_OF(kSensorDirectories); i++) {
		// (listing the directory has devfs load the drivers for it)
		DIR* directory = opendir(kSensorDirectories[i]);
		if (directory == NULL)
			continue;
		bool found = false;
		while (dirent* entry = readdir(directory)) {
			if (strcmp(entry->d_name, ".") != 0
				&& strcmp(entry->d_name, "..") != 0) {
				found = true;
				break;
			}
		}
		closedir(directory);
		if (found)
			return true;
	}
	return false;
}


void
AmbientBrightness::_Wake()
{
	if (fWakeSem >= 0)
		release_sem(fWakeSem);
}


/*static*/ status_t
AmbientBrightness::_Thread(void* self)
{
	((AmbientBrightness*)self)->_Run();
	return B_OK;
}


void
AmbientBrightness::_Run()
{
	if (!fOffsetLoaded) {
		_LoadOffset();
		fOffsetLoaded = true;
	}

	bigtime_t wait = 0;
	while (true) {
		acquire_sem_etc(fWakeSem, 1, B_RELATIVE_TIMEOUT, wait);

		bool enabled;
		bool paused;
		float limit;
		{
			BAutolock _(fLock);
			if (fQuit)
				break;
			enabled = fEnabled;
			paused = fPaused;
			limit = fLimit;
		}

		if (!enabled || paused) {
			// the sensor off; after a sleep or when turned on again the
			// display is set anew for the light then
			_CloseSensor();
			fHaveLux = false;
			fAnchorLogLux = -1;
			fTarget = -1;
			fLastSet = -1;
			wait = B_INFINITE_TIMEOUT;
			continue;
		}
		wait = kReadInterval;

		bool reopen;
		{
			BAutolock _(fLock);
			reopen = fNextOpenTry < 0;
		}
		if (reopen) {
			_CloseSensor();
			fHaveLux = false;
		}
		if (fSensor < 0 && !_OpenSensor())
			continue;

		bigtime_t now = system_time();
		if (fTarget < 0 || now - fLastRead >= kReadInterval) {
			float lux;
			if (!_ReadLux(lux)) {
				_CloseSensor();
				continue;
			}
			float logLux = log10f(lux + 1);
			if (!fHaveLux) {
				fLogLux = logLux;
				fHaveLux = true;
			} else {
				float seconds = (now - fLastRead) / 1000000.0f;
				float tau = logLux > fLogLux
					? kBrighterSeconds : kDarkerSeconds;
				fLogLux += (logLux - fLogLux) * (1 - expf(-seconds / tau));
			}
			fLastRead = now;
		}

		if (!_InitGUI())
			continue;
		BScreen screen;
		if (!screen.IsValid())
			continue;
		float current;
		if (screen.GetBrightness(&current) != B_OK) {
			// no brightness to set on this display
			wait = kOpenRetryInterval;
			continue;
		}
		if (screen.DPMSState() != B_DPMS_ON) {
			// Not while the display is off (setting a level could turn some
			// backlights on); set anew when it is on again.
			fTarget = -1;
			fAnchorLogLux = -1;
			fLastSet = -1;
			continue;
		}

		if (fLastSet >= 0 && fabsf(current - fLastSet) > kSameLevel) {
			// The user changed it: that is the level for this light. The
			// mapping keeps the difference.
			fOffset = current - _Level(fLogLux);
			fAnchorLogLux = fLogLux;
			fLastSet = current;
			fTarget = -1;
			printf("power_daemon: brightness %.2f set at %.0f lux: "
				"automatic brightness keeps %+.2f\n", current,
				powf(10, fLogLux) - 1, fOffset);
			_SaveOffset();
			continue;
		}

		if (fTarget < 0) {
			if (fAnchorLogLux >= 0
				&& fabsf(fLogLux - fAnchorLogLux) < kHysteresis
				&& current <= limit + kSameLevel) {
				fLastSet = current;
				continue;
			}
			float target = _Level(fLogLux) + fOffset;
			target = std::max(kMinimum, std::min(target, limit));
			target = std::min(target, 1.0f);
			fAnchorLogLux = fLogLux;
			if (fabsf(target - current) <= kSameLevel) {
				fLastSet = current;
				continue;
			}
			printf("power_daemon: %.0f lux: brightness %.2f -> %.2f\n",
				powf(10, fLogLux) - 1, current, target);
			fTarget = target;
		}

		// the next step on the way
		float next = fTarget > current
			? std::min(fTarget, current + kStep)
			: std::max(fTarget, current - kStep);
		if (screen.SetBrightness(next) != B_OK) {
			fTarget = -1;
			continue;
		}
		float readBack;
		fLastSet = screen.GetBrightness(&readBack) == B_OK ? readBack : next;
		if (fabsf(next - fTarget) <= kSameLevel)
			fTarget = -1;
		else
			wait = kStepInterval;
	}

	_CloseSensor();
}


bool
AmbientBrightness::_OpenSensor()
{
	bigtime_t now = system_time();
	if (now < fNextOpenTry)
		return false;
	fNextOpenTry = now + kOpenRetryInterval;

	BString sensorPath;
	{
		BAutolock _(fLock);
		sensorPath = fSensorPath;
	}
	if (sensorPath.Length() > 0) {
		int fd = open(sensorPath.String(), O_RDONLY | O_CLOEXEC);
		if (fd < 0) {
			printf("power_daemon: light from %s: %s\n", sensorPath.String(),
				strerror(errno));
			return false;
		}
		fSensor = fd;
		atomic_set(&fSensorOpen, 1);
		printf("power_daemon: automatic brightness from %s\n",
			sensorPath.String());
		return true;
	}

	for (size_t i = 0; i < B_COUNT_OF(kSensorDirectories); i++) {
		DIR* directory = opendir(kSensorDirectories[i]);
		if (directory == NULL)
			continue;
		while (dirent* entry = readdir(directory)) {
			if (strcmp(entry->d_name, ".") == 0
				|| strcmp(entry->d_name, "..") == 0) {
				continue;
			}
			BString path;
			path.SetToFormat("%s/%s", kSensorDirectories[i], entry->d_name);
			int fd = open(path.String(), O_RDONLY | O_CLOEXEC);
			if (fd < 0) {
				// (the Mac's sensor without its calibration: "Device not
				// ready"; looked for again later)
				printf("power_daemon: light sensor %s: %s\n", path.String(),
					strerror(errno));
				continue;
			}
			closedir(directory);
			fSensor = fd;
			atomic_set(&fSensorOpen, 1);
			printf("power_daemon: automatic brightness from %s\n",
				path.String());
			return true;
		}
		closedir(directory);
	}
	return false;
}


void
AmbientBrightness::_CloseSensor()
{
	if (fSensor >= 0) {
		close(fSensor);
		fSensor = -1;
		atomic_set(&fSensorOpen, 0);
		fNextOpenTry = 0;
	}
}


bool
AmbientBrightness::_ReadLux(float& _lux)
{
	char buffer[32];
	ssize_t length = pread(fSensor, buffer, sizeof(buffer) - 1, 0);
	if (length <= 0)
		return false;
	buffer[length] = '\0';
	char* end;
	unsigned long lux = strtoul(buffer, &end, 10);
	if (end == buffer)
		return false;
	_lux = (float)lux;
	return true;
}


bool
AmbientBrightness::_InitGUI()
{
	// as PowerPolicy::_InitGUI(): with the application locked, so that its
	// looper does not (re)connect to app_server at the same time
	if (!fServer->Lock())
		return false;
	status_t status = fServer->InitGUIContext();
	fServer->Unlock();
	return status == B_OK;
}


float
AmbientBrightness::_Level(float logLux) const
{
	return kBase + kSlope * logLux;
}


void
AmbientBrightness::_LoadOffset()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK
		|| path.Append(kOffsetSettingsName) != B_OK) {
		return;
	}
	void* handle = load_driver_settings(path.Path());
	if (handle == NULL)
		return;
	const char* value = get_driver_parameter(handle, "offset", NULL, NULL);
	if (value != NULL) {
		float offset = strtof(value, NULL);
		if (offset >= -1 && offset <= 1)
			fOffset = offset;
	}
	unload_driver_settings(handle);
}


void
AmbientBrightness::_SaveOffset()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK
		|| path.Append(kOffsetSettingsName) != B_OK) {
		return;
	}
	BString text;
	text.SetToFormat("# Written by the power daemon: the user's own change "
		"to automatic brightness\noffset %.3f\n", fOffset);
	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() == B_OK)
		file.Write(text.String(), text.Length());
}
