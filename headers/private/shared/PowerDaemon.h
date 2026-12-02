/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _POWER_DAEMON_H
#define _POWER_DAEMON_H


/*!	What other programs ask the power daemon (src/servers/power). */


#define POWER_DAEMON_SIGNATURE	"application/x-vnd.Haiku-powermanagement"

namespace BPrivate {

enum {
	// Sleep now (suspend to idle), until a wake event (the power button)
	// or, with an int32 "timeout" in seconds, until then at the latest. The
	// display goes off, the wired network interfaces go down. The reply
	// comes after the sleep: int32 "status" (B_NOT_SUPPORTED where the
	// machine cannot sleep on request), and on B_OK int64 "slept" (us),
	// string "woken by", int64 "entry" and "exit" (us: suspending and
	// resuming), int32 "power" (mW, the average in the sleep, if read).
	POWER_DAEMON_SLEEP				= 'pwSL',

	// Whether the machine can sleep on request: bool "can sleep" in the
	// reply (Deskbar offers "Sleep" then).
	POWER_DAEMON_CAN_SLEEP			= 'pwSQ',
};

}	// namespace BPrivate


#endif	// _POWER_DAEMON_H
