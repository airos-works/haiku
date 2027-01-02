/*
 * Copyright 2019 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */


#include <KernelExport.h>

extern "C" {
#include <libfdt.h>
}


#include <arch/cpu.h>
#include <arch/arm64/arch_cpu_type.h>
#include <arch/arm64/arch_platform_hooks.h>
#include <arch/arm64/arch_suspend.h>
#include <arch/arm64/arch_vm.h>
#include <arch/arm64/cache_line_size.h>
#include <boot/kernel_args.h>
#include <commpage.h>
#include <debug.h>
#include <elf.h>
#include <hardware_watchdog.h>
#include <interrupts.h>
#include <safemode.h>
#include <vm/vm.h>


extern "C" void _exception_vectors(void);

extern void* gFDT;
int arm64_fdt_cpu_node(const void* fdt, uint64 mpidr);
uint64 arm64_fdt_cpu_frequency(const void* fdt, int node);


static const uint32 kPsciVersion = 0x84000000;
static const uint32 kPsciSystemOff = 0x84000008;
static const uint32 kPsciSystemReset = 0x84000009;

static uint32 sPsciConduit = ARM64_PSCI_NONE;


static volatile uint32* sBcm2835Watchdog;

// The Apple watchdog's second timer, which resets the SoC: a counter that
// runs at the reference clock (24 MHz), and the count at which the reset
// comes ("bite"). Writing 0 to the counter pets it.
static volatile uint32* sAppleWatchdog = NULL;
static const uint32 kAppleWatchdogTime = 0x10 / 4;
static const uint32 kAppleWatchdogBiteTime = 0x14 / 4;
static const uint32 kAppleWatchdogControl = 0x1c / 4;
static const uint32 kAppleWatchdogResetEnable = 1 << 2;
static uint64 sAppleWatchdogFrequency = 24000000;


static int32
psci_call(uint32 function)
{
	register uint64 x0 asm("x0") = function;
	register uint64 x1 asm("x1") = 0;
	register uint64 x2 asm("x2") = 0;
	register uint64 x3 asm("x3") = 0;

	// These PSCI functions use the SMC32/HVC32 convention. Conservatively
	// clobber the caller-saved registers for older SMCCC implementations.
	if (sPsciConduit == ARM64_PSCI_SMC) {
		asm volatile("smc #0"
			: "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3)
			:
			: "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
			  "x12", "x13", "x14", "x15", "x16", "x17", "cc", "memory");
	} else if (sPsciConduit == ARM64_PSCI_HVC) {
		asm volatile("hvc #0"
			: "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3)
			:
			: "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
			  "x12", "x13", "x14", "x15", "x16", "x17", "cc", "memory");
	} else
		return -1;

	return (int32)x0;
}


/*!	libgcc's switch between its two kinds of atomic operations. GCC compiles
	every atomic operation into a call of an "outline atomic" helper, which
	uses the LSE instructions (CAS, SWP, LDADD, ...) when this flag is set
	and load/store-exclusive loops (LDAXR/STLXR) otherwise. Every image has
	its own copy of the flag, hidden; libgcc's Linux build sets it from the
	CPU's features, Haiku's never does: user land sets it in its glue code
	(init_term_dyn.c), the kernel here, its add-ons when they are loaded
	(elf.cpp).
*/
extern "C" bool __aarch64_have_lse_atomics
	__attribute__((visibility("hidden")));


/*!	Whether the kernel and its add-ons use the LSE atomic instructions:
	wherever the CPU has them (ARMv8.1 and later).

	On the M1 (Apple Silicon) the kernel runs at EL2. There spinlocks taken
	by load/store-exclusive exchanges could end up held by nobody when
	several cores contended for one with interrupts off: in a condition
	variable's _RemoveFromVariable(), three cores spun for ever on a lock
	whose value was the tag one of them had swapped in, and none of them
	had taken it (airos-works/haiku#334). macOS and Linux use the LSE
	instructions on these cores; with them the hang is gone. A Cortex-A72
	(Raspberry Pi 4) has no LSE and keeps the exclusive loops.
*/
static void
arm64_enable_lse_atomics()
{
	const uint64 isar0 = READ_SPECIALREG(ID_AA64ISAR0_EL1);
	if (((isar0 >> 20) & 0xf) >= 2)
		__aarch64_have_lse_atomics = true;
}


