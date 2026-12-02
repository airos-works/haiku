/*
 * Copyright 2026 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef ARM64_ARCH_TIMER_H
#define ARM64_ARCH_TIMER_H

#include <SupportDefs.h>

status_t arm64_timer_per_cpu_init();

// For interrupt controllers that get the timer as an FIQ rather than as one
// of their own inputs (Apple's AIC): the vector the timer's handler is
// installed on, and whether the timer is asking for it right now.
int32 arm64_timer_irq();
bool arm64_timer_interrupt_pending();

// Microseconds until this CPU's timer fires (B_INFINITE_TIMEOUT: not armed).
bigtime_t arm64_timer_time_left();

#endif // ARM64_ARCH_TIMER_H
