/*
 * Copyright 2019 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#include <arch/real_time_clock.h>

#include <arch_platform_hooks.h>
#include <debug.h>
#include <interrupts.h>
#include <real_time_clock.h>
#include <real_time_data.h>
#include <smp.h>

#include <libfdt.h>


extern void* gFDT;


// Without a real-time clock driver the boot loader passes the firmware's
// clock, which then runs on from the system time.
static uint64 sClockSeconds;
static bigtime_t sClockSystemTime;

// A driver's clock (arm64_set_platform_hooks()): on Apple Silicon the
// firmware has none to pass on, the system management controller keeps it.
static const arm64_platform_hooks* sPlatformHooks;


static bool
can_call_platform_hooks()
{
	// the hooks sleep and take locks
	return sPlatformHooks != NULL && are_interrupts_enabled()
		&& !debug_debugger_running();
}


void
arm64_set_platform_hooks(const arm64_platform_hooks* hooks)
{
	sPlatformHooks = hooks;

	uint64 seconds;
	if (hooks != NULL && hooks->get_clock != NULL && can_call_platform_hooks()
		&& hooks->get_clock(&seconds) == B_OK) {
		dprintf("real time clock: %" B_PRIu64 " s, from the platform's "
			"driver\n", seconds);
		rtc_resync_from_hardware();
	}
}


const arm64_platform_hooks*
arm64_get_platform_hooks(void)
{
	return sPlatformHooks;
}


status_t
arch_rtc_init(kernel_args *args, struct real_time_data *data)
{
	if (gFDT == NULL || sClockSeconds != 0)
		return B_OK;

	int chosen = fdt_path_offset(gFDT, "/chosen");
	int length;
	const void* clock = chosen >= 0
		? fdt_getprop(gFDT, chosen, "haiku,firmware-clock", &length) : NULL;
	if (clock != NULL && length == sizeof(uint64)) {
		sClockSeconds = fdt64_to_cpu(*(const fdt64_t*)clock);
		sClockSystemTime = system_time();
	}
	return B_OK;
}


uint64
arch_rtc_get_hw_time(void)
{
	uint64 seconds;
	if (can_call_platform_hooks() && sPlatformHooks->get_clock != NULL
		&& sPlatformHooks->get_clock(&seconds) == B_OK) {
		sClockSeconds = seconds;
		sClockSystemTime = system_time();
		return seconds;
	}

	if (sClockSeconds == 0)
		return 0;
	return sClockSeconds + (system_time() - sClockSystemTime) / 1000000;
}


void
arch_rtc_set_hw_time(uint64 seconds)
{
	sClockSeconds = seconds;
	sClockSystemTime = system_time();

	if (can_call_platform_hooks() && sPlatformHooks->set_clock != NULL)
		sPlatformHooks->set_clock(seconds);
}


void
arch_rtc_set_system_time_offset(struct real_time_data *data, bigtime_t offset)
{
	atomic_set64(&data->arch_data.system_time_offset, offset);
}


bigtime_t
arch_rtc_get_system_time_offset(struct real_time_data *data)
{
	return atomic_get64(&data->arch_data.system_time_offset);
}