bool
arm64_have_lse_atomics()
{
	return __aarch64_have_lse_atomics;
}


bool gArm64Erratum2441007 = false;


status_t
arch_cpu_preboot_init_percpu(kernel_args *args, int curr_cpu)
{
	WRITE_SPECIALREG(VBAR_EL1, _exception_vectors);

	// The boot CPU decides, before the others run: all cores of a system
	// support the same instruction set.
	if (curr_cpu == 0)
		arm64_enable_lse_atomics();

	// An affected core can be the target of a TLBI from any other core.
	// Check every MIDR before the preboot rendezvous, including on mixed
	// systems where the boot CPU need not be an A55.
	const uint64 midr = READ_SPECIALREG(MIDR_EL1);
	if (CPU_IMPL(midr) == CPU_IMPL_ARM && CPU_PART(midr) == CPU_PART_CORTEX_A55) {
		const uint32 variant = (midr >> 20) & 0xf;
		const uint32 revision = midr & 0xf;
		if ((variant == 0 && revision <= 1)
			|| ((variant == 1 || variant == 2) && revision == 0)) {
			__atomic_store_n(&gArm64Erratum2441007, true, __ATOMIC_RELAXED);
		}
	}
	return B_OK;
}


/*!	The AT_HWCAP and AT_HWCAP2 bits (numbered as on Linux, see <sys/auxv.h>)
	of the features all CPUs have: a big.LITTLE system can only report what
	its smallest cores support. User land reads them from the commpage
	(getauxval()); libgcc picks its atomics by HWCAP_ATOMICS, for one.
*/
int64 gARM64HWCaps[2] = { -1, -1 };


static void
arm64_cpu_hwcaps(uint64 caps[2])
{
	const uint64 pfr0 = READ_SPECIALREG(ID_AA64PFR0_EL1);
	const uint64 isar0 = READ_SPECIALREG(ID_AA64ISAR0_EL1);
	const uint64 isar1 = READ_SPECIALREG(ID_AA64ISAR1_EL1);
	auto field = [](uint64 reg, int shift) { return (reg >> shift) & 0xf; };

	uint64 hwcap = 0;
	uint64 hwcap2 = 0;

	// FP and AdvSIMD: 0 present, 1 with half precision, 0xf absent
	if (field(pfr0, 16) != 0xf)
		hwcap |= 1UL << 0;
	if (field(pfr0, 16) == 1)
		hwcap |= 1UL << 9;
	if (field(pfr0, 20) != 0xf)
		hwcap |= 1UL << 1;
	if (field(pfr0, 20) == 1)
		hwcap |= 1UL << 10;
	if (field(pfr0, 48) >= 1)
		hwcap |= 1UL << 24;		// DIT

	if (field(isar0, 4) >= 1)
		hwcap |= 1UL << 3;		// AES
	if (field(isar0, 4) >= 2)
		hwcap |= 1UL << 4;		// PMULL
	if (field(isar0, 8) >= 1)
		hwcap |= 1UL << 5;		// SHA1
	if (field(isar0, 12) >= 1)
		hwcap |= 1UL << 6;		// SHA2
	if (field(isar0, 12) >= 2)
		hwcap |= 1UL << 21;		// SHA512
	if (field(isar0, 16) >= 1)
		hwcap |= 1UL << 7;		// CRC32
	if (field(isar0, 20) >= 2)
		hwcap |= 1UL << 8;		// ATOMICS (LSE)
	if (field(isar0, 28) >= 1)
		hwcap |= 1UL << 12;		// ASIMDRDM
	if (field(isar0, 32) >= 1)
		hwcap |= 1UL << 17;		// SHA3
	if (field(isar0, 36) >= 1)
		hwcap |= 1UL << 18;		// SM3
	if (field(isar0, 40) >= 1)
		hwcap |= 1UL << 19;		// SM4
	if (field(isar0, 44) >= 1)
		hwcap |= 1UL << 20;		// ASIMDDP
	if (field(isar0, 48) >= 1)
		hwcap |= 1UL << 23;		// ASIMDFHM
	if (field(isar0, 52) >= 1)
		hwcap |= 1UL << 27;		// FLAGM
	if (field(isar0, 52) >= 2)
		hwcap2 |= 1UL << 7;		// FLAGM2
	if (field(isar0, 60) >= 1)
		hwcap2 |= 1UL << 16;	// RNG

	if (field(isar1, 0) >= 1)
		hwcap |= 1UL << 16;		// DCPOP
	if (field(isar1, 0) >= 2)
		hwcap2 |= 1UL << 0;		// DCPODP
	if (field(isar1, 12) >= 1)
		hwcap |= 1UL << 13;		// JSCVT
	if (field(isar1, 16) >= 1)
		hwcap |= 1UL << 14;		// FCMA
	if (field(isar1, 20) >= 1)
		hwcap |= 1UL << 15;		// LRCPC
	if (field(isar1, 20) >= 2)
		hwcap |= 1UL << 26;		// ILRCPC
	if (field(isar1, 32) >= 1)
		hwcap2 |= 1UL << 8;		// FRINT
	if (field(isar1, 36) >= 1)
		hwcap |= 1UL << 29;		// SB

	caps[0] = hwcap;
	caps[1] = hwcap2;
}


