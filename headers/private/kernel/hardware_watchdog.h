/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_HARDWARE_WATCHDOG_H
#define _KERNEL_HARDWARE_WATCHDOG_H


/*!	A watchdog that resets the machine when nobody pets it in time, and
	what the kernel does with one: a safety net for restarts. From the
	moment a restart can no longer be cancelled (the registrar's second
	phase, then the kernel's system_shutdown()) the watchdog is armed with
	a generous time (60 s, the kernel setting "restart_watchdog_timeout"),
	so that a restart that hangs ends in a reset instead of a machine that
	only answers pings. A power off never arms it, and disarms it.
	"restart_watchdog false" in the kernel settings switches the net off.

	Shortly before the reset (15 s), a report of the hang is written to
	/var/log/restart_watchdog_report: the shutdown steps (the syslog
	buffer's end) and every thread with what it waits for and its kernel
	stack, if the disk still takes it.

	There is no watchdog for the running system: a busy machine is never
	reset unless something arms it.

	A platform registers its watchdog once threads and modules are up
	(arch_cpu_init_post_modules()). Its functions may be called with
	interrupts disabled and from the kernel debugger.
*/


#include <SupportDefs.h>


typedef struct hardware_watchdog {
	const char*	name;
	bigtime_t	max_timeout;
	status_t	(*arm)(bigtime_t timeout);
		// (re)starts the count: the machine resets after timeout
	void		(*pet)(void);
		// starts the count again
	void		(*disarm)(void);
	bigtime_t	(*remaining)(void);
		// until the reset; -1 when not armed
} hardware_watchdog;


#ifdef __cplusplus
extern "C" {
#endif

void hardware_watchdog_register(const hardware_watchdog* watchdog);

status_t hardware_watchdog_arm(bigtime_t timeout);
status_t hardware_watchdog_pet(void);
status_t hardware_watchdog_disarm(void);

/*!	The restart's safety net (see above): \a reboot \c true arms it, or
	arms it again for at least \a minimum (a step that may take that long);
	\c false (a power off) disarms it.
*/
void hardware_watchdog_restart_guard(bool reboot, bigtime_t minimum);

/*!	Whether the next restart is to hang on purpose (testing the net). */
bool hardware_watchdog_test_hang_restart(void);

#ifdef __cplusplus
}
#endif


#endif	/* _KERNEL_HARDWARE_WATCHDOG_H */
