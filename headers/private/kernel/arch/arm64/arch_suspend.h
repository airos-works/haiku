/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_ARM64_SUSPEND_H
#define _KERNEL_ARCH_ARM64_SUSPEND_H


/*!	Suspend to idle on arm64 machines: what user land (power_daemon) asks the
	kernel for. Machines without a firmware sleep state (Apple Silicon has no
	PSCI) sleep this way only: user land stands still, the devices are
	suspended, the CPUs idle in their deepest state until a wake event (a
	driver's device_manager_wakeup_event(): the power button) or the
	timeout.
*/


#include <SupportDefs.h>


#define ARM64_SUSPEND_SYSCALLS			"arm64_suspend"
#define ARM64_SUSPEND_SYSCALLS_VERSION	1

enum {
	ARM64_SUSPEND_ENTER_S2IDLE	= 1,
		// struct arm64_suspend_s2idle_args
	ARM64_SUSPEND_GET_TRACE		= 2,
		// char buffer: the trace of the last suspend and resume
	ARM64_SUSPEND_GET_INFO		= 3,
		// struct arm64_suspend_info
};

struct arm64_suspend_s2idle_args {
	uint32	flags;
	uint32	timeout_ms;
		// 0: until a wake event (refused where nothing can wake the
		// machine)
	uint32	test_kick_ms;
		// ARM64_SUSPEND_TEST_PLATFORM_KICK: when

	// returned
	uint32	wake_reason;
	uint32	idle_rounds;
		// how often the boot CPU woke up
	uint32	wake_polls;
		// how often the platform's wake sources were looked at
	uint64	slept_us;
	uint64	entry_us;
		// from the call to the idle loop (the devices' suspend)
	uint64	exit_us;
		// from the end of the idle loop to the return (their resume)
	int32	power_mw_min;
	int32	power_mw_max;
	int32	power_mw_average;
		// the platform's power reading in the sleep (system power), -1 none
	uint32	power_samples;
	char	wake_source[32];
		// what the last wake event named ("power button")
};

// flags
enum {
	ARM64_SUSPEND_SKIP_DEVICES		= 0x02,
		// devices and power hooks stay as they are
	ARM64_SUSPEND_VERBOSE			= 0x04,
		// log every step of the devices' suspend and resume
	ARM64_SUSPEND_SKIP_POWER_HOOKS	= 0x08,
	ARM64_SUSPEND_SKIP_DEVICE_TREE	= 0x10,
	ARM64_SUSPEND_LIGHT_SLEEP		= 0x100,
		// as on x86: the power hooks only for a deep sleep stay out
	ARM64_SUSPEND_SAMPLE_POWER		= 0x200,
		// read the platform's power every few seconds in the sleep
	ARM64_SUSPEND_TEST_PLATFORM_KICK	= 0x400,
		// test: test_kick_ms into the sleep the platform sends its
		// controller something that answers through the interrupt alone
		// (no timer is armed after it): the answer is a wake event. Shows
		// that the platform's wake interrupt ends the sleep
	ARM64_SUSPEND_NO_POLL			= 0x800,
		// test: the platform's wake sources are looked at only after an
		// interrupt, never by the clock
	ARM64_SUSPEND_KEEP_CPUS			= 0x1000,
		// test: the other CPUs stay enabled
};

// wake_reason
enum {
	ARM64_S2IDLE_WAKE_EVENT		= 1,
	ARM64_S2IDLE_WAKE_TIMEOUT	= 2,
};

struct arm64_suspend_info {
	uint32	can_sleep;
		// the platform has a wake source: a sleep without a timeout ends
	uint32	flags;
	char	platform[32];
		// "Apple SMC"
};


#ifdef __cplusplus
extern "C" {
#endif

void arm64_suspend_init(void);

#ifdef __cplusplus
}
#endif


#endif	// _KERNEL_ARCH_ARM64_SUSPEND_H