/*!	Work per clock of a core design, against 1024 for the big out-of-order
	cores of its time (the scale of the device tree's capacity-dmips-mhz),
	for device trees without that property; 0 when the design is unknown.
	Rough classes only: a table that cannot tell cores apart is no worse
	than knowing nothing, the device tree's own figures win.
*/
static uint32
arm64_core_capacity(uint64 midr)
{
	uint32 part = CPU_PART(midr);
	switch (CPU_IMPL(midr)) {
		case CPU_IMPL_ARM:
			switch (part) {
				case CPU_PART_CORTEX_A34:
				case CPU_PART_CORTEX_A35:
				case CPU_PART_CORTEX_A53:
				case CPU_PART_CORTEX_A55:
				case CPU_PART_CORTEX_A510:
				case CPU_PART_CORTEX_A520:
				case CPU_PART_C1_NANO:
					return 400;
				case CPU_PART_CORTEX_A57:
				case CPU_PART_CORTEX_A72:
				case CPU_PART_CORTEX_A73:
					return 650;
				case CPU_PART_CORTEX_X1:
				case CPU_PART_CORTEX_X1C:
				case CPU_PART_CORTEX_X2:
				case CPU_PART_CORTEX_X3:
				case CPU_PART_CORTEX_X4:
				case CPU_PART_CORTEX_X925:
				case CPU_PART_C1_ULTRA:
				case CPU_PART_C1_PREMIUM:
				case CPU_PART_NEOVERSE_V1:
				case CPU_PART_NEOVERSE_V2:
				case CPU_PART_NEOVERSE_V3:
				case CPU_PART_NEOVERSE_V3AE:
					return 1300;
				default:
					return 1024;
			}
		case CPU_IMPL_QUALCOMM:
			return part == CPU_PART_KRYO400_SILVER ? 400
				: part == CPU_PART_KRYO400_GOLD ? 1024 : 0;
		case CPU_IMPL_APPLE:
			switch (part) {
				case CPU_PART_M1_ICESTORM:
				case CPU_PART_M1_ICESTORM_PRO:
				case CPU_PART_M1_ICESTORM_MAX:
				case CPU_PART_M2_BLIZZARD:
				case CPU_PART_M2_BLIZZARD_PRO:
					return 500;
				case CPU_PART_M1_FIRESTORM:
				case CPU_PART_M1_FIRESTORM_PRO:
				case CPU_PART_M1_FIRESTORM_MAX:
				case CPU_PART_M2_AVALANCHE:
					return 1300;
				default:
					return 0;
			}
		default:
			return 0;
	}
}


/*!	The CPU's capacity for the scheduler: the device tree's
	capacity-dmips-mhz (or the core design's class) times its top frequency
	when the device tree has one.
*/
static uint32
arm64_cpu_capacity(uint64 mpidr, uint64 midr)
{
	int node = -1;
	if (gFDT != NULL && fdt_check_header(gFDT) == 0)
		node = arm64_fdt_cpu_node(gFDT, mpidr);

	uint32 perClock = 0;
	if (node >= 0) {
		int length;
		const fdt32_t* dmips = (const fdt32_t*)fdt_getprop(gFDT, node,
			"capacity-dmips-mhz", &length);
		if (dmips != NULL && length == 4)
			perClock = fdt32_to_cpu(*dmips);
	}
	if (perClock == 0)
		perClock = arm64_core_capacity(midr);
	if (perClock == 0)
		return 0;

	uint64 frequency = node >= 0 ? arm64_fdt_cpu_frequency(gFDT, node) : 0;
	uint32 megahertz = frequency != 0 ? frequency / 1000000 : 1000;
	return perClock * megahertz;
}


