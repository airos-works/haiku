/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The performance monitor of Apple Silicon's cores as the kernel's
	cycle and instruction counters (<cpu_counters.h>).

	Apple's cores have a monitor of their own, not ARM's PMUv3: ten
	counters, PMC0 counting cycles and PMC1 instructions retired, the
	others events chosen in PMESR0/1. PMCR0 switches each counter on and
	says how an overflow interrupts (off here: the counters are only read;
	the AIC code keeps the interrupt off), PMCR1 at which exception levels
	each counter counts. The register numbers and fields are those of
	m1n1's MIT-licensed src/cpu_regs.h and proxyclient/experiments
	(lap.py, dmp.py: PMCR1 all ones counts at every level).

	Only on Apple's cores (MIDR implementer 0x61): the registers are
	implementation defined and undefined anywhere else.
*/


#include <cpu_counters.h>

#include <arch/cpu.h>
#include <arch/arm64/arch_cpu_type.h>
#include <cpu.h>
#include <smp.h>


#define APL_PMCR0_EL1			"s3_1_c15_c0_0"
#define APL_PMCR1_EL1			"s3_1_c15_c1_0"
#define APL_PMC0_EL1			"s3_2_c15_c0_0"
#define APL_PMC1_EL1			"s3_2_c15_c1_0"

// PMCR0: counters 0 and 1 on
#define PMCR0_COUNTERS			0x3
// PMCR1: counters 0 and 1 at EL0 (AArch32 and AArch64), EL1 and the
// level above (one byte a level, a bit a counter)
#define PMCR1_COUNTERS			0x03030303ull


#define READ_APL(reg) ({ \
	uint64 _value; \
	asm volatile("mrs %0, " reg : "=r" (_value)); \
	_value; })
#define WRITE_APL(reg, value) \
	asm volatile("msr " reg ", %0" : : "r" ((uint64)(value)))


static void
apple_start()
{
	WRITE_APL(APL_PMCR1_EL1, READ_APL(APL_PMCR1_EL1) | PMCR1_COUNTERS);
	WRITE_APL(APL_PMCR0_EL1, READ_APL(APL_PMCR0_EL1) | PMCR0_COUNTERS);
	asm volatile("isb" ::: "memory");
}


static void
apple_stop()
{
	WRITE_APL(APL_PMCR0_EL1, READ_APL(APL_PMCR0_EL1) & ~(uint64)PMCR0_COUNTERS);
	WRITE_APL(APL_PMCR1_EL1, READ_APL(APL_PMCR1_EL1) & ~PMCR1_COUNTERS);
	asm volatile("isb" ::: "memory");
}


static void
apple_read(uint64 values[2])
{
	values[0] = READ_APL(APL_PMC0_EL1);
	values[1] = READ_APL(APL_PMC1_EL1);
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


static const cpu_counters_backend sAppleCounters = {
	"Apple PMU",
	&apple_start,
	&apple_stop,
	&apple_read,
	&apple_is_efficiency_cpu
};


/*!	Registers the counters when every CPU is one of Apple's. */
void
arm64_apple_cpu_counters_init()
{
	int32 count = smp_get_num_cpus();
	for (int32 i = 0; i < count; i++) {
		if (CPU_IMPL(gCPU[i].arch.midr) != CPU_IMPL_APPLE)
			return;
	}
	cpu_counters_register_backend(&sAppleCounters);
}
