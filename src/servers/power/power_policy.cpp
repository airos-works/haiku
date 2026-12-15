/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "power_policy.h"

#include <algorithm>
#include <fcntl.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <net/if.h>
#include <net/if_media.h>

#include <Autolock.h>
#include <driver_settings.h>
#include <FindDirectory.h>
#include <InterfacePrivate.h>
#include <Message.h>
#include <NetworkInterface.h>
#include <NetworkRoster.h>
#include <Path.h>
#include <PowerCapabilities.h>
#include <scheduler.h>
#include <Screen.h>
#include <Server.h>

#if defined(__i386__) || defined(__x86_64__)
#	include <arch/x86/arch_suspend.h>

extern "C" status_t _kern_generic_syscall(const char* subsystem,
	uint32 function, void* buffer, size_t bufferSize);
#elif defined(__aarch64__)
#	include <arch/arm64/arch_suspend.h>

extern "C" status_t _kern_generic_syscall(const char* subsystem,
	uint32 function, void* buffer, size_t bufferSize);
#endif


static const char* kSettingsName = "system/power";

// how long a closed laptop stays awake after its last external display went
// away (a dock that reconnects drops its monitors for a moment)
static const bigtime_t kNoExternalGrace = 10000000;
static const bigtime_t kClamshellPollInterval = 2000000;


PowerPolicy::PowerPolicy(BServer* server)
	:
	fServer(server),
	fLock("power policy"),
	fOnAC(true),
	fKnowSource(false),
	fLidClosed(false),
	fKnowLid(false),
	fPowerSavingOnAC(false),
	fPowerSavingOnBattery(true),
	fBatteryBrightness(70),
	fLidAction(kLidSleep),
	fSleepCheck(0),
	fDeepSleepMinutes(30),
	fDeepSleepState(-1),
	fClamshell(true),
	fInClamshell(false),
	fSawExternal(false),
	fNoExternalSince(0),
	fACBrightness(-1),
	fWokeUp(0),
	fSleeping(false),
	fSleepStatistics(false),
	fSleepOnRequest(true),
	fLastSleepStatus(B_NO_INIT),
	fLastSlept(0),
	fLastEntry(0),
	fLastExit(0),
	fLastPower(-1),
	fAutoBrightness(false),
	fAmbientBrightness(server)
{
	LoadSettings();
}


/*static*/ const char*
PowerPolicy::SettingsPath()
{
	static char path[B_PATH_NAME_LENGTH];
	BPath settings;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &settings) != B_OK)
		return NULL;
	settings.Append(kSettingsName);
	strlcpy(path, settings.Path(), sizeof(path));
	return path;
}


