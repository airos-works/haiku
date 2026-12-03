/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Suspend to idle for arm64 machines, the only sleep of those without a
	firmware sleep state (Apple Silicon has no PSCI: Linux and OpenBSD
	sleep there the same way). Nothing loses power, so nothing has to be
	saved: the machine sleeps because nothing runs.

	- The devices' suspend hooks and the legacy drivers' power hooks run
	  (device_manager_suspend(), as on x86: USB ports in U3, network
	  interfaces down).
	- All CPUs but the boot CPU are disabled; their threads and interrupts
	  move to the boot CPU, where the sleeping thread runs at real-time
	  priority and never lets go of it: user land and the kernel's threads
	  stand still.
	- The boot CPU waits in its deepest state that keeps its interrupts and
	  timer (Apple's deep WFI; arm64_cpu_idle_interrupts_disabled()), and so
	  do the disabled CPUs in their idle threads. No timer is armed but the
	  sleep's own: the end of a timeout, and the platform driver's next
	  look at its wake sources if it wants one.
	- Any interrupt wakes the boot CPU. The sleep ends only when a driver
	  reported a wake event meanwhile (device_manager_wakeup_event(): the
	  power button) or the timeout is over; otherwise it waits again.

	Some wake sources need their driver's help, which cannot run in the
	sleep: the power button of an Apple Silicon Mac is a notification of
	the system management controller, a message in a coprocessor's mailbox.
	The platform's hooks (arch_platform_hooks.h, apple_smc) switch on the
	mailbox's interrupt for the sleep, and look at what came in, from this
	thread, after every wake-up.
*/


#include <arch/arm64/arch_suspend.h>

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ACPI.h>

#include <arch/arm64/arch_platform_hooks.h>
#include <arch/cpu.h>
#include <arch/timer.h>
#include <cpu.h>
#include <debug.h>
#include <generic_syscall.h>
#include <kdevice_manager.h>
#include <kernel.h>
#include <kscheduler.h>
#include <smp.h>
#include <syscalls.h>
#include <thread.h>
#include <timer.h>
#include <util/AutoLock.h>

#include <AutoDeleter.h>

#include "arch_timer.h"


#define INFO(x...) do { dprintf("s2idle: " x); \
	device_manager_suspend_trace(x); } while (false)


bool arm64_cpu_idle_interrupts_disabled();


// how often the power is read in a sleep with ARM64_SUSPEND_SAMPLE_POWER
static const bigtime_t kPowerSampleInterval = 5000000;
// what a suspend or a resume that hangs gets before the machine restarts
static const bigtime_t kResumeWatchdogTimeout = 90000000;

static mutex sLock = MUTEX_INITIALIZER("s2idle");

// the device interrupts in the sleep, by vector (the interrupt controller
// reports them while sCountInterrupts is set)
struct interrupt_count {
	int32	vector;
	int32	count;
};
static const int32 kCountedVectors = 8;
static interrupt_count sInterruptCounts[kCountedVectors];
static int32 sOtherInterrupts;
static volatile bool sCountInterrupts;
static spinlock sCountLock = B_SPINLOCK_INITIALIZER;
static timer sResumeWatchdog;
static const char* sWatchdogPhase;


static int32
resume_watchdog(timer* /*timer*/)
{
	device_manager_suspend_trace("the %s did not finish in %" B_PRIdBIGTIME
		" s: restarting", sWatchdogPhase, kResumeWatchdogTimeout / 1000000);
	dprintf("s2idle: the %s did not finish in %" B_PRIdBIGTIME " s: "
		"restarting\n", sWatchdogPhase, kResumeWatchdogTimeout / 1000000);
	// (from an interrupt: the watchdog's or PSCI's restart, not the
	// platform driver's)
	arch_cpu_shutdown(true);
	return B_HANDLED_INTERRUPT;
}


