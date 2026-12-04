/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The performance monitor of Apple Silicon's cores as the kernel's
	cycle and instruction counters (<cpu_counters.h>).

	Apple's cores have a monitor of their own, not ARM's PMUv3: ten
	counters, PMC0 counting cycles and PMC1 instructions retired, the
	others events chosen in PMESR0/1. PMCR0 switches each counter on and
	says how an overflow interrupts, PMCR1 at which exception levels each
	counter counts. The register numbers and fields are those of m1n1's
	MIT-licensed src/cpu_regs.h, proxyclient/m1n1/apple_regs.json and
	proxyclient/experiments (lap.py, dmp.py: PMCR1 all ones counts at every
	level).

	Sampling (the profiler): a counter set to 2^47 - n counts n events
	until its bit 47 is set; with its PMI bit and PMCR0's interrupt mode
	FIQ that raises an FIQ (IACT set), which the AIC code hands to
	arm64_apple_cpu_counters_fiq(). A counter that is set this way no
	longer counts from where it was: read() gives running counts
	("accumulated" plus what the hardware counted since it was last set),
	so counting goes on across samples.

	Only on Apple's cores (MIDR implementer 0x61): the registers are
	implementation defined and undefined anywhere else.
*/


#include <cpu_counters.h>

#include <arch/cpu.h>
#include <arch/arm64/arch_cpu_type.h>
#include <cpu.h>
#include <smp.h>
#include <thread.h>


#define APL_PMCR0_EL1			"s3_1_c15_c0_0"
#define APL_PMCR1_EL1			"s3_1_c15_c1_0"
#define APL_PMC0_EL1			"s3_2_c15_c0_0"
#define APL_PMC1_EL1			"s3_2_c15_c1_0"
#define APL_PMSR_EL1			"s3_1_c15_c13_0"

// PMCR0: counters 0 and 1 on
#define PMCR0_COUNTERS			0x3
// how an overflow interrupts (FIQ: 4), whether it does now, and each
// counter's own enable for it
#define PMCR0_IMODE_MASK		(7ull << 8)
#define PMCR0_IMODE_FIQ			(4ull << 8)
#define PMCR0_IACT				(1ull << 11)
#define PMCR0_PMI(counter)		(1ull << (12 + (counter)))
#define PMCR0_PMIS				(PMCR0_PMI(0) | PMCR0_PMI(1))

// a counter interrupts when its bit 47 becomes set (47 bits count)
#define OVERFLOW_AT				(1ull << 47)
// PMCR1: counters 0 and 1 at EL0 (AArch32 and AArch64), EL1 and the
// level above (one byte a level, a bit a counter)
#define PMCR1_COUNTERS			0x03030303ull


#define READ_APL(reg) ({ \
	uint64 _value; \
	asm volatile("mrs %0, " reg : "=r" (_value)); \
	_value; })
#define WRITE_APL(reg, value) \
	asm volatile("msr " reg ", %0" : : "r" ((uint64)(value)))


// a CPU's own; changed with interrupts off, on that CPU only
struct apple_cpu_state {
	uint64	accumulated[2];	// the running counts when "written" was set
	uint64	written[2];		// what the counter held then
	int32	armed;			// the counter that interrupts, or -1
	bool	counting;		// cpu_counters' start() .. stop()
	uint32	spurious;		// FIQs in a row with the counter not due
} CACHE_LINE_ALIGN;

static apple_cpu_state sStates[SMP_MAX_CPUS];
static bool sRegistered;
static bool sSamplingBroken;
static uint64 sOverflows;
static uint64 sSpurious;


static inline uint64
read_counter(int counter)
{
	return counter == 0 ? READ_APL(APL_PMC0_EL1) : READ_APL(APL_PMC1_EL1);
}


static inline void
write_counter(int counter, uint64 value)
{
	if (counter == 0)
		WRITE_APL(APL_PMC0_EL1, value);
	else
		WRITE_APL(APL_PMC1_EL1, value);
}