// The instruction cache maintenance all CPUs allow (#235). CTR_EL0 differs
// between the cores of a big.LITTLE system: the ROCK 5's and the Cubie's
// Cortex-A55 have VIPT instruction caches that can hold a line under another
// index than the one the physical map gives it, their Cortex-A76 PIPT ones.
// Until every CPU has reported its cache type, the conservative way is used.
static int32 sCacheTypesReported;
static int32 sAliasingICacheSeen;
static int32 sMinDCacheLineShift = 31;
static int32 sMinICacheLineShift = 31;
static bool sPIPTInstructionCaches;
static uint64 sDCacheLineSize;
static uint64 sICacheLineSize;


static void
atomic_min32(int32* value, int32 candidate)
{
	int32 current = atomic_get(value);
	while (candidate < current) {
		int32 previous = atomic_test_and_set(value, candidate, current);
		if (previous == current)
			break;
		current = previous;
	}
}


static void
arm64_cache_type_add_cpu(uint32 cpuCount)
{
	uint64 ctr = READ_SPECIALREG(CTR_EL0);

	// L1Ip: 0b11 PIPT, 0b10 VIPT, 0b01 AIVIVT, 0b00 VPIPT. Only a PIPT cache
	// is sure to have no aliases (Linux assumes VIPT ones alias as well).
	if (((ctr >> 14) & 0x3) != 0x3)
		atomic_or(&sAliasingICacheSeen, 1);

	atomic_min32(&sMinDCacheLineShift, (ctr >> 16) & 0xf);
	atomic_min32(&sMinICacheLineShift, ctr & 0xf);

	if ((uint32)atomic_add(&sCacheTypesReported, 1) + 1 != cpuCount)
		return;

	// the last one: line sizes first, then the flag that makes them used
	sDCacheLineSize = UINT64_C(4) << atomic_get(&sMinDCacheLineShift);
	sICacheLineSize = UINT64_C(4) << atomic_get(&sMinICacheLineShift);
	bool pipt = atomic_get(&sAliasingICacheSeen) == 0;
	__atomic_store_n(&sPIPTInstructionCaches, pipt, __ATOMIC_RELEASE);

	dprintf("arm64: instruction caches of all %" B_PRIu32 " CPUs %s, lines "
		"%" B_PRIu64 "/%" B_PRIu64 " bytes (data/instruction)\n", cpuCount,
		pipt ? "PIPT: invalidated by line" : "may alias: invalidated whole",
		sDCacheLineSize, sICacheLineSize);
}


/*!	Whether this CPU is to tell 16 bit ASIDs apart. Only when all can, more than
	256 are used: the others would mix up two address spaces.

	A mistake in this would have programs see or change memory that is not
	theirs. So until it has run on enough different processors, it has to be
	switched on: "asid_16_bit true" in the kernel settings. Without it nothing
	changes: neither the CPU's setting, nor the number of ASIDs.
*/
static bool
arm64_asid_bits_add_cpu(kernel_args* args, int currentCPU)
{
	static bool sEnabled;
	static int32 sReported;
	static int32 sWith16Bits;

	const uint32 cpuCount = args->num_cpus;
	if (currentCPU == 0) {
		// The boot CPU gets here first, long before the others.
		sEnabled = get_safemode_boolean_early(args, "asid_16_bit", false);
	}
	if (!sEnabled)
		return false;

	const bool has16Bits = ID_AA64MMFR0_ASID_BITS(
		READ_SPECIALREG(ID_AA64MMFR0_EL1)) == ID_AA64MMFR0_ASID_BITS_16;
	if (has16Bits)
		atomic_add(&sWith16Bits, 1);

	if ((uint32)atomic_add(&sReported, 1) + 1 == cpuCount) {
		const bool use16Bits
			= (uint32)atomic_get(&sWith16Bits) == cpuCount;
		if (use16Bits)
			arm64_use_16_bit_asids();
		dprintf("arm64: %s bit ASIDs\n", use16Bits ? "16" : "8");
	}
	return has16Bits;
}