void
arm64_s2idle_note_interrupt(int32 vector)
{
	if (!sCountInterrupts)
		return;
	SpinLocker _(sCountLock);
	for (int32 i = 0; i < kCountedVectors; i++) {
		if (sInterruptCounts[i].vector == vector) {
			sInterruptCounts[i].count++;
			return;
		}
		if (sInterruptCounts[i].count == 0) {
			sInterruptCounts[i].vector = vector;
			sInterruptCounts[i].count = 1;
			return;
		}
	}
	sOtherInterrupts++;
}


static const arm64_platform_hooks*
sleep_hooks()
{
	const arm64_platform_hooks* hooks = arm64_get_platform_hooks();
	if (hooks == NULL || hooks->sleep_begin == NULL)
		return NULL;
	return hooks;
}


static bool
can_wake()
{
	const arm64_platform_hooks* hooks = sleep_hooks();
	return hooks != NULL && hooks->sleep_can_wake != NULL
		&& hooks->sleep_can_wake();
}


/*!	The source of the last wake event, from the suspend trace. */
static void
last_wake_source(char* buffer, size_t size)
{
	buffer[0] = '\0';
	const size_t traceSize = 16384;
	char* trace = (char*)malloc(traceSize);
	if (trace == NULL)
		return;
	MemoryDeleter traceDeleter(trace);
	device_manager_get_suspend_trace(trace, traceSize);

	static const char* const kPrefix = "wakeup event: ";
	const char* last = NULL;
	for (const char* found = strstr(trace, kPrefix); found != NULL;
			found = strstr(found + 1, kPrefix)) {
		last = found + strlen(kPrefix);
	}
	if (last == NULL)
		return;
	size_t length = strcspn(last, "\n");
	length = std::min(length, size - 1);
	memcpy(buffer, last, length);
	buffer[length] = '\0';
}