/*!	The running count of \a counter whose hardware counter holds \a value.
	A counter lower than what was written was reset (a core that was powered
	off): it counted from 0.
*/
static inline uint64
running_count(const apple_cpu_state& state, int counter, uint64 value)
{
	uint64 written = state.written[counter];
	return state.accumulated[counter]
		+ (value >= written ? value - written : value);
}


//!	Takes what the counters counted into "accumulated".
static inline void
fold(apple_cpu_state& state)
{
	for (int i = 0; i < 2; i++) {
		uint64 value = read_counter(i);
		state.accumulated[i] = running_count(state, i, value);
		state.written[i] = value;
	}
}


static inline apple_cpu_state&
this_cpu()
{
	return sStates[smp_get_current_cpu()];
}


static void
apple_start()
{
	this_cpu().counting = true;
	WRITE_APL(APL_PMCR1_EL1, READ_APL(APL_PMCR1_EL1) | PMCR1_COUNTERS);
	WRITE_APL(APL_PMCR0_EL1, READ_APL(APL_PMCR0_EL1) | PMCR0_COUNTERS);
	asm volatile("isb" ::: "memory");
}


static void
apple_stop()
{
	apple_cpu_state& state = this_cpu();
	state.counting = false;
	if (state.armed >= 0) {
		// the sampling goes on with them
		return;
	}
	WRITE_APL(APL_PMCR0_EL1, READ_APL(APL_PMCR0_EL1) & ~(uint64)PMCR0_COUNTERS);
	WRITE_APL(APL_PMCR1_EL1, READ_APL(APL_PMCR1_EL1) & ~PMCR1_COUNTERS);
	asm volatile("isb" ::: "memory");
}


static void
apple_read(uint64 values[2])
{
	apple_cpu_state& state = this_cpu();
	for (int i = 0; i < 2; i++)
		values[i] = running_count(state, i, read_counter(i));
}


static void
apple_sample_arm(int counter, uint64 count)
{
	if (sSamplingBroken || counter < 0 || counter > 1)
		return;
	apple_cpu_state& state = this_cpu();
	if (count == 0)
		count = 1;
	if (count >= OVERFLOW_AT)
		count = OVERFLOW_AT - 1;

	fold(state);
	uint64 value = OVERFLOW_AT - count;
	write_counter(counter, value);
	state.written[counter] = value;
	state.armed = counter;
	state.spurious = 0;

	WRITE_APL(APL_PMCR1_EL1, READ_APL(APL_PMCR1_EL1) | PMCR1_COUNTERS);
	uint64 control = READ_APL(APL_PMCR0_EL1)
		& ~(PMCR0_IMODE_MASK | PMCR0_IACT | PMCR0_PMIS);
	WRITE_APL(APL_PMCR0_EL1, control | PMCR0_COUNTERS | PMCR0_PMI(counter)
		| PMCR0_IMODE_FIQ);
	asm volatile("isb" ::: "memory");
}


static uint64
apple_sample_disarm()
{
	apple_cpu_state& state = this_cpu();
	if (state.armed < 0)
		return 0;

	uint64 control = READ_APL(APL_PMCR0_EL1)
		& ~(PMCR0_IMODE_MASK | PMCR0_IACT | PMCR0_PMIS);
	if (!state.counting)
		control &= ~(uint64)PMCR0_COUNTERS;
	WRITE_APL(APL_PMCR0_EL1, control);
	if (!state.counting)
		WRITE_APL(APL_PMCR1_EL1, READ_APL(APL_PMCR1_EL1) & ~PMCR1_COUNTERS);
	asm volatile("isb" ::: "memory");

	uint64 value = read_counter(state.armed);
	uint64 left = value >= state.written[state.armed] && value < OVERFLOW_AT
		? OVERFLOW_AT - value : 0;
	fold(state);
	state.armed = -1;
	return left;
}


static bool
apple_is_efficiency_cpu()
{
	uint64 midr = READ_SPECIALREG(MIDR_EL1);
	switch (CPU_PART(midr)) {
		case CPU_PART_M1_ICESTORM:
		case CPU_PART_M1_ICESTORM_PRO:
		case CPU_PART_M1_ICESTORM_MAX:
		case CPU_PART_M2_BLIZZARD:
		case CPU_PART_M2_BLIZZARD_PRO:
			return true;
		default:
			return false;
	}
}