/*!	The settings file has lines like "power_saving_on_battery true",
	"battery_brightness 70", "lid_closed sleep" (or "display_off",
	"nothing"), "lid_closed_external_display awake" (or "same": the lid
	action applies with external displays, too), "deep_sleep_minutes 30",
	"deep_sleep auto" (or "s3", suspend to RAM, or "s2idle", suspend to
	idle; auto is S3 where the firmware does not ask for suspend to idle)
	and "sleep_check_seconds 0"; "sleep_on_request true" (whether the
	Deskbar and systemsleep may put the machine to sleep, where the platform
	can wake it again: an Apple Silicon Mac, by its button or a USB keyboard)
	and
	"sleep_statistics false" (the machine's power read in the sleep);
	"auto_brightness false" (true: the built-in display's brightness follows
	an ambient light sensor, where there is one; see AmbientBrightness;
	"auto_brightness_sensor <file>" reads the lux from that file instead,
	to test it). A changed file applies to the current power source at
	once.
*/
void
PowerPolicy::LoadSettings()
{
	BAutolock _(fLock);

	const char* path = SettingsPath();
	void* handle = path != NULL ? load_driver_settings(path) : NULL;
	if (handle != NULL) {
		fPowerSavingOnAC = get_driver_boolean_parameter(handle,
			"power_saving_on_ac", false, true);
		fPowerSavingOnBattery = get_driver_boolean_parameter(handle,
			"power_saving_on_battery", true, true);

		const char* value = get_driver_parameter(handle, "battery_brightness",
			NULL, NULL);
		if (value != NULL)
			fBatteryBrightness = atoi(value);

		value = get_driver_parameter(handle, "lid_closed", NULL, NULL);
		if (value != NULL) {
			if (strcmp(value, "nothing") == 0)
				fLidAction = kLidNothing;
			else if (strcmp(value, "display_off") == 0)
				fLidAction = kLidDisplayOff;
			else
				fLidAction = kLidSleep;
		}

		value = get_driver_parameter(handle, "lid_closed_external_display",
			NULL, NULL);
		if (value != NULL)
			fClamshell = strcmp(value, "same") != 0;

		value = get_driver_parameter(handle, "sleep_check_seconds", NULL,
			NULL);
		if (value != NULL)
			fSleepCheck = atoi(value);

		value = get_driver_parameter(handle, "deep_sleep_minutes", NULL,
			NULL);
		if (value != NULL)
			fDeepSleepMinutes = atoi(value);

		value = get_driver_parameter(handle, "deep_sleep", NULL, NULL);
		if (value != NULL) {
			if (strcmp(value, "s3") == 0)
				fDeepSleepState = 3;
			else if (strcmp(value, "s2idle") == 0)
				fDeepSleepState = 0;
			else
				fDeepSleepState = -1;
		}

		fSleepOnRequest = get_driver_boolean_parameter(handle,
			"sleep_on_request", true, true);
		fSleepStatistics = get_driver_boolean_parameter(handle,
			"sleep_statistics", false, true);
		fAutoBrightness = get_driver_boolean_parameter(handle,
			"auto_brightness", false, true);
		fAmbientBrightness.SetSensorPath(get_driver_parameter(handle,
			"auto_brightness_sensor", NULL, NULL));
		unload_driver_settings(handle);
	}

	fAmbientBrightness.SetLimit(_BrightnessLimit());
	fAmbientBrightness.SetEnabled(fAutoBrightness);

	if (fKnowSource)
		_ApplyProfile();
}


void
PowerPolicy::SetOnAC(bool onAC)
{
	bool firstTime;
	int32 batteryBrightness;
	{
		BAutolock _(fLock);

		bool changed = !fKnowSource || onAC != fOnAC;
		firstTime = !fKnowSource;
		fOnAC = onAC;
		fKnowSource = true;
		if (!changed)
			return;

		printf("power_daemon: on %s\n", onAC ? "AC" : "battery");
		_ApplyProfile();
		batteryBrightness = fBatteryBrightness;

		// automatic brightness keeps to the limit itself
		fAmbientBrightness.SetLimit(_BrightnessLimit());
		if (fAutoBrightness)
			return;
	}

	// The display is dimmed on battery, and gets its brightness back when
	// the machine is plugged in again. (Not at start-up: app_server is not
	// there yet, and the brightness is what the user left it at.) Without
	// the lock: _InitGUI() locks the application, whose looper takes the
	// lock to load changed settings.
	if (firstTime || batteryBrightness <= 0 || !_InitGUI())
		return;

	BScreen screen;
	float brightness;
	if (screen.GetBrightness(&brightness) != B_OK)
		return;

	BAutolock _(fLock);
	if (!onAC) {
		fACBrightness = brightness;
		float limit = batteryBrightness / 100.f;
		if (brightness > limit)
			screen.SetBrightness(limit);
	} else if (fACBrightness >= 0) {
		screen.SetBrightness(fACBrightness);
		fACBrightness = -1;
	}
}


void
PowerPolicy::SetLidOpen(bool open)
{
	lid_action action;
	bool clamshell;
	{
		BAutolock _(fLock);
		bool firstTime = !fKnowLid;
		fKnowLid = true;
		if (open == !fLidClosed)
			return;
		fLidClosed = !open;
		action = fLidAction;
		clamshell = fClamshell;

		// Only closing it does something: a machine that starts with its
		// lid closed (on an external display) stays awake. (app_server
		// looks at the lid itself when it starts, and leaves the built-in
		// panel off.) Should its external displays go away, it sleeps.
		if (firstTime) {
			printf("power_daemon: lid closed at start\n");
			fInClamshell = clamshell && action != kLidNothing;
			fSawExternal = false;
			fNoExternalSince = 0;
			return;
		}
		fInClamshell = false;
	}
	printf("power_daemon: lid %s\n", open ? "opened" : "closed");

	if (!_InitGUI())
		return;

	if (open) {
		_TellDisplays(false);
		BScreen().SetDPMS(B_DPMS_ON);
		return;
	}

	// app_server turns the built-in panel off when another display shows
	// the desktop (clamshell mode), whatever the lid action.
	_TellDisplays(true);
	if (action == kLidNothing)
		return;

	_LidClosed(action, clamshell);
}


