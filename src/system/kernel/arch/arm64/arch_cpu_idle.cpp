/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Idle cores power down (PSCI CPU_SUSPEND with the device tree's
	power-down idle state) instead of only waiting in WFI, which leaves them
	powered at full voltage: the arm64 counterpart of x86's deep C-states.

	The device tree's state stops the core's timer ("local-timer-stop"), and
	nothing else would wake it for one of its timers, so a core powers down
	only while no timer is due on it; interrupts and inter-processor
	messages still wake it. It also takes a while to enter and leave the
	state, so a core powers down only when its recent idle periods were long
	(longer in low latency mode).

	Device interrupts are routed to every CPU (arch_int_assign_to_cpu()).
	One routed to a powered-down core would wake it through the GIC, as the
	inter-processor interrupts do, but it would wait for the core to come
	back first, and that wake-up path has only been tried with SGIs. So a
	core that takes device interrupts stays in WFI, as CPU 0 always does:
	in power saving mode the scheduler packs the interrupts onto the core
	that takes the small tasks, and the others still power down.

	Apple Silicon has no PSCI and no idle states in its device tree. Its
	cores power down in a "deep WFI" instead, which a register of the core
	itself switches on (arm64_apple_deep_wfi()). That state keeps the system
	registers, and the timer and the interrupt controller (AIC) still wake
	the core, so no timer has to be due later and every core may take it,
	CPU 0 and the ones that take device interrupts too. It costs some 10 us
	to leave, so a core goes there only when its recent idle periods and the
	time until its timer fires are long enough ("cpu_power_down_min_idle").
*/


#include <KernelExport.h>
#include <driver_settings.h>
#include <libfdt.h>

#include <arch/cpu.h>
#include <cpu.h>
#include <generic_syscall.h>
#include <kscheduler.h>
#include <smp.h>
#include <timer.h>
#include <vm/vm.h>

#include <new>
#include <scheduler.h>
#include <stdlib.h>
#include <string.h>

#include "arch_cpu_suspend.h"
#include "arch_timer.h"


extern void* gFDT;
int arm64_fdt_cpu_node(const void* fdt, uint64 mpidr);
uint32 arm64_psci_conduit();


#define ARM64_IDLE_SYSCALLS		"arm64_idle"
#define ARM64_IDLE_GET_STATS	1
	// buffer: uint32 count, uint32 enabled, then count x
	// { uint64 powered down, uint64 refused, uint64 microseconds down }
#define ARM64_IDLE_SET_ENABLED	2
	// buffer: uint32 enable
#define ARM64_IDLE_GET_DETAILS	3
	// buffer: uint32 count, uint32 enabled, uint64 minimum idle (us), then
	// count x { uint64 powered down, uint64 microseconds down, uint64 wake-ups
	// without an interrupt, uint64 general purpose registers lost, uint64
	// FP/SIMD registers lost }
#define ARM64_IDLE_SET_MIN_IDLE	4
	// buffer: uint64 microseconds

#define ARM64_PSCI_SMC			1


struct idle_stats {
	int64		poweredDown;
	int64		refused;
	int64		timeDown;
	bigtime_t	averageIdle;
	bigtime_t	downSince;
		// while powered down: since when (for the statistics)
	int64		spurious;
	int64		lostRegisters;
	int64		lostFPRegisters;
		// Apple's deep WFI: wake-ups without an interrupt, and how often
		// the core came back without its registers
} __attribute__((aligned(64)));


static bool sAvailable;
static bool sEnabled;
static uint64 sPowerState;
static bigtime_t sMinResidency;
static uint64 sEntryPhysical;
static phys_addr_t sContextsPhysical;
static arm64_suspend_context* sContexts;
static bool sUseSMC;
static idle_stats* sStats;
static int32 sCPUCount;
static bool sApple;
static bigtime_t sAppleMinIdle;
static bool* sAppleChecked;


