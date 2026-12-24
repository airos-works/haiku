/*
 * Copyright 2019-2026 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#include <OS.h>

#include <arch_cpu.h>
#include <libroot_private.h>

#include "system_time_conversion.h"


// 0 until the first call. (Several threads may compute it at the same time,
// they all get the same.)
static uint64 sConversionFactor;


static uint64 __attribute__((noinline))
init_conversion_factor(void)
{
	uint64 frequency;
	asm volatile("mrs %0, CNTFRQ_EL0" : "=r"(frequency));

	uint64 factor = system_time_conversion_factor(frequency);
	__atomic_store_n(&sConversionFactor, factor, __ATOMIC_RELAXED);
	return factor;
}


bigtime_t
system_time(void)
{
	uint64 ticks;
	uint64 factor = __atomic_load_n(&sConversionFactor, __ATOMIC_RELAXED);
	if (__builtin_expect(factor == 0, 0))
		factor = init_conversion_factor();

	// Prevent reordering which could cause time to jump back.
	arm64_isb();
	asm volatile("mrs %0, CNTVCT_EL0" : "=r"(ticks));

	return ticks_to_system_time(ticks, factor);
}