/*!	The lid was closed: with an external display on (and clamshell mode not
	turned off), the machine stays awake for it; otherwise the display goes
	off and, if so set, the machine goes to sleep until the lid is opened.
*/
void
PowerPolicy::_LidClosed(lid_action action, bool clamshell)
{
	if (clamshell && _HasExternalDisplay()) {
		printf("power_daemon: lid closed on an external display, staying "
			"awake\n");
		BAutolock _(fLock);
		fInClamshell = fLidClosed;
		fSawExternal = true;
		fNoExternalSince = 0;
		return;
	}

	BScreen screen;
	if (action != kLidSleep) {
		screen.SetDPMS(B_DPMS_OFF);
		return;
	}

	// Wired network interfaces sleep down: their drivers can power the
	// PHY off then (no link, no wake-on-LAN, no link lights), and the
	// routes go with them.
	InterfaceList interfaces;
	_TakeDownWiredInterfaces(interfaces);

	// After a while with the lid closed, the sleep gets deeper. (In real
	// time: the system time may stand still in the deepest sleep.)
	bigtime_t deepAt = 0;
	{
		BAutolock _(fLock);
		if (fDeepSleepMinutes > 0) {
			deepAt = real_time_clock_usecs()
				+ fDeepSleepMinutes * 60000000LL;
		}
	}

	// A power button press wakes the machine, too: sleep again until the
	// lid is opened, or until it is on an external display.
	bool deep = false;
	while (true) {
		// A device or the screen blanker can bring the display back during
		// a wake with the lid still closed, including the change of stage.
		screen.SetDPMS(B_DPMS_OFF);
		bigtime_t timeout = 0;
		if (!deep && deepAt != 0)
			timeout = std::max(deepAt - real_time_clock_usecs(),
				(bigtime_t)1000);

		sleep_result result = _Sleep(deep, timeout);
		if (result == kSleepFailed)
			break;
		if (result == kSleepTimedOut && !deep) {
			// (the lid may have been opened just now)
			if (!_WaitForLidOpen(0)) {
				printf("power_daemon: lid closed for %" B_PRId32 " minutes, "
					"sleeping deeper\n", fDeepSleepMinutes);
				deep = true;
				continue;
			}
		}

		if (_WaitForLidOpen(3000000)) {
			{
				BAutolock _(fLock);
				fLidClosed = false;
			}
			_TellDisplays(false);
			screen.SetDPMS(B_DPMS_ON);
			printf("power_daemon: lid opened\n");
			break;
		}

		// Woken with the lid closed, say by the power button after a dock
		// was plugged in: its displays keep the machine awake.
		if (clamshell && _HasExternalDisplay()) {
			screen.SetDPMS(B_DPMS_ON);
			printf("power_daemon: woke up on an external display, staying "
				"awake\n");
			BAutolock _(fLock);
			fInClamshell = fLidClosed;
			fSawExternal = true;
			fNoExternalSince = 0;
			break;
		}
	}

	_BringUpInterfaces(interfaces);
}


bigtime_t
PowerPolicy::PollInterval()
{
	BAutolock _(fLock);
	return fInClamshell ? kClamshellPollInterval : B_INFINITE_TIMEOUT;
}


