/*
 * Distributed under the terms of the MIT License.
 */
#ifndef _POWER_CAPABILITIES_H
#define _POWER_CAPABILITIES_H


#if defined(__aarch64__)
#	include <arch/arm64/arch_suspend.h>
#	include <syscalls.h>
#endif

namespace BPrivate {

inline bool
SystemSupportsSleepOnRequest()
{
#if defined(__aarch64__)
	arm64_suspend_info info = {};
	return _kern_generic_syscall(ARM64_SUSPEND_SYSCALLS, ARM64_SUSPEND_GET_INFO,
		&info, sizeof(info)) == B_OK && info.can_sleep != 0;
#else
	return false;
#endif
}

}

#endif