static status_t
enter_s2idle(arm64_suspend_s2idle_args* args)
{
	MutexLocker locker(sLock);

	const arm64_platform_hooks* hooks = sleep_hooks();
	uint32 flags = args->flags;
	if (args->timeout_ms == 0 && !can_wake()) {
		dprintf("s2idle: nothing could wake the machine: no sleep without a "
			"timeout\n");
		return B_NOT_SUPPORTED;
	}
	if ((flags & ARM64_SUSPEND_TEST_PLATFORM_KICK) != 0
		&& (hooks == NULL || hooks->sleep_test_kick == NULL)) {
		return B_NOT_SUPPORTED;
	}

	bigtime_t callStart = system_time();
	device_manager_clear_suspend_trace();
	INFO("entering s2idle, flags %#" B_PRIx32 ", timeout %" B_PRIu32 " ms, "
		"platform %s\n", flags, args->timeout_ms,
		hooks != NULL && hooks->name != NULL ? hooks->name : "none");
	// a press of the button from here on wakes the machine at once
	int32 wakeupEvents = device_manager_wakeup_events();

	// (the syslog daemon gets to write that first: a sleep that never ends
	// leaves it behind)
	snooze(300000);
	_kern_sync();

	bool verbose = (flags & ARM64_SUSPEND_VERBOSE) != 0;
	if (verbose)
		device_manager_set_suspend_verbose(true);

	// Everything moves to the boot CPU: the others idle (their interrupts
	// go to the boot CPU), the boot CPU runs the loop below.
	int32 cpuCount = smp_get_num_cpus();
	bool wasEnabled[SMP_MAX_CPUS] = {};
	for (int32 cpu = 0; cpu < cpuCount; cpu++)
		wasEnabled[cpu] = !gCPU[cpu].disabled;
	bool keepCPUs = (flags & ARM64_SUSPEND_KEEP_CPUS) != 0;
	if (!wasEnabled[0])
		cpu_set_enabled(0, true);
	if (!keepCPUs) {
		for (int32 cpu = 1; cpu < cpuCount; cpu++) {
			if (wasEnabled[cpu])
				cpu_set_enabled(cpu, false);
		}
	}
	while (smp_get_current_cpu() != 0)
		thread_yield();
	Thread* thread = thread_get_current_thread();
	thread_pin_to_current_cpu(thread);

	int32 oldMode = _user_get_scheduler_mode();
	scheduler_set_operation_mode(SCHEDULER_MODE_POWER_SAVING);

	uint32 deviceFlags = 0;
	if ((flags & ARM64_SUSPEND_SKIP_POWER_HOOKS) != 0)
		deviceFlags |= DEVICE_MANAGER_SKIP_POWER_HOOKS;
	if ((flags & ARM64_SUSPEND_SKIP_DEVICE_TREE) != 0)
		deviceFlags |= DEVICE_MANAGER_SKIP_DEVICE_TREE;
	if ((flags & ARM64_SUSPEND_LIGHT_SLEEP) != 0)
		deviceFlags |= DEVICE_MANAGER_LIGHT_SLEEP;
	bool devices = (flags & ARM64_SUSPEND_SKIP_DEVICES) == 0;

	sWatchdogPhase = "suspend";
	add_timer(&sResumeWatchdog, &resume_watchdog, kResumeWatchdogTimeout,
		B_ONE_SHOT_RELATIVE_TIMER);
	if (hooks != NULL && hooks->sleep_prepare != NULL)
		hooks->sleep_prepare();
	if (devices)
		device_manager_suspend(ACPI_POWER_STATE_ON, deviceFlags);

	status_t platformStatus = B_NOT_SUPPORTED;
	if (hooks != NULL)
		platformStatus = hooks->sleep_begin();
	device_manager_suspend_trace("platform's wake sources: %s",
		strerror(platformStatus));

	// Nothing else runs on the boot CPU while it sleeps.
	int32 oldPriority = thread->priority;
	set_thread_priority(thread->id, B_REAL_TIME_PRIORITY);
	cancel_timer(&sResumeWatchdog);

	bool poll = hooks != NULL && hooks->sleep_poll != NULL;
	bool pollByClock = poll && (flags & ARM64_SUSPEND_NO_POLL) == 0;
	bool samplePower = (flags & ARM64_SUSPEND_SAMPLE_POWER) != 0
		&& hooks != NULL && hooks->read_power != NULL;
	bigtime_t kickAfter = (flags & ARM64_SUSPEND_TEST_PLATFORM_KICK) != 0
		? (bigtime_t)args->test_kick_ms * 1000 : -1;

	bigtime_t start = system_time();
	bigtime_t entryTime = start - callStart;
	bigtime_t deadline = args->timeout_ms != 0
		? start + (bigtime_t)args->timeout_ms * 1000 : 0;
	bigtime_t nextPoll = 0;
	// (the first reading after a while: the controller's value lags, the
	// backlight has just gone off)
	bigtime_t nextSample = samplePower ? start + kPowerSampleInterval : 0;
	bigtime_t kickAt = kickAfter >= 0 ? start + kickAfter : 0;
	bool kicked = false;
	bigtime_t kickedAt = 0;
	uint32 kickRounds = 0;
	bool kickPendingBeforeWait = false;
	int64 powerSum = 0;
	int32 powerMin = -1;
	int32 powerMax = -1;
	uint32 powerSamples = 0;
	uint32 rounds = 0;
	uint32 polls = 0;
	uint32 pendingSkips = 0;
	uint32 timerRounds = 0;
	uint32 wakeReason = 0;
	memset(sInterruptCounts, 0, sizeof(sInterruptCounts));
	sOtherInterrupts = 0;
	sCountInterrupts = true;
	device_manager_suspend_trace("idling");

	bool lookNow = poll;
	while (true) {
		if (lookNow) {
			bigtime_t next = hooks->sleep_poll();
			polls++;
			nextPoll = pollByClock && next != B_INFINITE_TIMEOUT
				? system_time() + std::max(next, (bigtime_t)1000) : 0;
		}
		if (device_manager_wakeup_events() != wakeupEvents) {
			wakeReason = ARM64_S2IDLE_WAKE_EVENT;
			break;
		}

		bigtime_t now = system_time();
		if (deadline != 0 && now >= deadline) {
			wakeReason = ARM64_S2IDLE_WAKE_TIMEOUT;
			break;
		}
		if (samplePower && !kicked && now >= nextSample) {
			int32 milliwatts;
			if (hooks->read_power(&milliwatts) == B_OK) {
				powerSum += milliwatts;
				powerMin = powerSamples == 0
					? milliwatts : std::min(powerMin, milliwatts);
				powerMax = std::max(powerMax, milliwatts);
				powerSamples++;
			}
			nextSample = now + kPowerSampleInterval;
		}
		if (kickAt != 0 && !kicked && now >= kickAt) {
			status_t status = hooks->sleep_test_kick();
			device_manager_suspend_trace("test kick: %s", strerror(status));
			kicked = true;
			kickedAt = system_time();
		}

		// The next wake-up by the clock: the timeout, the platform's next
		// look, the next power reading, the test's kick. After the kick,
		// only the interrupt of its answer (or the timeout) wakes the CPU.
		bigtime_t wakeAt = deadline;
		if (!kicked) {
			bigtime_t candidates[3] = { nextPoll, nextSample, kickAt };
			for (int i = 0; i < 3; i++) {
				if (candidates[i] != 0
					&& (wakeAt == 0 || candidates[i] < wakeAt)) {
					wakeAt = candidates[i];
				}
			}
		}

		{
			InterruptsLocker _;
			if (hooks != NULL && hooks->sleep_pending != NULL
				&& hooks->sleep_pending()) {
				// something came in since the last look
				pendingSkips++;
				if (kicked && kickRounds == 0)
					kickPendingBeforeWait = true;
				lookNow = poll;
				continue;
			}
			if (wakeAt != 0) {
				arch_timer_set_hardware_timer(
					std::max(wakeAt - system_time(), (bigtime_t)1));
			} else
				arch_timer_clear_hardware_timer();
			arm64_cpu_idle_interrupts_disabled();
			// (what woke it is still pending: the timer, or else a device)
			if (arm64_timer_interrupt_pending())
				timerRounds++;
		}
		// (the interrupt that ended the wait was handled just now)
		rounds++;
		if (kicked)
			kickRounds++;
		if (rounds <= 32)
			device_manager_suspend_trace("round %" B_PRIu32, rounds);
		lookNow = poll;
	}
	bigtime_t loopEnd = system_time();
	bigtime_t slept = loopEnd - start;
	sCountInterrupts = false;

	{
		// the timers that came due get handled now
		InterruptsLocker _;
		arch_timer_set_hardware_timer(1000);
	}

	sWatchdogPhase = "resume";
	add_timer(&sResumeWatchdog, &resume_watchdog, kResumeWatchdogTimeout,
		B_ONE_SHOT_RELATIVE_TIMER);
	device_manager_suspend_trace("awake after %" B_PRIdBIGTIME " ms",
		slept / 1000);

	set_thread_priority(thread->id, oldPriority);
	if (hooks != NULL && hooks->sleep_end != NULL)
		hooks->sleep_end();
	if (devices)
		device_manager_resume(deviceFlags);
	cancel_timer(&sResumeWatchdog);

	scheduler_set_operation_mode((scheduler_mode)oldMode);
	thread_unpin_from_current_cpu(thread);
	if (!keepCPUs) {
		for (int32 cpu = 1; cpu < cpuCount; cpu++) {
			if (wasEnabled[cpu])
				cpu_set_enabled(cpu, true);
		}
	}
	// the frequency module writes its registers again, as after any sleep
	cpu_set_scheduler_mode((scheduler_mode)oldMode);
	if (verbose)
		device_manager_set_suspend_verbose(false);

	args->wake_reason = wakeReason;
	args->idle_rounds = rounds;
	args->wake_polls = polls;
	args->slept_us = slept;
	args->entry_us = entryTime;
	args->exit_us = system_time() - loopEnd;
	args->power_mw_min = powerMin;
	args->power_mw_max = powerMax;
	args->power_mw_average = powerSamples != 0
		? (int32)(powerSum / powerSamples) : -1;
	args->power_samples = powerSamples;
	last_wake_source(args->wake_source, sizeof(args->wake_source));

	INFO("woke up (%s%s%s) after %" B_PRIdBIGTIME " ms: %" B_PRIu32 " wake-ups "
		"of the boot CPU, %" B_PRIu32 " of them by the clock, %" B_PRIu32
		" looks at the wake sources (%" B_PRIu32 " before waiting); entry %"
		B_PRIdBIGTIME " ms, exit %" B_PRIu64 " ms\n",
		wakeReason == ARM64_S2IDLE_WAKE_EVENT ? "wake event: " : "timeout",
		wakeReason == ARM64_S2IDLE_WAKE_EVENT ? args->wake_source : "",
		pollByClock ? "" : ", no looks by the clock", slept / 1000, rounds,
		timerRounds, polls, pendingSkips, entryTime / 1000,
		args->exit_us / 1000);
	{
		char counts[160];
		size_t length = 0;
		counts[0] = '\0';
		for (int32 i = 0; i < kCountedVectors
				&& sInterruptCounts[i].count != 0; i++) {
			length += snprintf(counts + length, sizeof(counts) - length,
				" %" B_PRId32 ": %" B_PRId32, sInterruptCounts[i].vector,
				sInterruptCounts[i].count);
			if (length >= sizeof(counts))
				break;
		}
		INFO("device interrupts in the sleep (vector: count):%s%s, %"
			B_PRId32 " others\n", counts, counts[0] == '\0' ? " none" : "",
			sOtherInterrupts);
	}
	if (powerSamples != 0) {
		INFO("power in the sleep: %" B_PRId32 " mW on average (%" B_PRId32
			" to %" B_PRId32 ", %" B_PRIu32 " readings)\n",
			args->power_mw_average, powerMin, powerMax, powerSamples);
	}
	if (kicked) {
		INFO("test kick %" B_PRIdBIGTIME " ms in: %s; the sleep ended %"
			B_PRIdBIGTIME " us after it, %" B_PRIu32 " wake-ups after it\n",
			(kickedAt - start) / 1000,
			kickPendingBeforeWait ? "answered before the CPU waited (no "
				"proof of the interrupt)" : "the CPU waited for the answer",
			loopEnd - kickedAt, kickRounds);
	}
	return B_OK;
}