/*!	While the lid is closed on external displays: once the last of them has
	been gone for a while (unplugged, or the dock was), the lid action
	applies as if the lid had been closed just now.
*/
void
PowerPolicy::Poll()
{
	lid_action action;
	{
		BAutolock _(fLock);
		if (!fInClamshell || !fLidClosed)
			return;
		action = fLidAction;
	}
	if (!_InitGUI())
		return;

	bool external = _HasExternalDisplay();
	{
		BAutolock _(fLock);
		if (!fInClamshell || !fLidClosed)
			return;
		if (external) {
			if (!fSawExternal || fNoExternalSince != 0)
				printf("power_daemon: on an external display\n");
			fSawExternal = true;
			fNoExternalSince = 0;
			return;
		}
		// (started closed and no display seen yet: app_server may still
		// be coming up, or the lid switch is wrong; nothing to do)
		if (!fSawExternal)
			return;
		if (fNoExternalSince == 0) {
			printf("power_daemon: no external display with the lid "
				"closed\n");
			fNoExternalSince = system_time();
			return;
		}
		if (system_time() - fNoExternalSince < kNoExternalGrace)
			return;
		fInClamshell = false;
	}

	_LidClosed(action, true);
}


bool
PowerPolicy::JustWokeUp()
{
	BAutolock _(fLock);
	return fSleeping || (fWokeUp != 0 && system_time() - fWokeUp < 3000000);
}


void
PowerPolicy::_SetSleeping(bool sleeping)
{
	BAutolock _(fLock);
	fSleeping = sleeping;
	if (!sleeping)
		fWokeUp = system_time();
	fAmbientBrightness.SetPaused(sleeping);
}


/*!	The highest level automatic brightness may set: the battery's limit
	while on battery. The caller holds the lock. */
float
PowerPolicy::_BrightnessLimit()
{
	if (fKnowSource && !fOnAC && fBatteryBrightness > 0)
		return std::min(fBatteryBrightness / 100.f, 1.0f);
	return 1.0f;
}


/*!	Whether the machine may be put to sleep on request ("Sleep" in the
	Deskbar, systemsleep): if the settings say so ("sleep_on_request true")
	and the platform says something can wake it again (an Apple Silicon
	Mac: its power button, a USB keyboard). On by default since the owner
	woke the M1 iMac with both, 2026-12-04 (Apple Silicon LAB.md, "Sleep");
	"sleep_on_request false" turns it off. Not on x86 yet, whose machines
	sleep when their lid is closed.
*/
bool
PowerPolicy::CanSleepOnRequest()
{
	{
		BAutolock _(fLock);
		if (!fSleepOnRequest)
			return false;
	}
	return BPrivate::SystemSupportsSleepOnRequest();
}


/*!	Sleeps until a wake event, or until \a timeoutSeconds passed (0 never):
	the display off, the wired interfaces down, as for a closed lid. After
	a while the sleep gets deeper, as there.
*/
void
PowerPolicy::SleepOnRequest(int32 timeoutSeconds, BMessage& reply)
{
	if (!CanSleepOnRequest()) {
		printf("power_daemon: asked to sleep; this machine cannot\n");
		reply.AddInt32("status", B_NOT_SUPPORTED);
		return;
	}
	printf("power_daemon: going to sleep on request%s\n",
		timeoutSeconds > 0 ? " (with a timeout)" : "");

	bool gui = _InitGUI();
	if (gui)
		BScreen().SetDPMS(B_DPMS_OFF);

	InterfaceList interfaces;
	_TakeDownWiredInterfaces(interfaces);

	bigtime_t end = timeoutSeconds > 0
		? real_time_clock_usecs() + timeoutSeconds * 1000000LL : 0;
	bigtime_t deepAt = 0;
	{
		BAutolock _(fLock);
		if (fDeepSleepMinutes > 0 && end == 0) {
			deepAt = real_time_clock_usecs()
				+ fDeepSleepMinutes * 60000000LL;
		}
	}

	bool deep = false;
	bigtime_t slept = 0;
	sleep_result result;
	while (true) {
		bigtime_t timeout = 0;
		if (end != 0) {
			timeout = std::max(end - real_time_clock_usecs(),
				(bigtime_t)1000);
		} else if (!deep && deepAt != 0) {
			timeout = std::max(deepAt - real_time_clock_usecs(),
				(bigtime_t)1000);
		}
		result = _Sleep(deep, timeout);
		{
			BAutolock _(fLock);
			slept += fLastSlept;
		}
		if (result == kSleepTimedOut && end == 0 && !deep) {
			printf("power_daemon: asleep for %" B_PRId32 " minutes, sleeping "
				"deeper\n", fDeepSleepMinutes);
			deep = true;
			continue;
		}
		break;
	}

	_BringUpInterfaces(interfaces);
	if (gui)
		BScreen().SetDPMS(B_DPMS_ON);

	BAutolock _(fLock);
	reply.AddInt32("status", result == kSleepFailed ? fLastSleepStatus : B_OK);
	if (result != kSleepFailed) {
		reply.AddInt64("slept", slept);
		reply.AddString("woken by", result == kSleepTimedOut
			? "the timeout" : fLastWokenBy.String());
		reply.AddInt64("entry", fLastEntry);
		reply.AddInt64("exit", fLastExit);
		if (fLastPower >= 0)
			reply.AddInt32("power", fLastPower);
	}
}