status_t
arch_cpu_init_percpu(kernel_args *args, int curr_cpu)
{
	uint64_t tcr = READ_SPECIALREG(TCR_EL1);
	uint64_t mmfr1 = READ_SPECIALREG(ID_AA64MMFR1_EL1);

	uint64_t hafdbs = ID_AA64MMFR1_HAFDBS(mmfr1);
	if (hafdbs == ID_AA64MMFR1_HAFDBS_AF) {
		tcr |= (1UL << 39);
	}
	if (hafdbs == ID_AA64MMFR1_HAFDBS_AF_DBS) {
		tcr |= (1UL << 40) | (1UL << 39);
	}
	if (arm64_asid_bits_add_cpu(args, curr_cpu))
		tcr |= TCR_ASID_16;

	WRITE_SPECIALREG(TCR_EL1, tcr);

	gCPU[curr_cpu].arch.mpidr = READ_SPECIALREG(MPIDR_EL1);
	gCPU[curr_cpu].arch.midr = READ_SPECIALREG(MIDR_EL1);
	gCPU[curr_cpu].capacity = arm64_cpu_capacity(gCPU[curr_cpu].arch.mpidr,
		gCPU[curr_cpu].arch.midr);

	uint64 caps[2];
	arm64_cpu_hwcaps(caps);
	atomic_and64(&gARM64HWCaps[0], caps[0]);
	atomic_and64(&gARM64HWCaps[1], caps[1]);

	arm64_cache_type_add_cpu(args->num_cpus);

	// The OS lock is set on cold reset and blocks the software step
	// exceptions used to single-step userland threads. Of MDSCR_EL1, only
	// SS is ours; leave what the firmware set.
	WRITE_SPECIALREG(OSLAR_EL1, 0);
	WRITE_SPECIALREG(MDSCR_EL1, READ_SPECIALREG(MDSCR_EL1) & ~DBG_MDSCR_SS);
	arm64_isb();
	gCPU[curr_cpu].arch.user_single_step = false;

	return 0;
}


status_t
arch_cpu_init(kernel_args *args)
{
	if (gArm64Erratum2441007)
		dprintf("arm64: enabled Cortex-A55 erratum 2441007 workaround\n");

	sPsciConduit = args->arch_args.psci_conduit;
	if (sPsciConduit == ARM64_PSCI_SMC || sPsciConduit == ARM64_PSCI_HVC) {
		int32 version = psci_call(kPsciVersion);
		if (version >= 2) {
			dprintf("PSCI: version %" B_PRId32 ".%" B_PRId32 " via %s\n",
				version >> 16, version & 0xffff,
				sPsciConduit == ARM64_PSCI_SMC ? "SMC" : "HVC");
		} else {
			dprintf("PSCI: unsupported version response %" B_PRId32 "\n", version);
			sPsciConduit = ARM64_PSCI_NONE;
		}
	} else
		sPsciConduit = ARM64_PSCI_NONE;

	dprintf("arm64: atomic operations: %s\n", __aarch64_have_lse_atomics
		? "LSE instructions" : "load/store-exclusive loops");

	for (uint32 i = 0; i < args->num_cpus; i++) {
		cpu_ent* cpu = &gCPU[i];

		cpu->topology_id[CPU_TOPOLOGY_PACKAGE] = 0;
		cpu->topology_id[CPU_TOPOLOGY_CORE] = i;
		cpu->topology_id[CPU_TOPOLOGY_SMT] = 0;
	}
	return B_OK;
}


static uint32
fdt_cells(const void* fdt, int node, const char* name)
{
	const fdt32_t* cells = (const fdt32_t*)fdt_getprop(fdt, node, name, NULL);
	return cells != NULL ? fdt32_to_cpu(*cells) : 0;
}