static status_t
suspend_syscall(const char* subsystem, uint32 function, void* buffer,
	size_t bufferSize)
{
	if (geteuid() != 0)
		return B_PERMISSION_DENIED;
	if (buffer == NULL || !IS_USER_ADDRESS(buffer))
		return B_BAD_ADDRESS;

	switch (function) {
		case ARM64_SUSPEND_ENTER_S2IDLE:
		{
			arm64_suspend_s2idle_args args = {};
			if (bufferSize != sizeof(args)
				|| user_memcpy(&args, buffer, sizeof(args)) != B_OK) {
				return B_BAD_VALUE;
			}
			status_t status = enter_s2idle(&args);
			if (status == B_OK
				&& user_memcpy(buffer, &args, sizeof(args)) != B_OK) {
				return B_BAD_ADDRESS;
			}
			return status;
		}

		case ARM64_SUSPEND_GET_TRACE:
		{
			const size_t size = 16384;
			char* trace = (char*)malloc(size);
			if (trace == NULL)
				return B_NO_MEMORY;
			MemoryDeleter traceDeleter(trace);
			size_t length = device_manager_get_suspend_trace(trace, size);
			if (bufferSize < length + 1)
				return B_BUFFER_OVERFLOW;
			return user_memcpy(buffer, trace, length + 1);
		}

		case ARM64_SUSPEND_GET_INFO:
		{
			arm64_suspend_info info = {};
			const arm64_platform_hooks* hooks = sleep_hooks();
			info.can_sleep = can_wake() ? 1 : 0;
			if (hooks != NULL && hooks->name != NULL)
				strlcpy(info.platform, hooks->name, sizeof(info.platform));
			if (bufferSize != sizeof(info))
				return B_BAD_VALUE;
			return user_memcpy(buffer, &info, sizeof(info));
		}
	}

	return B_BAD_VALUE;
}


void
arm64_suspend_init(void)
{
	register_generic_syscall(ARM64_SUSPEND_SYSCALLS, &suspend_syscall,
		ARM64_SUSPEND_SYSCALLS_VERSION, 0);
}
