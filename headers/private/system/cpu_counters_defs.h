/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _SYSTEM_CPU_COUNTERS_DEFS_H
#define _SYSTEM_CPU_COUNTERS_DEFS_H


#include <OS.h>


/*!	The processors' performance counters, per thread and per team: the
	generic syscall subsystem CPU_COUNTERS_SYSCALLS, there only where the
	kernel has a backend for the machine's counters (Apple Silicon's own
	performance monitor so far; kernel side: <cpu_counters.h>).

	While counting is on, every thread and team adds up the processor
	cycles and the instructions retired while it ran, at user and at
	kernel level, and how much of each on the efficiency cores of a
	machine that has two kinds. A team's figures include those of its
	threads that are gone; "children" are the teams of the team that are
	gone, with their own children (as team_usage_info's B_TEAM_USAGE_
	CHILDREN), counted until their main thread left. A thread's, a team's
	and a CPU's figures are up to the call (the running threads' slices
	are counted first, on every CPU).

	Counting is off after the start. CPU_COUNTERS_START switches it on for
	as long as one caller that started it has not stopped it; what is
	counted before is kept.

	Where the counters can interrupt after so many events (sampling), the
	profiler samples by cycles or instructions retired instead of by time
	(<debugger.h>, debug_nub_start_profiler::counter; profile -e).
*/


#define CPU_COUNTERS_SYSCALLS		"cpu_counters"
#define CPU_COUNTERS_VERSION		1

enum {
	CPU_COUNTERS_GET_INFO		= 1,	// cpu_counters_info
	CPU_COUNTERS_START,					// no buffer
	CPU_COUNTERS_STOP,					// no buffer
	CPU_COUNTERS_GET_THREAD,			// cpu_counters_request
	CPU_COUNTERS_GET_TEAM,				// cpu_counters_request
	CPU_COUNTERS_GET_CHILDREN,			// cpu_counters_request (a team)
	CPU_COUNTERS_GET_CPUS,				// cpu_counters_cpus
	CPU_COUNTERS_TEST_SAMPLING			// cpu_counters_sampling_test (lab)
};

// a lab test of the overflow interrupt on the caller's CPU: the counter
// set to "preset", interrupting, while the caller spins "spin" iterations
// with interrupts on; what the registers said
typedef struct cpu_counters_sampling_test {
	uint32		counter;		// 0 cycles, 1 instructions
	uint32		pad;
	uint64		preset;
	uint64		spin;
	uint64		control_armed;	// out: PMCR0 after arming
	uint64		control_after;	// out: PMCR0 after the spin
	uint64		status_after;	// out: PMSR after the spin
	uint64		counter_armed;	// out: the counter after arming
	uint64		counter_after;	// out: and after the spin
	uint64		interrupts;		// out: overflow interrupts meanwhile
} cpu_counters_sampling_test;

// what is counted, the indices of cpu_counter_values::values
enum {
	CPU_COUNTER_CYCLES = 0,
	CPU_COUNTER_INSTRUCTIONS,
	CPU_COUNTER_EFFICIENCY_CYCLES,			// the part of the above on
	CPU_COUNTER_EFFICIENCY_INSTRUCTIONS,	// the efficiency cores
	CPU_COUNTER_COUNT
};

typedef struct cpu_counter_values {
	uint64		values[CPU_COUNTER_COUNT];
} cpu_counter_values;

typedef struct cpu_counters_info {
	char		name[32];		// of the counters ("Apple PMU")
	uint32		counters;		// CPU_COUNTER_COUNT
	uint32		users;			// callers counting (0: counting is off)
	uint32		cpu_count;
	uint32		efficiency_cpus;	// a bit per CPU
	// (since the profiler samples by them; a caller's smaller structure
	// ends before)
	uint32		sampling;		// the counters can interrupt the profiler
	uint64		overflows;		// samples they interrupted for so far
} cpu_counters_info;

typedef struct cpu_counters_request {
	int32				id;		// thread or team; -1: the caller's own
	cpu_counter_values	counts;	// out
} cpu_counters_request;

// cycles and instructions of each CPU while counting was on, the idle
// threads' included
typedef struct cpu_counters_cpus {
	uint32				count;	// in: entries of cpus; out: CPUs
	cpu_counter_values*	cpus;	// values 0 and 1 of each
} cpu_counters_cpus;


#endif	/* _SYSTEM_CPU_COUNTERS_DEFS_H */
