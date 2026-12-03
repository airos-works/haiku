/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_ARM64_ARCH_PLATFORM_HOOKS_H_
#define _KERNEL_ARCH_ARM64_ARCH_PLATFORM_HOOKS_H_


/*!	What a driver does for the kernel on a machine whose firmware offers
	neither PSCI nor a clock: switching off, restarting, and the real time
	clock. On Apple Silicon all three are the system management controller's
	(the apple_smc module).

	The hooks are called from threads only, with interrupts enabled; where
	the kernel cannot offer that (the kernel debugger), it does without them.
*/


#include <SupportDefs.h>


typedef struct arm64_platform_hooks {
	/*!	Switches the machine off or restarts it. Returns only if that did
		not work.
	*/
	status_t	(*shutdown)(bool reboot);
	/*!	The hardware clock: seconds since 1970, UTC. */
	status_t	(*get_clock)(uint64* _seconds);
	status_t	(*set_clock)(uint64 seconds);

	/*!	Suspend to idle (arch_s2idle.cpp), for a platform whose wake sources
		need a driver's help: all are optional, and called by the sleeping
		thread with interrupts enabled (the other CPUs are disabled
		meanwhile), except sleep_pending().

		- sleep_can_wake(): whether something can end a sleep without a
		  timeout (the power button's notifications are on).
		- sleep_prepare(): before the devices are suspended, while files
		  can still be read (its settings).
		- sleep_begin(): before the boot CPU starts to idle: the wake
		  sources' interrupts on. B_OK if one is armed.
		- sleep_pending(): with interrupts disabled, right before the boot
		  CPU waits: whether something came in that sleep_poll() has to
		  look at (then it does not wait).
		- sleep_poll(): after every wake-up of the boot CPU, and by the
		  clock: looks at what came in and reports a wake event with
		  device_manager_wakeup_event(). Returns when it wants the next look
		  at the latest (B_INFINITE_TIMEOUT: only after an interrupt).
		- sleep_end(): after the sleep, before the devices resume.
		- sleep_test_kick(): for testing the wake interrupt: sends the
		  controller something it answers; the answer is reported as a wake
		  event by sleep_poll().
		- read_power(): the machine's power in milliwatts, for the
		  statistics of the sleep.
	*/
	bool		(*sleep_can_wake)(void);
	void		(*sleep_prepare)(void);
	status_t	(*sleep_begin)(void);
	bool		(*sleep_pending)(void);
	bigtime_t	(*sleep_poll)(void);
	void		(*sleep_end)(void);
	status_t	(*sleep_test_kick)(void);
	status_t	(*read_power)(int32* _milliwatts);
	const char*	name;
		// for the log: "Apple SMC"
} arm64_platform_hooks;


#ifdef __cplusplus
extern "C" {
#endif

/*!	Registers the hooks (they have to stay valid; NULL for a hook the driver
	does not have). With a clock, the system time is set from it at once.
*/
void arm64_set_platform_hooks(const arm64_platform_hooks* hooks);

const arm64_platform_hooks* arm64_get_platform_hooks(void);

#ifdef __cplusplus
}
#endif


#endif	/* _KERNEL_ARCH_ARM64_ARCH_PLATFORM_HOOKS_H_ */