// Apple's implementation defined registers that are read around the first
// deep WFI of each core: m1n1 sets bits in HID5 on both kinds of core
#define APL_CYC_OVRD		"S3_5_C15_C5_0"
#define APL_HID5			"S3_0_C15_C5_0"

static inline uint64
read_apple_register_cyc_ovrd()
{
	uint64 value;
	asm volatile("mrs %0, " APL_CYC_OVRD : "=r" (value));
	return value;
}


static inline uint64
read_apple_register_hid5()
{
	uint64 value;
	asm volatile("mrs %0, " APL_HID5 : "=r" (value));
	return value;
}


static inline void
clean_to_poc(void* address, size_t size)
{
	addr_t line = (addr_t)address & ~(addr_t)63;
	addr_t end = (addr_t)address + size;
	for (; line < end; line += 64)
		asm volatile("dc civac, %0" : : "r" (line) : "memory");
	asm volatile("dsb sy" : : : "memory");
}


/*!	The device tree's deepest idle state for the boot CPU, if it is entered
	through PSCI.
*/
static bool
find_idle_state()
{
	if (gFDT == NULL || fdt_check_header(gFDT) != 0)
		return false;

	int cpuNode = arm64_fdt_cpu_node(gFDT, gCPU[0].arch.mpidr);
	if (cpuNode < 0)
		return false;

	int length;
	const fdt32_t* states = (const fdt32_t*)fdt_getprop(gFDT, cpuNode,
		"cpu-idle-states", &length);
	if (states == NULL || length < 4)
		return false;

	// the last one listed is the deepest
	int node = fdt_node_offset_by_phandle(gFDT,
		fdt32_to_cpu(states[length / 4 - 1]));
	if (node < 0 || fdt_node_check_compatible(gFDT, node, "arm,idle-state") != 0)
		return false;

	const fdt32_t* parameter = (const fdt32_t*)fdt_getprop(gFDT, node,
		"arm,psci-suspend-param", &length);
	if (parameter == NULL || length != 4)
		return false;
	sPowerState = fdt32_to_cpu(*parameter);

	const fdt32_t* residency = (const fdt32_t*)fdt_getprop(gFDT, node,
		"min-residency-us", &length);
	sMinResidency = residency != NULL && length == 4
		? fdt32_to_cpu(*residency) : 1000;

	// only power-down states (PSCI StateType, bit 16) need all of this
	return (sPowerState & (1 << 16)) != 0;
}


/*!	An identity mapping of the 1 GiB around the trampoline, for the moment
	the MMU comes back on: TTBR0 then points at \a table0 (and \a table1).
*/
static bool
build_identity_map(uint64* table0, phys_addr_t table0Physical, uint64* table1,
	phys_addr_t table1Physical, phys_addr_t codePhysical, uint64* _ttbr0)
{
	uint64 tcr = READ_SPECIALREG(TCR_EL1);
	uint32 t0sz = tcr & 0x3f;
	uint32 tg0 = (tcr >> 14) & 0x3;
	uint32 vaBits = 64 - t0sz;
	if (tg0 != 0 || vaBits > 48 || vaBits <= 30
		|| codePhysical >= (1ULL << vaBits)) {
		dprintf("arm64 idle: no identity mapping (TCR %#" B_PRIx64 ")\n", tcr);
		return false;
	}

	uint64 mair = READ_SPECIALREG(MAIR_EL1);
	int attrIndex = -1;
	for (int i = 0; i < 8; i++) {
		if (((mair >> (i * 8)) & 0xff) == 0xff) {
			attrIndex = i;
			break;
		}
	}
	if (attrIndex < 0)
		return false;

	memset(table0, 0, B_PAGE_SIZE);
	memset(table1, 0, B_PAGE_SIZE);

	uint64 block = (codePhysical & ~((1ULL << 30) - 1))
		| (1ULL << 54)				// not executable at EL0
		| (1ULL << 10)				// access flag
		| (3ULL << 8)				// inner shareable
		| ((uint64)attrIndex << 2)
		| 0x1;						// block

	if (vaBits > 39) {
		table0[(codePhysical >> 39) & 0x1ff] = table1Physical | 0x3;
		table1[(codePhysical >> 30) & 0x1ff] = block;
		*_ttbr0 = table0Physical;
	} else {
		table0[(codePhysical >> 30) & 0x1ff] = block;
		*_ttbr0 = table0Physical;
	}

	clean_to_poc(table0, B_PAGE_SIZE);
	clean_to_poc(table1, B_PAGE_SIZE);
	return true;
}