static status_t
apple_sample_test(cpu_counters_sampling_test* test)
{
	if (test->counter > 1)
		return B_BAD_VALUE;
	uint64 before = sOverflows;
	cpu_status interruptState = disable_interrupts();
	apple_cpu_state& state = this_cpu();
	apple_sample_arm(test->counter, 1);
	// the given preset instead of the period's
	write_counter(test->counter, test->preset);
	state.written[test->counter] = test->preset;
	asm volatile("isb" ::: "memory");
	test->control_armed = READ_APL(APL_PMCR0_EL1);
	test->counter_armed = read_counter(test->counter);
	restore_interrupts(interruptState);

	uint64 n = test->spin;
	if (n > 0)
		asm volatile("1: subs %0, %0, #1\n b.ne 1b" : "+r"(n) :: "cc");

	interruptState = disable_interrupts();
	test->control_after = READ_APL(APL_PMCR0_EL1);
	test->status_after = READ_APL(APL_PMSR_EL1);
	test->counter_after = read_counter(test->counter);
	apple_sample_disarm();
	restore_interrupts(interruptState);
	test->interrupts = sOverflows - before;
	return B_OK;
}


static const cpu_counters_backend sAppleCounters = {
	"Apple PMU",
	&apple_start,
	&apple_stop,
	&apple_read,
	&apple_is_efficiency_cpu,
	&apple_sample_arm,
	&apple_sample_disarm,
	&apple_sample_test
};


/*!	The AIC's FIQ: whether it was this CPU's counter overflow interrupt
	(handled then: the sample taken, the counter armed again or not).
*/
bool
arm64_apple_cpu_counters_fiq()
{
	if (!sRegistered)
		return false;
	uint64 control = READ_APL(APL_PMCR0_EL1);
	if ((control & PMCR0_IACT) == 0)
		return false;

	apple_cpu_state& state = this_cpu();
	if (state.armed >= 0 && read_counter(state.armed) < OVERFLOW_AT
		&& read_counter(state.armed) >= state.written[state.armed]) {
		// not due (yet): acknowledged, still armed; in case the interrupt
		// cannot be acknowledged, sampling stops for good after a while
		WRITE_APL(APL_PMCR0_EL1, control & ~PMCR0_IACT);
		asm volatile("isb" ::: "memory");
		atomic_add64((int64*)&sSpurious, 1);
		if (++state.spurious >= 1000) {
			sSamplingBroken = true;
			apple_sample_disarm();
			dprintf("cpu counters: overflow interrupts that do not stop; "
				"no more sampling\n");
		}
		return true;
	}

	if (state.armed < 0) {
		// none was asked for
		WRITE_APL(APL_PMCR0_EL1,
			control & ~(PMCR0_IMODE_MASK | PMCR0_IACT | PMCR0_PMIS));
		asm volatile("isb" ::: "memory");
		return true;
	}

	// what was interrupted: the frame the FIQ pushed
	bool userCode = false;
	Thread* thread = thread_get_current_thread();
	if (thread != NULL && thread->arch_info.iframes.index > 0) {
		iframe* frame = thread->arch_info.iframes.frames[
			thread->arch_info.iframes.index - 1];
		userCode = (frame->spsr & PSR_M_MASK) == PSR_M_EL0t;
	}

	atomic_add64((int64*)&sOverflows, 1);
	apple_sample_disarm();
	cpu_counters_overflow(userCode);
	return true;
}


/*!	Registers the counters when every CPU is one of Apple's. */
void
arm64_apple_cpu_counters_init()
{
	int32 count = smp_get_num_cpus();
	for (int32 i = 0; i < count; i++) {
		if (CPU_IMPL(gCPU[i].arch.midr) != CPU_IMPL_APPLE)
			return;
	}
	for (int32 i = 0; i < SMP_MAX_CPUS; i++)
		sStates[i].armed = -1;
	if (cpu_counters_register_backend(&sAppleCounters) == B_OK)
		sRegistered = true;
}