void
PowerPolicy::SetPerformanceRequest(team_id team, bool wanted)
{
	BAutolock _(fLock);
	team_info info;
	if (wanted && get_team_info(team, &info) != B_OK)
		return;
	size_t before = fPerformanceTeams.size();
	// teams that died without the roster telling (it only knows
	// applications)
	for (std::set<team_id>::iterator it = fPerformanceTeams.begin();
			it != fPerformanceTeams.end();) {
		if (*it != team && get_team_info(*it, &info) != B_OK)
			it = fPerformanceTeams.erase(it);
		else
			++it;
	}
	if (wanted)
		fPerformanceTeams.insert(team);
	else
		fPerformanceTeams.erase(team);
	if (fPerformanceTeams.size() == before)
		return;
	printf("power_daemon: team %" B_PRId32 " %s full performance (%zu asking)\n",
		team, wanted ? "asks for" : "no longer needs", fPerformanceTeams.size());
	if (fKnowSource)
		_ApplyProfile();
}


void
PowerPolicy::TeamQuit(team_id team)
{
	SetPerformanceRequest(team, false);
}


/*!	Power saving packs the threads onto fewer, slower cores: on a Gemini Lake
	laptop a 4K film then played at 13 pictures a second instead of 24. A
	team that asks for full performance (airTime while a film plays, see
	power_daemon.cpp) keeps low latency mode until it stops asking or quits.
*/
void
PowerPolicy::_ApplyProfile()
{
	bool powerSaving = (fOnAC ? fPowerSavingOnAC : fPowerSavingOnBattery)
		&& fPerformanceTeams.empty();
	int32 mode = powerSaving
		? SCHEDULER_MODE_POWER_SAVING : SCHEDULER_MODE_LOW_LATENCY;
	if (get_scheduler_mode() != mode)
		set_scheduler_mode(mode);
}


bool
PowerPolicy::_InitGUI()
{
	// From the event loop thread: with the application locked, so that its
	// looper does not (re)connect to app_server at the same time.
	if (!fServer->Lock())
		return false;
	status_t status = fServer->InitGUIContext();
	fServer->Unlock();
	return status == B_OK;
}


/*!	Tells app_server whether the lid is closed: it then leaves the built-in
	panel out of the desktop as long as another display shows it. */
void
PowerPolicy::_TellDisplays(bool lidClosed)
{
	BMessage request;
	request.AddBool("lid closed", lidClosed);
	status_t status = BPrivate::set_display_layout(request);
	if (status != B_OK) {
		printf("power_daemon: telling app_server about the lid failed: %s\n",
			strerror(status));
	}
}


/*!	Whether a display other than the built-in panel shows the desktop. On
	hardware that cannot tell its displays apart, there is no telling: no.
*/
bool
PowerPolicy::_HasExternalDisplay()
{
	BMessage layout;
	if (BPrivate::get_display_layout(layout) != B_OK
		|| !layout.GetBool("has layout", false))
		return false;

	BMessage display;
	for (int32 i = 0; layout.FindMessage("display", i, &display) == B_OK;
			i++) {
		if (display.GetBool("connected", false)
			&& display.GetBool("enabled", false)
			&& !display.GetBool("internal", false))
			return true;
	}
	return false;
}