static status_t
idle_syscall(const char* subsystem, uint32 function, void* buffer,
	size_t bufferSize)
{
	if (buffer == NULL || !IS_USER_ADDRESS(buffer))
		return B_BAD_VALUE;

	if (function == ARM64_IDLE_SET_ENABLED) {
		uint32 enable;
		if (bufferSize < sizeof(enable)
			|| user_memcpy(&enable, buffer, sizeof(enable)) != B_OK) {
			return B_BAD_ADDRESS;
		}
		sEnabled = sAvailable && enable != 0;
		return B_OK;
	}
	if (function == ARM64_IDLE_SET_MIN_IDLE) {
		uint64 minIdle;
		if (bufferSize < sizeof(minIdle)
			|| user_memcpy(&minIdle, buffer, sizeof(minIdle)) != B_OK) {
			return B_BAD_ADDRESS;
		}
		if (!sApple)
			return B_NOT_SUPPORTED;
		sAppleMinIdle = (bigtime_t)min_c(minIdle, 1000000ULL);
		return B_OK;
	}
	if (function == ARM64_IDLE_GET_DETAILS) {
		size_t size = 16 + (size_t)sCPUCount * 40;
		if (bufferSize < size)
			return B_BAD_VALUE;
		uint32 header[2] = { (uint32)sCPUCount, sEnabled ? 1u : 0u };
		uint64 minIdle = sApple ? sAppleMinIdle : 2 * sMinResidency;
		if (user_memcpy(buffer, header, sizeof(header)) != B_OK
			|| user_memcpy((uint8*)buffer + 8, &minIdle, 8) != B_OK) {
			return B_BAD_ADDRESS;
		}
		bigtime_t now = system_time();
		for (int32 i = 0; i < sCPUCount; i++) {
			bigtime_t since = atomic_get64(&sStats[i].downSince);
			int64 values[5] = { sStats[i].poweredDown,
				sStats[i].timeDown + (since != 0 ? now - since : 0),
				sStats[i].spurious, sStats[i].lostRegisters,
				sStats[i].lostFPRegisters };
			if (user_memcpy((uint8*)buffer + 16 + i * 40, values, 40) != B_OK)
				return B_BAD_ADDRESS;
		}
		return B_OK;
	}
	if (function != ARM64_IDLE_GET_STATS)
		return B_BAD_VALUE;

	size_t size = 8 + (size_t)sCPUCount * 24;
	if (bufferSize < size)
		return B_BAD_VALUE;
	uint32 header[2] = { (uint32)sCPUCount, sEnabled ? 1u : 0u };
	if (user_memcpy(buffer, header, sizeof(header)) != B_OK)
		return B_BAD_ADDRESS;
	bigtime_t now = system_time();
	for (int32 i = 0; i < sCPUCount; i++) {
		bigtime_t since = atomic_get64(&sStats[i].downSince);
		int64 values[3] = { sStats[i].poweredDown, sStats[i].refused,
			sStats[i].timeDown + (since != 0 ? now - since : 0) };
		if (user_memcpy((uint8*)buffer + 8 + i * 24, values, 24) != B_OK)
			return B_BAD_ADDRESS;
	}
	return B_OK;
}


