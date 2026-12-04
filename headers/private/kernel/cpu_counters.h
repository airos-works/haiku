/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_CPU_COUNTERS_H
#define _KERNEL_CPU_COUNTERS_H


#include <SupportDefs.h>

#include <cpu_counters_defs.h>


namespace BKernel {
	struct Thread;
	struct Team;
}
using BKernel::Thread;
using BKernel::Team;


/*!	The processors' performance counters (cpu_counters.cpp), counted per
	thread and per team at every context switch while counting is on. An
	architecture that knows its machine's counters registers a backend;
	where none does nothing of this runs (the context switch looks at
	gCpuCountersActive only) and the generic syscall subsystem
	CPU_COUNTERS_SYSCALLS does not exist.

	The backend's hooks run on the CPU they are about, with interrupts
	off. A backend that can also interrupt when a counter has counted so
	many events (sample_arm, sample_disarm) lets the profiler sample by
	them (user_debugger.cpp): it calls cpu_counters_overflow() from that
	interrupt. Its read() stays a running count meanwhile.
*/
typedef struct cpu_counters_backend {
	const char*	name;
	//!	Starts the cycle and instruction counters of this CPU.
	void		(*start)(void);
	//!	Stops them (as they were before start()).
	void		(*stop)(void);
	/*!	The cycle (0) and instruction (1) counters now, as running
		counts (a count lower than the last one read means the counters
		were reset or wrapped: that slice is not counted). */
	void		(*read)(uint64 values[2]);
	//!	Whether this CPU is an efficiency core.
	bool		(*is_efficiency_cpu)(void);

	// sampling (both NULL: none)
	/*!	Makes counter \a counter (0 cycles, 1 instructions) of this CPU
		interrupt once it has counted \a count more events (also while
		counting is off), in place of what was armed. */
	void		(*sample_arm)(int counter, uint64 count);
	/*!	Stops that; returns the events that were still to be counted (0:
		it was due). */
	uint64		(*sample_disarm)(void);
	//!	The lab's test (cpu_counters_sampling_test), interrupts on.
	status_t	(*sample_test)(struct cpu_counters_sampling_test* test);
} cpu_counters_backend;


#ifdef __cplusplus
extern "C" {
#endif

//!	Counting is on.
extern bool gCpuCountersActive;
//!	Counting was on at some time: teams have figures for their parents.
extern bool gCpuCountersUsed;

/*!	Called once, when the kernel's modules are up; registers the
	subsystem. */
status_t cpu_counters_register_backend(const cpu_counters_backend* backend);

/*!	The scheduler, interrupts off: \a from leaves this CPU, \a to comes. */
void cpu_counters_switch(Thread* from, Thread* to);

/*!	A thread is leaving (interrupts off, still in its team): its last
	slice so far is counted to it and its team. */
void cpu_counters_thread_exits(Thread* thread);

/*!	A team is gone (team_remove_team(), its parent's lock held): what it
	and its children counted goes to its parent's children. */
void cpu_counters_team_removed(Team* team, Team* parent);

/*!	Sampling: whether the backend can, and arming and disarming this CPU's
	counter (interrupts off; cpu_counters_backend). */
bool cpu_counters_can_sample(void);
void cpu_counters_sample_arm(int counter, uint64 count);
uint64 cpu_counters_sample_disarm(void);

/*!	The backend's overflow interrupt: the armed counter of this CPU has
	counted its events and is disarmed (interrupts off); \a userCode: the
	interrupt came while user code ran (else the kernel's). */
void cpu_counters_overflow(bool userCode);

#ifdef __cplusplus
}
#endif


#endif	/* _KERNEL_CPU_COUNTERS_H */