/*!	Puts the machine to sleep until something wakes it (suspend to idle),
	where the platform supports it, or until \a timeout passed (0 never).
	A \a deep sleep takes the devices along that take longer to come back.
*/
PowerPolicy::sleep_result
PowerPolicy::_Sleep(bool deep, bigtime_t timeout)
{
#if defined(__i386__) || defined(__x86_64__)
	if (deep && _DeepSleepState() == 3) {
		// Suspend to RAM: only the lid, the power button (and the RTC)
		// wake the machine; there is no timeout.
		x86_suspend_s3_args s3 = {};
		bigtime_t before = real_time_clock_usecs();
		status_t status = _kern_generic_syscall(X86_SUSPEND_SYSCALLS,
			X86_SUSPEND_ENTER_S3, &s3, sizeof(s3));
		if (status == B_OK) {
			BAutolock _(fLock);
			fWokeUp = system_time();
			printf("power_daemon: woke up from suspend to RAM after %"
				B_PRId64 " s\n", (real_time_clock_usecs() - before) / 1000000);
			return kWokeUp;
		}
		printf("power_daemon: cannot suspend to RAM (%s), suspending to "
			"idle\n", strerror(status));
	}

	x86_suspend_s2idle_args args = {};
	// The devices with suspend hooks (USB, NVMe) and the legacy drivers'
	// power hooks (Wi-Fi) go to sleep, too; those for a deep sleep only (the
	// graphics, which take seconds to come back) wait for one.
	if (!deep)
		args.flags = X86_SUSPEND_LIGHT_SLEEP;
	{
		BAutolock _(fLock);
		if (fSleepCheck > 0)
			args.timeout_ms = fSleepCheck * 1000;
	}
	bool forTimeout = false;
	if (timeout > 0 && (args.timeout_ms == 0
			|| timeout / 1000 < (bigtime_t)args.timeout_ms)) {
		args.timeout_ms = std::max(timeout / 1000, (bigtime_t)1);
		forTimeout = true;
	}
	status_t status = _kern_generic_syscall(X86_SUSPEND_SYSCALLS,
		X86_SUSPEND_ENTER_S2IDLE, &args, sizeof(args));
	if (status != B_OK) {
		printf("power_daemon: cannot sleep: %s\n", strerror(status));
		return kSleepFailed;
	}

	BAutolock _(fLock);
	fWokeUp = system_time();
	printf("power_daemon: woke up from a%s sleep after %" B_PRIu64 " s\n",
		deep ? " deep" : "", args.slept_us / 1000000);
	if (args.s0i3_entered || args.s0i3_blockers != 0 || args.pmc_idle_mask != 0) {
		printf("power_daemon: S0i3 %s (kept out by %#" B_PRIx32 ")\n",
			args.s0i3_entered ? "entered" : "not entered", args.s0i3_blockers);
	}
	// (the RTC alarm or the deadline, which do not come early)
	if (args.wake_reason == X86_S2IDLE_WAKE_TIMEOUT && forTimeout)
		return kSleepTimedOut;
	return kWokeUp;
#elif defined(__aarch64__)
	// Suspend to idle is the only sleep (Apple Silicon has no firmware
	// sleep state). The kernel refuses a sleep without a timeout where
	// nothing could wake the machine.
	arm64_suspend_s2idle_args args = {};
	if (!deep)
		args.flags = ARM64_SUSPEND_LIGHT_SLEEP;
	{
		BAutolock _(fLock);
		if (fSleepStatistics)
			args.flags |= ARM64_SUSPEND_SAMPLE_POWER;
		if (fSleepCheck > 0)
			args.timeout_ms = fSleepCheck * 1000;
	}
	bool forTimeout = false;
	if (timeout > 0 && (args.timeout_ms == 0
			|| timeout / 1000 < (bigtime_t)args.timeout_ms)) {
		args.timeout_ms = std::max(timeout / 1000, (bigtime_t)1);
		forTimeout = true;
	}
	_SetSleeping(true);
	status_t status = _kern_generic_syscall(ARM64_SUSPEND_SYSCALLS,
		ARM64_SUSPEND_ENTER_S2IDLE, &args, sizeof(args));
	_SetSleeping(false);

	BAutolock _(fLock);
	fLastSleepStatus = status;
	if (status != B_OK) {
		printf("power_daemon: cannot sleep: %s\n", strerror(status));
		return kSleepFailed;
	}
	fLastSlept = args.slept_us;
	fLastEntry = args.entry_us;
	fLastExit = args.exit_us;
	fLastPower = args.power_mw_average;
	fLastWokenBy = args.wake_reason == ARM64_S2IDLE_WAKE_TIMEOUT
		? "the timeout" : args.wake_source;
	printf("power_daemon: woke up from a%s sleep after %" B_PRIu64 " s (%s); "
		"%" B_PRIu32 " wake-ups, going to sleep took %" B_PRIu64 " ms, waking "
		"up %" B_PRIu64 " ms\n", deep ? " deep" : "", args.slept_us / 1000000,
		fLastWokenBy.String(), args.idle_rounds, args.entry_us / 1000,
		args.exit_us / 1000);
	if (args.power_samples > 0) {
		printf("power_daemon: power in the sleep %" B_PRId32 ".%03" B_PRId32
			" W on average (%" B_PRIu32 " readings)\n",
			args.power_mw_average / 1000, args.power_mw_average % 1000,
			args.power_samples);
	}
	if (args.wake_reason == ARM64_S2IDLE_WAKE_TIMEOUT && forTimeout)
		return kSleepTimedOut;
	return kWokeUp;
#else
	return kSleepFailed;
#endif
}