/*!	Apple Silicon: the SoCs whose cores Linux' cpuidle-apple puts into deep
	WFI. The M1 (t8103) is where it was tried.
*/
static bool
is_apple_deep_wfi_soc()
{
	if (gFDT == NULL || fdt_check_header(gFDT) != 0
		|| fdt_node_check_compatible(gFDT, 0, "apple,arm-platform") != 0) {
		return false;
	}

	static const char* const kSoCs[] = { "apple,t8103", "apple,t8112",
		"apple,t6000", "apple,t6001", "apple,t6002", "apple,t6020",
		"apple,t6021", "apple,t6022" };
	for (size_t i = 0; i < B_COUNT_OF(kSoCs); i++) {
		if (fdt_node_check_compatible(gFDT, 0, kSoCs[i]) == 0)
			return true;
	}
	return false;
}


static void
apple_idle_init(void* settings)
{
	bool el2 = (READ_SPECIALREG(CurrentEL) >> 2) == 2;
	bool wanted = get_driver_boolean_parameter(settings, "cpu_power_down",
		true, true);
	const char* minIdle = get_driver_parameter(settings,
		"cpu_power_down_min_idle", NULL, NULL);
	sAppleMinIdle = minIdle != NULL ? strtoul(minIdle, NULL, 10) : 1000;
	if (sAppleMinIdle > 1000000)
		sAppleMinIdle = 1000000;

	sAppleChecked = new(std::nothrow) bool[sCPUCount];
	if (sAppleChecked == NULL)
		return;
	memset(sAppleChecked, 0, sizeof(bool) * sCPUCount);

	sApple = true;
	sAvailable = true;
	register_generic_syscall(ARM64_IDLE_SYSCALLS, idle_syscall, 1, 0);

	if (!wanted) {
		dprintf("arm64 idle: Apple deep WFI off (kernel settings)\n");
		return;
	}
	sEnabled = true;
	dprintf("arm64 idle: idle cores power down (Apple deep WFI) after idle "
		"periods of %" B_PRId64 " us, %s\n", sAppleMinIdle,
		el2 ? "EL2" : "EL1, a guest");
}


