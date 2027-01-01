/*
 * Distributed under the terms of the MIT License.
 */
#ifndef KERNEL_UTIL_MAINTENANCE_TIMEOUT_H
#define KERNEL_UTIL_MAINTENANCE_TIMEOUT_H


#include <OS.h>


// Opt-in for background work only. Use the same absolute system-time grid
// across daemons, so work due close together can share a timer interrupt.
// Never advance a deadline or change a short or infinite wait.
static inline bigtime_t
maintenance_deadline(bigtime_t now, bigtime_t interval)
{
	if (interval <= 0)
		return now;
	if (interval >= B_INFINITE_TIMEOUT - now)
		return B_INFINITE_TIMEOUT;

	const bigtime_t deadline = now + interval;
	const bigtime_t quantum = 50000;
	if (interval < 1000000 || deadline > B_INFINITE_TIMEOUT - (quantum - 1))
		return deadline;
	return ((deadline + quantum - 1) / quantum) * quantum;
}


#endif	// KERNEL_UTIL_MAINTENANCE_TIMEOUT_H