/*!	The state of a deep sleep: 3 (suspend to RAM) or 0 (suspend to idle),
	as the settings or, by default, the firmware say.
*/
int32
PowerPolicy::_DeepSleepState()
{
	{
		BAutolock _(fLock);
		if (fDeepSleepState >= 0)
			return fDeepSleepState;
	}
#if defined(__i386__) || defined(__x86_64__)
	uint32 state = 0;
	if (_kern_generic_syscall(X86_SUSPEND_SYSCALLS,
			X86_SUSPEND_DEEP_SLEEP_STATE, &state, sizeof(state)) == B_OK) {
		return (int32)state;
	}
#endif
	return 0;
}


void
PowerPolicy::_TakeDownWiredInterfaces(InterfaceList& _interfaces)
{
	BNetworkRoster& roster = BNetworkRoster::Default();
	BNetworkInterface interface;
	uint32 cookie = 0;
	while (roster.GetNextInterface(&cookie, interface) == B_OK) {
		uint32 flags = interface.Flags();
		if ((flags & IFF_UP) == 0 || (flags & IFF_LOOPBACK) != 0
			|| IFM_TYPE(interface.Media()) != IFM_ETHER) {
			continue;
		}

		sleeping_interface* sleeping = new(std::nothrow) sleeping_interface;
		if (sleeping == NULL)
			break;
		sleeping->name = interface.Name();
		interface.GetDefaultGateway(AF_INET, sleeping->gateway);

		if (interface.SetFlags(flags & ~IFF_UP) != B_OK
			|| !_interfaces.AddItem(sleeping)) {
			delete sleeping;
			continue;
		}
		printf("power_daemon: %s down for the sleep\n", interface.Name());
	}
}


void
PowerPolicy::_BringUpInterfaces(const InterfaceList& interfaces)
{
	for (int32 i = 0; i < interfaces.CountItems(); i++) {
		const sleeping_interface* sleeping = interfaces.ItemAt(i);
		BNetworkInterface interface(sleeping->name);
		if (interface.SetFlags(interface.Flags() | IFF_UP) != B_OK)
			continue;

		// Taking the interface down removed its default route.
		BNetworkAddress gateway;
		if (!sleeping->gateway.IsEmpty()
			&& interface.GetDefaultGateway(AF_INET, gateway) != B_OK) {
			interface.AddDefaultRoute(sleeping->gateway);
		}
		printf("power_daemon: %s up again\n", interface.Name());
	}
}


/*!	Waits until the lid reports itself open (its notification follows the
	wake-up); a \a timeout of 0 only looks. */
bool
PowerPolicy::_WaitForLidOpen(bigtime_t timeout)
{
	int fd = open("/dev/power/acpi_lid/0", O_RDONLY);
	if (fd < 0)
		return true;

	bigtime_t end = system_time() + timeout;
	bool lidOpen = false;
	while (true) {
		uint8 status;
		if (read(fd, &status, 1) == 1 && status != 0)
			lidOpen = true;
		if (lidOpen || system_time() >= end)
			break;
		snooze(100000);
	}
	close(fd);
	return lidOpen;
}