void
arm64_cpu_idle_init()
{
	sCPUCount = smp_get_num_cpus();
	sStats = new(std::nothrow) idle_stats[sCPUCount];
	if (sStats == NULL)
		return;
	memset(sStats, 0, sizeof(idle_stats) * sCPUCount);

	if (is_apple_deep_wfi_soc()) {
		void* settings = load_driver_settings("kernel");
		apple_idle_init(settings);
		unload_driver_settings(settings);
		return;
	}

	// On by default only where it was tried (RK3588: ROCK 5); elsewhere
	// "cpu_power_down true" in the kernel settings turns it on, and
	// "cpu_power_down false" off anywhere.
	bool tried = gFDT != NULL && fdt_check_header(gFDT) == 0
		&& fdt_node_check_compatible(gFDT, 0, "rockchip,rk3588") == 0;
	void* settings = load_driver_settings("kernel");
	bool wanted = get_driver_boolean_parameter(settings, "cpu_power_down",
		tried, true);
	unload_driver_settings(settings);
	if (!wanted) {
		dprintf("arm64 idle: power-down off (%s)\n",
			tried ? "kernel settings" : "not tried on this board");
		return;
	}

	uint32 conduit = arm64_psci_conduit();
	if (conduit == 0 || sCPUCount < 2 || !find_idle_state())
		return;
	sUseSMC = conduit == ARM64_PSCI_SMC;

	// one page of trampoline, two of identity mapping, then the contexts
	size_t contextsSize = ROUNDUP(sCPUCount * sizeof(arm64_suspend_context),
		B_PAGE_SIZE);
	size_t size = 3 * B_PAGE_SIZE + contextsSize;
	void* base;
	area_id area = create_area("arm64 cpu suspend", &base, B_ANY_KERNEL_ADDRESS,
		size, B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (area < 0)
		return;
	physical_entry entry;
	if (get_memory_map(base, size, &entry, 1) != B_OK) {
		delete_area(area);
		return;
	}
	phys_addr_t physical = entry.address;

	size_t codeSize = (addr_t)arm64_cpu_resume_end - (addr_t)arm64_cpu_resume;
	if (codeSize > B_PAGE_SIZE) {
		delete_area(area);
		return;
	}
	memcpy(base, (void*)arm64_cpu_resume, codeSize);
	clean_to_poc(base, codeSize);
	asm volatile("ic iallu; dsb sy; isb" : : : "memory");

	uint64 ttbr0;
	if (!build_identity_map((uint64*)((addr_t)base + B_PAGE_SIZE),
			physical + B_PAGE_SIZE, (uint64*)((addr_t)base + 2 * B_PAGE_SIZE),
			physical + 2 * B_PAGE_SIZE, physical, &ttbr0)) {
		delete_area(area);
		return;
	}

	sEntryPhysical = physical;
	sContexts = (arm64_suspend_context*)((addr_t)base + 3 * B_PAGE_SIZE);
	sContextsPhysical = physical + 3 * B_PAGE_SIZE;
	bool el2 = (READ_SPECIALREG(CurrentEL) >> 2) == 2;
	for (int32 i = 0; i < sCPUCount; i++) {
		uint64* values = sContexts[i].values;
		memset(values, 0, sizeof(arm64_suspend_context));
		values[CTX_IS_EL2 / 8] = el2 ? 1 : 0;
		values[CTX_IDMAP_TTBR0 / 8] = ttbr0;
		values[CTX_RESUME_VA / 8] = (uint64)arm64_cpu_resume_virtual;
		values[CTX_VA / 8] = (uint64)&sContexts[i];
	}

	register_generic_syscall(ARM64_IDLE_SYSCALLS, idle_syscall, 1, 0);

	sAvailable = true;
	sEnabled = true;
	dprintf("arm64 idle: cores power down when idle (PSCI state %#" B_PRIx64
		", residency %" B_PRId64 " us, %s)\n", sPowerState, sMinResidency,
		el2 ? "EL2" : "EL1");
}


/*!	The first deep WFI of a core: what it kept. */
static void
apple_check_first(int32 cpu, uint64 result, uint64 hid5, uint64 cycOverride)
{
	sAppleChecked[cpu] = true;
	if ((READ_SPECIALREG(CurrentEL) >> 2) != 2) {
		dprintf("arm64 idle: CPU %" B_PRId32 ": first deep WFI: general "
			"purpose registers %s, FP/SIMD registers %s\n", cpu,
			(result & (1ULL << 32)) != 0 ? "lost" : "kept",
			(result & (1ULL << 33)) != 0 ? "lost" : "kept");
		return;
	}
	uint64 hid5After = read_apple_register_hid5();
	uint64 cycOverrideAfter = read_apple_register_cyc_ovrd();
	dprintf("arm64 idle: CPU %" B_PRId32 ": first deep WFI: general purpose "
		"registers %s, FP/SIMD registers %s; HID5 %#" B_PRIx64 " %s, "
		"CYC_OVRD %#" B_PRIx64 " %s\n", cpu,
		(result & (1ULL << 32)) != 0 ? "lost" : "kept",
		(result & (1ULL << 33)) != 0 ? "lost" : "kept",
		hid5, hid5 == hid5After ? "kept" : "CHANGED",
		cycOverride, cycOverride == cycOverrideAfter ? "kept" : "CHANGED");
}


static void
apple_idle(int32 cpu)
{
	idle_stats& stats = sStats[cpu];

	cpu_status state = disable_interrupts();
	bigtime_t start = system_time();
	if (stats.averageIdle >= sAppleMinIdle
		&& arm64_timer_time_left() >= sAppleMinIdle) {
		bool check = !sAppleChecked[cpu];
		uint64 hid5 = 0, cycOverride = 0;
		if (check && (READ_SPECIALREG(CurrentEL) >> 2) == 2) {
			hid5 = read_apple_register_hid5();
			cycOverride = read_apple_register_cyc_ovrd();
		}

		atomic_set64(&stats.downSince, start);
		uint64 result = arm64_apple_deep_wfi();
		atomic_set64(&stats.downSince, 0);

		stats.poweredDown++;
		stats.timeDown += system_time() - start;
		stats.spurious += (uint32)result;
		if ((result & (1ULL << 32)) != 0)
			stats.lostRegisters++;
		if ((result & (1ULL << 33)) != 0)
			stats.lostFPRegisters++;
		if (check)
			apple_check_first(cpu, result, hid5, cycOverride);
	} else
		arm64_wfi();
	restore_interrupts(state);

	bigtime_t idle = system_time() - start;
	stats.averageIdle = (stats.averageIdle + idle) / 2;
}


/*!	The sleep's idle (arch_s2idle.cpp): called with interrupts disabled, so
	that whoever calls it can look for a wake-up first without missing one;
	a pending interrupt ends the wait all the same. The deepest state that
	keeps the core's timer and interrupts: Apple's deep WFI (where it is
	on), else WFI (a PSCI power-down would need a timer due later, see
	above). Returns whether the core was powered down.
*/
bool
arm64_cpu_idle_interrupts_disabled()
{
	int32 cpu = smp_get_current_cpu();
	if (!sApple || !sEnabled) {
		arm64_wfi();
		return false;
	}

	idle_stats& stats = sStats[cpu];
	bigtime_t start = system_time();
	atomic_set64(&stats.downSince, start);
	uint64 result = arm64_apple_deep_wfi();
	atomic_set64(&stats.downSince, 0);
	stats.poweredDown++;
	stats.timeDown += system_time() - start;
	stats.spurious += (uint32)result;
	if ((result & (1ULL << 32)) != 0)
		stats.lostRegisters++;
	if ((result & (1ULL << 33)) != 0)
		stats.lostFPRegisters++;
	return true;
}


extern "C" void
arm64_cpu_idle()
{
	int32 cpu = smp_get_current_cpu();
	if (sApple && sEnabled) {
		apple_idle(cpu);
		return;
	}
	if (!sEnabled || cpu == 0 || !gCPU[cpu].irqs.IsEmpty()) {
		// (read without the CPU's irqs_lock: an interrupt routed here just
		// after this look still wakes the core, a little later)
		arm64_wfi();
		return;
	}

	idle_stats& stats = sStats[cpu];
	// how long idle periods have to be: twice the state's residency, ten
	// times that in low latency mode (a thread waking up on a powered-down
	// core waits the exit latency)
	bigtime_t needed = 2 * sMinResidency;
	if (_user_get_scheduler_mode() != SCHEDULER_MODE_POWER_SAVING)
		needed *= 10;

	cpu_status state = disable_interrupts();
	bigtime_t start = system_time();
	bool deep = stats.averageIdle >= needed && !timer_events_pending();
	if (deep) {
		arm64_suspend_context* context = &sContexts[cpu];
		context->values[CTX_IDMAP_TCR / 8]
			= READ_SPECIALREG(TCR_EL1) & ~(1ULL << 7);
			// (EPD0 off: the identity mapping is in TTBR0)
		atomic_set64(&stats.downSince, start);
		int64 result = arm64_cpu_suspend(context, sPowerState,
			sEntryPhysical, sContextsPhysical
				+ cpu * sizeof(arm64_suspend_context),
			sUseSMC ? 1 : 0);
		atomic_set64(&stats.downSince, 0);
		if (result == 1) {
			stats.poweredDown++;
			stats.timeDown += system_time() - start;
		} else
			stats.refused++;
	} else
		arm64_wfi();
	restore_interrupts(state);

	bigtime_t idle = system_time() - start;
	stats.averageIdle = (stats.averageIdle + idle) / 2;
}
