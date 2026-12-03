/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _SYSTEM_HARDWARE_WATCHDOG_DEFS_H
#define _SYSTEM_HARDWARE_WATCHDOG_DEFS_H


/*!	The generic syscall of the kernel's hardware watchdog
	(<kernel/hardware_watchdog.h>), for _kern_generic_syscall(). Where no
	watchdog is registered, the subsystem does not exist and every call
	fails with B_NAME_NOT_FOUND. All functions but the info need root.
*/


#include <SupportDefs.h>


#define HARDWARE_WATCHDOG_SYSCALLS			"hardware_watchdog"
#define HARDWARE_WATCHDOG_SYSCALLS_VERSION	1


enum {
	HARDWARE_WATCHDOG_GET_INFO = 1,
		// hardware_watchdog_info
	HARDWARE_WATCHDOG_ARM,
		// bigtime_t: the time without a pet after which the machine resets
	HARDWARE_WATCHDOG_PET,
	HARDWARE_WATCHDOG_DISARM,

	HARDWARE_WATCHDOG_RESTART_GUARD,
		// no argument: the restart's safety net (the registrar, once a
		// restart can no longer be cancelled): armed with the restart's
		// timeout, unless the kernel settings switch it off
	HARDWARE_WATCHDOG_RESTART_GUARD_PAUSE,
		// no argument: disarmed while the restart waits for a person (a
		// debugger's alert); the next RESTART_GUARD arms it again
	HARDWARE_WATCHDOG_TEST_HANG_RESTART
		// no argument: the next restart hangs in the kernel on purpose,
		// for testing the safety net
};


typedef struct hardware_watchdog_info {
	char		name[32];
	bigtime_t	max_timeout;
	bigtime_t	remaining;
		// until the reset; -1 when not armed
	bigtime_t	restart_timeout;
		// the restart's safety net; 0 when switched off
} hardware_watchdog_info;


#endif	/* _SYSTEM_HARDWARE_WATCHDOG_DEFS_H */