/*!	Boards without PSCI need another way to restart. The Raspberry Pi 4's
	firmware provides none, but its power management block has a watchdog
	that resets the SoC (Linux: bcm2835_wdt.c).
*/
static void
init_bcm2835_watchdog(kernel_args* args)
{
	const void* fdt = args->arch_args.fdt;
	if (fdt == NULL || fdt_check_header(fdt) != 0)
		return;

	int node = fdt_node_offset_by_compatible(fdt, -1, "brcm,bcm2835-pm-wdt");
	if (node < 0)
		return;

	int bus = fdt_parent_offset(fdt, node);
	int length;
	const fdt32_t* reg = (const fdt32_t*)fdt_getprop(fdt, node, "reg", &length);
	const fdt32_t* ranges = bus >= 0
		? (const fdt32_t*)fdt_getprop(fdt, bus, "ranges", &length) : NULL;
	if (reg == NULL || ranges == NULL || fdt_cells(fdt, bus, "#address-cells") != 1
		|| fdt_cells(fdt, bus, "#size-cells") != 1
		|| fdt_cells(fdt, fdt_parent_offset(fdt, bus), "#address-cells") != 2) {
		return;
	}

	// <child address, parent address (two cells), size>
	uint64 address = fdt32_to_cpu(reg[0]);
	for (int i = 0; i + 4 <= length / 4; i += 4) {
		uint64 child = fdt32_to_cpu(ranges[i]);
		uint64 parent = (uint64)fdt32_to_cpu(ranges[i + 1]) << 32
			| fdt32_to_cpu(ranges[i + 2]);
		uint64 size = fdt32_to_cpu(ranges[i + 3]);
		if (address >= child && address - child < size) {
			address = address - child + parent;
			break;
		}
	}

	void* mapped;
	area_id area = map_physical_memory("bcm2835 watchdog",
		address & ~(phys_addr_t)(B_PAGE_SIZE - 1), B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (area < 0)
		return;

	sBcm2835Watchdog = (volatile uint32*)((addr_t)mapped
		+ (address & (B_PAGE_SIZE - 1)));
	dprintf("restart and shutdown through the BCM2835 watchdog at %#" B_PRIx64
		"\n", address);
}


static void
bcm2835_watchdog_shutdown(bool reboot)
{
	const uint32 kPassword = 0x5a000000;
	const uint32 kResetControl = 0x1c / 4;
	const uint32 kResetStatus = 0x20 / 4;
	const uint32 kWatchdog = 0x24 / 4;

	if (!reboot) {
		// Boot partition 63 tells the firmware to stay off after the reset.
		sBcm2835Watchdog[kResetStatus]
			= kPassword | sBcm2835Watchdog[kResetStatus] | 0x555;
	}

	// a full reset when the watchdog runs out, which is in ten ticks
	sBcm2835Watchdog[kWatchdog] = kPassword | 10;
	sBcm2835Watchdog[kResetControl]
		= kPassword | (sBcm2835Watchdog[kResetControl] & ~0x30u) | 0x20;
}


/*!	Apple Silicon has no PSCI either. Its watchdog (apple,wdt) restarts the
	machine, and it has to be looked after for another reason: U-Boot arms it
	with a minute's time and leaves it running when it starts the system, so
	a kernel that does nothing about it is reset a minute into the boot.
	The registers are those of U-Boot's apple_wdt.c.
*/
static void
init_apple_watchdog(kernel_args* args)
{
	const void* fdt = args->arch_args.fdt;
	if (fdt == NULL || fdt_check_header(fdt) != 0)
		return;

	int node = fdt_node_offset_by_compatible(fdt, -1, "apple,wdt");
	if (node < 0)
		return;

	// The SoC bus' addresses are the CPU's: two cells each.
	int length;
	const fdt32_t* reg = (const fdt32_t*)fdt_getprop(fdt, node, "reg", &length);
	int bus = fdt_parent_offset(fdt, node);
	if (reg == NULL || length < 16 || bus < 0
		|| fdt_cells(fdt, bus, "#address-cells") != 2) {
		return;
	}
	uint64 address = (uint64)fdt32_to_cpu(reg[0]) << 32 | fdt32_to_cpu(reg[1]);

	void* mapped;
	area_id area = map_physical_memory("apple watchdog",
		address & ~(phys_addr_t)(B_PAGE_SIZE - 1), B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (area < 0)
		return;

	sAppleWatchdog = (volatile uint32*)((addr_t)mapped
		+ (address & (B_PAGE_SIZE - 1)));
	uint32 control = sAppleWatchdog[kAppleWatchdogControl];
	sAppleWatchdog[kAppleWatchdogControl] = 0;

	// the counter's clock: a fixed clock in the device tree
	const fdt32_t* clock = (const fdt32_t*)fdt_getprop(fdt, node, "clocks",
		&length);
	int clockNode = clock != NULL && length >= 4
		? fdt_node_offset_by_phandle(fdt, fdt32_to_cpu(*clock)) : -1;
	uint32 frequency = clockNode >= 0
		? fdt_cells(fdt, clockNode, "clock-frequency") : 0;
	if (frequency >= 1000000)
		sAppleWatchdogFrequency = frequency;

	dprintf("restart through the Apple watchdog at %#" B_PRIx64 " (%" B_PRIu64
		" Hz); %s\n", address, sAppleWatchdogFrequency,
		(control & kAppleWatchdogResetEnable) != 0
			? "stopped it, the firmware left it running" : "it was stopped");
}


static void
apple_watchdog_restart()
{
	// runs out at once; the reset follows within 25 ms
	sAppleWatchdog[kAppleWatchdogTime] = 0;
	sAppleWatchdog[kAppleWatchdogBiteTime] = 0;
	sAppleWatchdog[kAppleWatchdogControl] = kAppleWatchdogResetEnable;
}


//	#pragma mark - the Apple watchdog as the kernel's hardware watchdog


static status_t
apple_watchdog_arm(bigtime_t timeout)
{
	uint64 ticks = (uint64)timeout * sAppleWatchdogFrequency / 1000000;
	if (ticks > UINT32_MAX)
		return B_BAD_VALUE;
	sAppleWatchdog[kAppleWatchdogTime] = 0;
	sAppleWatchdog[kAppleWatchdogBiteTime] = (uint32)ticks;
	sAppleWatchdog[kAppleWatchdogControl] = kAppleWatchdogResetEnable;
	return B_OK;
}


static void
apple_watchdog_pet()
{
	sAppleWatchdog[kAppleWatchdogTime] = 0;
}


static void
apple_watchdog_disarm()
{
	sAppleWatchdog[kAppleWatchdogControl] = 0;
}


static bigtime_t
apple_watchdog_remaining()
{
	if ((sAppleWatchdog[kAppleWatchdogControl] & kAppleWatchdogResetEnable)
			== 0) {
		return -1;
	}
	uint32 time = sAppleWatchdog[kAppleWatchdogTime];
	uint32 bite = sAppleWatchdog[kAppleWatchdogBiteTime];
	return time >= bite ? 0
		: (bigtime_t)((uint64)(bite - time) * 1000000 / sAppleWatchdogFrequency);
}


static hardware_watchdog sAppleHardwareWatchdog = {
	"Apple watchdog",
	0,
	&apple_watchdog_arm,
	&apple_watchdog_pet,
	&apple_watchdog_disarm,
	&apple_watchdog_remaining
};


status_t
arch_cpu_init_post_vm(kernel_args *args)
{
	if (sPsciConduit == ARM64_PSCI_NONE) {
		init_bcm2835_watchdog(args);
		init_apple_watchdog(args);
	}

	return B_OK;
}


uint32
arm64_psci_conduit()
{
	return sPsciConduit;
}


void arm64_cpu_idle_init();
void arm64_apple_cpu_counters_init();


status_t
arch_cpu_init_post_modules(kernel_args *args)
{
	arm64_cpu_idle_init();
	arm64_suspend_init();
	// Apple's performance monitor for the cycle and instruction counts of
	// threads (nothing on other cores)
	arm64_apple_cpu_counters_init();

	if (sAppleWatchdog != NULL) {
		sAppleHardwareWatchdog.max_timeout
			= (bigtime_t)((uint64)UINT32_MAX * 1000000 / sAppleWatchdogFrequency);
		hardware_watchdog_register(&sAppleHardwareWatchdog);
	}

	// On Apple Silicon the clock and the power switch are the system
	// management controller's. Its module registers both when it is
	// loaded, which a driver may have done already (the PCIe bridge).
	if (sAppleWatchdog != NULL && arm64_get_platform_hooks() == NULL) {
		module_info* module;
		status_t status = get_module("generic/apple_smc/v1", &module);
		if (status != B_OK) {
			dprintf("no system management controller module (%s): no clock, "
				"no power off\n", strerror(status));
		}
	}
	return B_OK;
}


status_t
arch_cpu_shutdown(bool reboot)
{
	// A platform driver's way first (Apple's system management controller).
	// It sleeps and takes locks: not from the kernel debugger.
	const arm64_platform_hooks* hooks = arm64_get_platform_hooks();
	if (sPsciConduit == ARM64_PSCI_NONE && hooks != NULL
		&& hooks->shutdown != NULL && are_interrupts_enabled()
		&& !debug_debugger_running()) {
		status_t status = hooks->shutdown(reboot);
		dprintf("the platform's %s did not happen: %s\n",
			reboot ? "restart" : "power off", strerror(status));
	}

	if (sPsciConduit == ARM64_PSCI_NONE && sAppleWatchdog != NULL) {
		// Switching off is the system management controller's alone.
		if (!reboot)
			return B_NOT_SUPPORTED;

		dprintf("watchdog: system reset\n");
		disable_interrupts();
		apple_watchdog_restart();
		while (true)
			asm volatile("wfi");
	}

	if (sPsciConduit == ARM64_PSCI_NONE) {
		if (sBcm2835Watchdog == NULL)
			return B_NOT_SUPPORTED;

		dprintf("watchdog: system %s\n", reboot ? "reset" : "off");
		disable_interrupts();
		bcm2835_watchdog_shutdown(reboot);
		while (true)
			asm volatile("wfi");
	}

	dprintf("PSCI: requesting system %s\n", reboot ? "reset" : "off");
	cpu_status state = disable_interrupts();
	int32 result = psci_call(reboot ? kPsciSystemReset : kPsciSystemOff);
	restore_interrupts(state);

	// A successful SYSTEM_RESET or SYSTEM_OFF never returns.
	dprintf("PSCI: system %s returned %" B_PRId32 "\n",
		reboot ? "reset" : "off", result);
	return B_ERROR;
}


void
arch_cpu_sync_icache(void *address, size_t len)
{
	if (len == 0)
		return;

	// Line sizes valid for every CPU once all have reported; before that,
	// this CPU's own, together with the invalidation of everything.
	const bool pipt = __atomic_load_n(&sPIPTInstructionCaches,
		__ATOMIC_ACQUIRE);
	uint64_t dcacheLineSize = sDCacheLineSize;
	uint64_t icacheLineSize = sICacheLineSize;
	if (!pipt) {
		uint64_t ctr = READ_SPECIALREG(CTR_EL0);
		dcacheLineSize = arm64_data_cache_line_size(ctr);
		icacheLineSize = arm64_instruction_cache_line_size(ctr);
	}

	uint64_t addr = (uint64_t)address;
	uint64_t end = addr + len;

	for (uint64_t address_dcache = ROUNDDOWN(addr, dcacheLineSize);
	     address_dcache < end; address_dcache += dcacheLineSize) {
		asm volatile ("dc cvau, %0" : : "r"(address_dcache) : "memory");
	}

	asm volatile("dsb ish" : : : "memory");

	if (pipt) {
		// No CPU has an instruction cache that can hold the line under
		// another address than its physical one: invalidating the lines of
		// this address (any alias of the memory, the physical map's too) is
		// enough, in the inner-shareable domain, and leaves the rest of
		// every CPU's instruction cache alone.
		for (uint64_t address_icache = ROUNDDOWN(addr, icacheLineSize);
		     address_icache < end; address_icache += icacheLineSize) {
			asm volatile ("ic ivau, %0" : : "r"(address_icache) : "memory");
		}
	} else {
		// Executable mappings are synchronized through the physical map,
		// whose virtual address can have a different I-cache index from the
		// execution address. Invalidate every alias in the inner-shareable
		// domain. Another CPU can have an aliasing VIPT I-cache even when
		// this CPU uses PIPT.
		asm volatile("ic ialluis" : : : "memory");
	}
	asm volatile("dsb ish" : : : "memory");
	asm volatile("isb" : : : "memory");
}


void
arch_cpu_invalidate_tlb_range(intptr_t, addr_t start, addr_t end)
{
	arch_cpu_global_tlb_invalidate();
}


void
arch_cpu_invalidate_tlb_list(intptr_t, addr_t pages[], int num_pages)
{
	arch_cpu_global_tlb_invalidate();
}


void
arch_cpu_global_tlb_invalidate()
{
	asm(
		"dsb ishst\n"
		"tlbi vmalle1\n"
		"dsb ish\n"
		"isb\n"
	);
}


void
arch_cpu_user_tlb_invalidate(intptr_t)
{
	arch_cpu_global_tlb_invalidate();
}
