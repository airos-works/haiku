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
