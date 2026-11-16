/*
 * Copyright 2017 The Fuchsia Authors
 * Copyright 2026 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

#include "arch_int_gicv3.h"
#include "arch_int_gicv3_its.h"
#include "arch_int_gicv3_its_generic.h"

#include "cpu.h"
#include "debug.h"
#include "gicv3_regs.h"
#include "smp.h"
#include "vm/vm.h"

#include <arch/arm64/rk3588_mbi.h>
#include <arch/arm64/rk3588_its.h>
#include <driver_settings.h>
#include <new>
#include <util/AutoLock.h>

extern "C" {
#include <libfdt.h>
}

extern void* gFDT;

// #define TRACE_ARCH_INT_GICV3
#ifdef TRACE_ARCH_INT_GICV3
#define TRACE(x...) dprintf(x)
#else
#define TRACE(x...) do {} while (0)
#endif

#define ICI_IRQ 0


GICv3InterruptController::GICv3InterruptController(phys_addr_t gicd_phys_addr,
	phys_addr_t gicr_phys_addr, uint32_t num_cpus)
	: fNumCpus(num_cpus)
{
	// until PerCpuInit() has found each CPU's redistributor by its affinity
	for (int32 i = 0; i < SMP_MAX_CPUS; i++)
		fGicrIndex[i] = i;

	area_id gicd_area = vm_map_physical_memory(B_SYSTEM_TEAM, "intc-gicv3-gicd", (void**)&fGicdBase,
		B_ANY_KERNEL_ADDRESS, GICD_REG_SIZE, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		gicd_phys_addr, false);
	if (gicd_area < 0) {
		panic("not able to map the memory area for gicd\n");
		return;
	}

	uint32_t pidr2 = GICD_PIDR2;
	uint32_t rev = (pidr2 >> GICD_PIDR2_ARCHREV_SHIFT) & GICD_PIDR2_ARCHREV_MASK;
	if (rev != GICV3 && rev != GICV4) {
		panic("Unknown GIC revision %d", rev);
		return;
	}

	// set the redistributor stride based on the spec and version
	if (rev == GICV3)
		fGicrStride = 0x20000;
	else // rev == GICv4
		fGicrStride = 0x40000;

	size_t redistributor_size = num_cpus * fGicrStride;
	area_id gicr_area = vm_map_physical_memory(B_SYSTEM_TEAM, "intc-gicv3-gicr", (void**)&fGicrBase,
		B_ANY_KERNEL_ADDRESS, redistributor_size, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		gicr_phys_addr, false);
	if (gicr_area < 0) {
		panic("not able to map the memory area for gicr\n");
		return;
	}

	uint32_t typer = GICD_TYPER;
	fMaxInt = static_cast<int32_t>((typer & 0x1f) + 1) * 32;
	// SGIs and PPIs (the timers) are banked per CPU: they are not routed
	reserve_io_interrupt_vectors(32, 0, INTERRUPT_TYPE_LOCAL_IRQ);
	reserve_io_interrupt_vectors(fMaxInt - 32, 32, INTERRUPT_TYPE_IRQ);
	LoadRoutingSetting();

	dprintf("GICv3 detected: rev %u, max interrupts %u, TYPER %#x\n", rev, fMaxInt, typer);
	// disable the distributor
	GICD_CTLR = 0;
	_WaitForMask(&GICD_CTLR, GICD_CTLR_RWP, 0);
	arm64_isb();

	// distributor config: mask and clear all spis, set group 1, default priority, level-sensitive.
	for (int32 i = 32; i < fMaxInt; i += 32) {
		GICD_ICENABLER(i / 32) = ~0;
		GICD_ICPENDR(i / 32) = ~0;
		GICD_IGROUPR(i / 32) = ~0;
		GICD_IGRPMODR(i / 32) = 0;
		for (uint32 j = 0; j < 8; j++)
			GICD_IPRIORITYR(i / 4 + j) = 0x80808080;
		GICD_ICFGR(i / 16) = 0;
		GICD_ICFGR(i / 16 + 1) = 0;
	}
	_WaitForMask(&GICD_CTLR, GICD_CTLR_RWP, 0);

	// enable distributor with ARE, group 1 enable
	GICD_CTLR = CTLR_ENABLE_G0 | CTLR_ENABLE_G1NS | CTLR_ARE_S;
	_WaitForMask(&GICD_CTLR, GICD_CTLR_RWP, 0);

	// ensure we're running on the cpu gCPU[0] points to
	ASSERT((READ_SPECIALREG(mpidr_el1) & CPU_AFF_MASK) == (gCPU[0].arch.mpidr & CPU_AFF_MASK));

	// set spi to target cpu 0 and its associated affinity. must do this after ARE enable.
	// AssignToCpu() moves each one when its handler is installed.
	for (int32_t i = 32; i < fMaxInt; i++)
		GICD_IROUTER(i) = gCPU[0].arch.mpidr & CPU_AFF_MASK;

	PerCpuInit();

	memory_full_barrier();
	arm64_isb();

	dprintf("GICv3: GICD phys %#lx, "
			"GICR offset/stride %#lx/%#lx\n",
		gicd_phys_addr, gicr_phys_addr, fGicrStride);
	_InitMbi(gicd_phys_addr, gicr_phys_addr);
	_InitIts(gicd_phys_addr, gicr_phys_addr);
}


void
GICv3InterruptController::_InitIts(phys_addr_t distributor, phys_addr_t redistributor)
{
	if (_InitGenericIts(redistributor))
		return;

	void* settings = load_driver_settings("gicv3_its");
	if (settings == nullptr)
		return;
	const char* profile = get_driver_parameter(settings, "firmware_profile", "", "");
	bool allowed = strcmp(profile, "rock5-itx-edk2-v1.1-dt-its-nvme") == 0
		&& distributor == Gicv3Mbi::kDistributor
		&& redistributor == Gicv3Mbi::kRedistributor
		&& Rk3588Its::FirmwareMatches(gFDT) && !msi_supported();
	bool trace = get_driver_boolean_parameter(settings, "trace", false, false);
	bool forceHighTables = get_driver_boolean_parameter(settings,
		"force_high_tables", false, false);
	bool lpiRouting = get_driver_boolean_parameter(settings, "lpi_routing",
		false, true);
	unload_driver_settings(settings);
	if (!allowed || GICD_TYPER != 0x7b040f) {
		dprintf("GICv3 ITS: firmware profile rejected\n");
		return;
	}
	GICv3Its* its = new(std::nothrow) GICv3Its;
	if (its == nullptr)
		return;
	status_t status = its->Init(fGicrBase, fNumCpus, trace, forceHighTables,
		lpiRouting);
	if (status != B_OK) {
		dprintf("GICv3 ITS: initialization rejected/failed: %" B_PRId32 "\n", status);
		return;
	}
	fIts = its;
	msi_set_interface(fIts);
}


/*!	Sets up the ITSs listed under the GIC's device tree node from scratch, on
	machines whose firmware leaves LPIs off. Enabled on the SC8280XP and on
	QEMU's virt machine (booted with a device tree: -M virt,acpi=off).
*/
bool
GICv3InterruptController::_InitGenericIts(phys_addr_t redistributor)
{
	if (gFDT == NULL || (fdt_node_check_compatible(gFDT, 0, "qcom,sc8280xp") != 0
			&& fdt_node_check_compatible(gFDT, 0, "linux,dummy-virt") != 0)) {
		return false;
	}
	int gic = fdt_node_offset_by_compatible(gFDT, -1, "arm,gic-v3");
	if (gic < 0)
		return false;

	phys_addr_t controllers[GICv3ItsGeneric::kMaxControllers];
	uint32 count = 0;
	int node;
	fdt_for_each_subnode(node, gFDT, gic) {
		if (fdt_node_check_compatible(gFDT, node, "arm,gic-v3-its") != 0
			|| count == GICv3ItsGeneric::kMaxControllers) {
			continue;
		}
		const char* status = (const char*)fdt_getprop(gFDT, node, "status", NULL);
		if (status != NULL && strcmp(status, "okay") != 0 && strcmp(status, "ok") != 0)
			continue;
		int length;
		const uint32* reg = (const uint32*)fdt_getprop(gFDT, node, "reg", &length);
		if (reg == NULL || length < 8)
			continue;
		// the GIC node has two address cells, as everywhere it carries an ITS
		controllers[count++] = ((uint64)fdt32_to_cpu(reg[0]) << 32)
			| fdt32_to_cpu(reg[1]);
	}
	if (count == 0)
		return false;

	GICv3ItsGeneric* its = new(std::nothrow) GICv3ItsGeneric;
	if (its == nullptr)
		return false;
	status_t status = its->Init(fGicrBase, redistributor, fGicrStride, fNumCpus,
		controllers, count);
	if (status != B_OK) {
		dprintf("GICv3 ITS: generic set-up failed: %" B_PRId32 "\n", status);
		return false;
	}
	fIts = its;
	msi_set_interface(fIts);
	return true;
}


void
GICv3InterruptController::_InitMbi(phys_addr_t distributor, phys_addr_t redistributor)
{
	void* settings = load_driver_settings("gicv3_mbi");
	if (settings == nullptr)
		return;
	const char* profile = get_driver_parameter(settings, "firmware_profile", "", "");
	bool allowed = strcmp(profile, "rock5-itx-edk2-v1.1-dt-mbi") == 0
		&& distributor == Gicv3Mbi::kDistributor
		&& redistributor == Gicv3Mbi::kRedistributor
		&& Gicv3Mbi::FirmwareMatches(gFDT) && !msi_supported();
	fMbiTrace = get_driver_boolean_parameter(settings, "trace", false, false);
	unload_driver_settings(settings);
	if (!allowed) {
		dprintf("GICv3 MBI: firmware profile rejected\n");
		return;
	}
	static_assert(Gicv3Mbi::kFirstVector % 16 == 0 && Gicv3Mbi::kVectorCount == 16,
		"MBI pool must cover exactly one aligned ICFGR word");
	for (uint32 vector = Gicv3Mbi::kFirstVector;
		vector < Gicv3Mbi::kFirstVector + Gicv3Mbi::kVectorCount; vector++) {
		uint32 priority = (GICD_IPRIORITYR(vector / 4) >> ((vector % 4) * 8)) & 0xff;
		uint32 mask = 1u << (vector % 32);
		if (!Gicv3Mbi::RegistersMatch(GICD_TYPER, GICD_PIDR2, GICD_CTLR,
			GICD_IGROUPR(vector / 32), priority, GICD_ISENABLER(vector / 32),
			GICD_ISPENDR(vector / 32), GICD_ISACTIVER(vector / 32), mask)
			|| (GICD_IGRPMODR(vector / 32) & mask) != 0) {
			dprintf("GICv3 MBI: controller state rejected at vector %" B_PRIu32 "\n", vector);
			return;
		}
	}
	uint32 oldConfig = GICD_ICFGR(Gicv3Mbi::kFirstVector / 16);
	GICD_ICFGR(Gicv3Mbi::kFirstVector / 16) = oldConfig | 0xaaaaaaaa;
	memory_full_barrier();
	if (GICD_ICFGR(Gicv3Mbi::kFirstVector / 16) != (oldConfig | 0xaaaaaaaa)) {
		GICD_ICFGR(Gicv3Mbi::kFirstVector / 16) = oldConfig;
		memory_full_barrier();
		dprintf("GICv3 MBI: edge configuration rejected\n");
		return;
	}
	// The GIC's existing reservation owns these hardware vector IDs for the
	// kernel lifetime. The local pool grants exclusive MSI leases within it.
	// Leave the established non-secure grouping and priority. They are
	// routed like any other SPI, from CPU 0 to where their handlers go.
	fMbiEnabled = true;
	msi_set_interface(this);
	dprintf("GICv3 MBI: enabled vectors 464..479, address %#" B_PRIx64 ", CPU 0\n",
		Gicv3Mbi::kAlias + 0x40);
}


status_t
GICv3InterruptController::AllocateVectors(uint32 count, uint32& startVector,
	uint64& address, uint32& data)
{
	if (!fMbiEnabled)
		return B_NOT_SUPPORTED;
	if (count == 0 || count > Gicv3Mbi::kVectorCount)
		return B_BAD_VALUE;
	InterruptsSpinLocker locker(fMbiLock);
	int offset = fMbiVectors.Find(count);
	if (offset < 0)
		return B_NO_MEMORY;
	uint32 vector = Gicv3Mbi::kFirstVector + offset;
	uint32 mask = ((1u << count) - 1) << (vector % 32);
	uint32 busy = GICD_ISENABLER(vector / 32) | GICD_ISPENDR(vector / 32)
		| GICD_ISACTIVER(vector / 32);
	memory_full_barrier();
	if ((busy & mask) != 0)
		return B_BUSY;
	if (!fMbiVectors.Claim(offset, count))
		return B_ERROR;
	startVector = vector;
	address = Gicv3Mbi::kAlias + 0x40;
	data = vector;
	dprintf("GICv3 MBI: allocated count=%" B_PRIu32 " vector=%" B_PRIu32
		" address=%#" B_PRIx64 " data=%" B_PRIu32 "\n", count, vector, address, data);
	return B_OK;
}


void
GICv3InterruptController::FreeVectors(uint32 count, uint32 startVector)
{
	InterruptsSpinLocker locker(fMbiLock);
	uint32 offset = startVector - Gicv3Mbi::kFirstVector;
	if (!fMbiEnabled || !fMbiVectors.Contains(offset, count)) {
		dprintf("GICv3 MBI: invalid free count=%" B_PRIu32 " vector=%" B_PRIu32 "\n",
			count, startVector);
		return;
	}
	// The caller must first disable the PCI message source and remove its
	// interrupt handlers. Quarantine a live lease instead of reusing its IDs.
	uint32 mask = ((1u << count) - 1) << (startVector % 32);
	uint32 busy = GICD_ISENABLER(startVector / 32) | GICD_ISACTIVER(startVector / 32);
	memory_full_barrier();
	if ((busy & mask) != 0) {
		dprintf("GICv3 MBI: retaining live vector %" B_PRIu32 "\n", startVector);
		return;
	}
	GICD_ICPENDR(startVector / 32) = mask;
	memory_full_barrier();
	if ((GICD_ISPENDR(startVector / 32) & mask) != 0) {
		dprintf("GICv3 MBI: retaining pending vector %" B_PRIu32 "\n", startVector);
		return;
	}
	fMbiVectors.Release(offset, count);
	dprintf("GICv3 MBI: freed count=%" B_PRIu32 " vector=%" B_PRIu32 "\n", count, startVector);
}


bool
GICv3InterruptController::_WaitForMask(volatile uint32_t* reg, uint32_t mask, uint32_t expect)
{
	int count = 1000000;
	while ((*reg & mask) != expect) {
		count -= 1;
		if (!count) {
			dprintf("arm_gicv3: wait timeout reg:0x%p, val:0x%x, mask:0x%x\n", reg, *reg, mask);
			return false;
		}
	}
	return true;
}


void
GICv3InterruptController::_SetEnable(uint vector, bool enable)
{
	auto mask = static_cast<uint32_t>(1ULL << (vector % 32));
	if (vector < 32) {
		const int32 cpu_id = fGicrIndex[smp_get_current_cpu()];
		if (enable)
			GICR_ISENABLER0(cpu_id) = mask;
		else
			GICR_ICENABLER0(cpu_id) = mask;
		// Fuchsia was wrongly masking GICD_CTLR_RWP instead of GICR_CTLR_RWP here
		_WaitForMask(&GICR_CTLR(cpu_id), GICR_CTLR_RWP, 0);
	} else {
		// AssignToCpu() masks an enabled SPI while it moves it
		InterruptsSpinLocker locker(fRoutingLock);
		if (enable)
			GICD_ISENABLER(vector / 32) = mask;
		else
			GICD_ICENABLER(vector / 32) = mask;
		_WaitForMask(&GICD_CTLR, GICD_CTLR_RWP, 0);
	}
}


/*!	Routes a shared interrupt to \a cpu: an SPI by its GICD_IROUTER (the
	CPU's affinity, Interrupt_Routing_Mode 0: that CPU only), an LPI by
	moving it to that CPU's ITS collection. As Linux does, an enabled SPI is
	masked while its route changes, so that it is not delivered half-way.
	Returns the CPU the interrupt goes to.
*/
int32
GICv3InterruptController::AssignToCpu(int32 irq, int32 cpu)
{
	if (fIts != nullptr && fIts->Contains(irq)) {
		if (!RoutingEnabled())
			return 0;
		return fIts->AssignToCpu(irq, UsableCpu(cpu));
	}
	if (irq < 32 || irq >= fMaxInt)
		return cpu;
	if (!RoutingEnabled())
		return 0;

	cpu = UsableCpu(cpu);
	uint64 affinity = gCPU[cpu].arch.mpidr & CPU_AFF_MASK;
	if (cpu != 0 && affinity == 0) {
		// that CPU has not come up (yet)
		return _RoutedCpu(irq);
	}

	InterruptsSpinLocker locker(fRoutingLock);
	if ((GICD_IROUTER(irq) & CPU_AFF_MASK) == affinity)
		return cpu;
	uint32 mask = 1u << (irq % 32);
	bool enabled = (GICD_ISENABLER(irq / 32) & mask) != 0;
	CountMove(enabled);
	if (enabled) {
		GICD_ICENABLER(irq / 32) = mask;
		_WaitForMask(&GICD_CTLR, GICD_CTLR_RWP, 0);
	}
	GICD_IROUTER(irq) = affinity;
	if (enabled) {
		GICD_ISENABLER(irq / 32) = mask;
		_WaitForMask(&GICD_CTLR, GICD_CTLR_RWP, 0);
	}
	return cpu;
}


/*!	The CPU an SPI's GICD_IROUTER names, 0 when it is none of ours. */
int32
GICv3InterruptController::_RoutedCpu(int32 irq)
{
	uint64 route = GICD_IROUTER(irq);
	for (int32 i = 0; i < smp_get_num_cpus(); i++) {
		if ((gCPU[i].arch.mpidr & CPU_AFF_MASK) == (route & CPU_AFF_MASK))
			return i;
	}
	return 0;
}


void
GICv3InterruptController::DumpRouting()
{
	DumpDeviceInterrupts();
	for (int32 irq = 32; irq < fMaxInt; irq++) {
		if ((GICD_ISENABLER(irq / 32) & (1u << (irq % 32))) == 0)
			continue;
		kprintf("SPI %4" B_PRId32 ": IROUTER %#" B_PRIx64 " -> cpu%" B_PRId32 "\n",
			irq, (uint64)GICD_IROUTER(irq), _RoutedCpu(irq));
	}
	if (fIts != nullptr)
		fIts->DumpRouting();
}


// Redistributors for each PE need to be woken up before they will
// distribute interrupts.
// https://developer.arm.com/documentation/198123/0302/Configuring-the-Arm-GIC
void
GICv3InterruptController::_RedistributorSleep(bool sleep)
{
	int32 cpu_id = fGicrIndex[smp_get_current_cpu()];
	ASSERT(!are_interrupts_enabled());

	// GICR_WAKER could be RW or RAZ/WI.  When GICD_CTLR.DS is 1, GICR_WAKER is
	// RW.  However, when GICD_CTLR.DS is 0, GICR_WAKER could be RW or RAZ/WI
	// depending on whether the access is Secure/Non-secure and FEAT_RME.
	//
	// Instead of checking those things we're going to take a shortcut.  In the
	// case we're writing a 1 to WAKER_PROCESSOR_SLEEP we'll read back GICR_WAKER
	// to determine if it's RW or RAZ/WI.  If the former, we'll
	// gic_wait_for_mask.  If the latter, we'll bail out.
	uint waker = GICR_WAKER(cpu_id);
	if (sleep)
		waker |= WAKER_PROCESSOR_SLEEP;
	else
		waker &= ~WAKER_PROCESSOR_SLEEP;
	GICR_WAKER(cpu_id) = waker;
	if (sleep) {
		const uint read_back = GICR_WAKER(cpu_id);
		if ((read_back & WAKER_PROCESSOR_SLEEP) == 0) {
			// Our write didn't take.  Must be RAZ/WI.  Don't bother waiting.
			return;
		}
	}

	uint64_t val = sleep ? WAKER_CHILDREN_ASLEEP : 0;
	_WaitForMask(&GICR_WAKER(cpu_id), WAKER_CHILDREN_ASLEEP, val);
}


status_t
GICv3InterruptController::PerCpuInit()
{
	// Find this CPU's redistributor: GICR_TYPER[63:32] holds its affinity.
	// Fall back to the CPU number if none matches.
	const int32 cpu = smp_get_current_cpu();
	const uint64 mpidr = READ_SPECIALREG(mpidr_el1);
	const uint64 affinity = CPU_AFF3(mpidr) << 24 | CPU_AFF2(mpidr) << 16
		| CPU_AFF1(mpidr) << 8 | CPU_AFF0(mpidr);
	int32 index = -1;
	for (uint32 i = 0; i < fNumCpus; i++) {
		const uint64 typer = GICR_TYPER(i);
		if ((typer >> 32) == affinity) {
			index = i;
			break;
		}
		if ((typer & GICR_TYPER_LAST) != 0)
			break;
	}
	if (index < 0) {
		dprintf("GICv3: no redistributor for cpu %" B_PRId32 " affinity %#" B_PRIx64
			", using frame %" B_PRId32 "\n", cpu, affinity, cpu);
		index = cpu;
	}
	fGicrIndex[cpu] = index;
	const int32 cpu_id = fGicrIndex[cpu];

	// wake up the redistributor
	_RedistributorSleep(false);

	// redistributor config: configure sgi/ppi as non-secure group 1.
	GICR_IGROUPR0(cpu_id) = ~0;
	GICR_IGRPMOD0(cpu_id) = 0;
	_WaitForMask(&GICR_CTLR(cpu_id), GICR_CTLR_RWP, 0);

	// redistributor config: clear and mask sgi/ppi.
	GICR_ICENABLER0(cpu_id) = 0xffffffff;
	GICR_ICPENDR0(cpu_id) = ~0;
	_WaitForMask(&GICR_CTLR(cpu_id), GICR_CTLR_RWP, 0);

	// The first ITS profile enables LPIs only on CPU 0 after this initial call.

	// enable system register interface
	uint32_t sre = gic_read_sre();
	if (!(sre & 0x1)) {
		gic_write_sre(sre | 0x1);
		sre = gic_read_sre();
		ASSERT(sre & 0x1);
	}

	// set priority threshold to max.
	gic_write_pmr(0xff);

	// enable group 1 interrupts.
	gic_write_igrpen(1);

	// known priority for the 32 banked SGIs/PPIs
	for (uint32 n = 0; n < 8; n++)
		GICR_IPRIORITYR(cpu_id, n) = 0x80808080;

	GICR_ICFGR1(cpu_id) = 0; // PPIs level-sensitive

	EnableInterrupt(ICI_IRQ);

	return B_OK;
}


// Extract AFF3, AFF2, and AFF1 field out of a mpidr and format according to the ICC_SGI1R
// register.
constexpr uint64_t
mpidr_aff_mask_to_sgir_mask(uint64_t mpidr)
{
	return static_cast<uint64>(CPU_AFF3(mpidr)) << 48 | static_cast<uint64>(CPU_AFF2(mpidr)) << 32
		| static_cast<uint64>(CPU_AFF1(mpidr)) << 16;
}


// Send a pending IPI for the AFF3-1 cluster we've been accumulating a mask for.
static void
send_sgi_for_cluster(unsigned int irq, uint64_t aff321, uint64_t aff0_mask)
{
	if (aff0_mask) {
		ASSERT((aff0_mask & 0xffff) == aff0_mask);
		const uint64_t sgi1r
			= ((irq & 0xf) << 24) | mpidr_aff_mask_to_sgir_mask(aff321) | aff0_mask;
		gic_write_sgi1r(sgi1r);
	}
}


void
GICv3InterruptController::SendMulticastIci(CPUSet& cpu_mask)
{
	memory_write_barrier();

	uint64_t curr_aff321 = 0; // Current AFF3-1 we're dealing with.
	uint64_t aff0_mask = 0; // 16 bit mask of the AFF0 we're accumulating.

	for (uint32_t cpu = 0; cpu < fNumCpus; cpu++) {
		if (!cpu_mask.GetBit(static_cast<int32_t>(cpu)))
			continue;

		const uint64 mpidr = gCPU[cpu].arch.mpidr;
		const uint64 aff321 = mpidr & (CPU_AFF3_MASK | CPU_AFF2_MASK | CPU_AFF1_MASK);
		const uint64 aff0 = CPU_AFF0(mpidr);

		// Without the RS field set, we can only deal with the first
		// 16 cpus within a single cluster.
		ASSERT(aff0 < 16);

		if (aff321 != curr_aff321) {
			// AFF3-1 has changed, see if we need to fire a pending IPI
			send_sgi_for_cluster(ICI_IRQ, curr_aff321, aff0_mask);
			curr_aff321 = aff321;
			aff0_mask = 0;
		}

		// Accumulate.
		aff0_mask |= 1u << aff0;
	}

	// Fire any leftover accumulated mask.
	send_sgi_for_cluster(ICI_IRQ, curr_aff321, aff0_mask);
}


void
GICv3InterruptController::SendUnicastIci(int32 target_cpu)
{
	memory_write_barrier();

	const uint64 mpidr = gCPU[target_cpu].arch.mpidr;
	const uint64 aff321 = mpidr & (CPU_AFF3_MASK | CPU_AFF2_MASK | CPU_AFF1_MASK);
	const uint64 aff0 = CPU_AFF0(mpidr);
	ASSERT(aff0 < 16);

	send_sgi_for_cluster(ICI_IRQ, aff321, 1u << aff0);
}


void
GICv3InterruptController::SendBroadcastIci()
{
	memory_write_barrier();
	gic_write_sgi1r(ICC_SGI1R_IRM | (static_cast<uint64_t>(ICI_IRQ & 0xf) << 24));
}


void
GICv3InterruptController::EnableInterrupt(int32_t vector)
{
	TRACE("enable vector %u\n", vector);
	if (fIts != nullptr && fIts->Contains(vector)) {
		fIts->SetEnabled(vector, true);
		return;
	}

	if (vector < 0 || vector >= fMaxInt)
		return;

	_SetEnable(vector, true);
}


void
GICv3InterruptController::DisableInterrupt(int32_t vector)
{
	TRACE("disable vector %u\n", vector);
	if (fIts != nullptr && fIts->Contains(vector)) {
		fIts->SetEnabled(vector, false);
		return;
	}

	if (vector < 0 || vector >= fMaxInt)
		return;

	_SetEnable(vector, false);
}


void
GICv3InterruptController::HandleInterrupt()
{
	// get the current vector
	uint32_t iar = gic_read_iar();
	int32_t irq = static_cast<int32_t>(iar & 0xffffff);

	TRACE("iar %#x, irq %u\n", iar, irq);

	if (irq >= 1020 && irq <= 1023) {
		if (irq == 1023)
			TRACE("gicv3: no pending interrupt\n");
		else
			dprintf("gicv3: spurious interrupt (%d)\n", irq);

		return;
	}
	bool lpi = fIts != nullptr && fIts->Contains(irq);
	if (irq >= fMaxInt && !lpi) {
		static int32 unexpected = 0;
		if (atomic_add(&unexpected, 1) < 8)
			dprintf("GICv3: unexpected INTID %" B_PRId32 "\n", irq);
		gic_write_eoir(irq);
		return;
	}

	TRACE("gicv3: iar %#" B_PRIx32 " cpu %" B_PRId32 " thread %p irq %" B_PRIu32 "\n", iar,
		smp_get_current_cpu(), thread_get_current_thread(), irq);

	// deliver the interrupt
	if (irq == ICI_IRQ)
		smp_intercpu_interrupt_handler(smp_get_current_cpu());
	else {
		bool mbi = fMbiEnabled && irq >= int32(Gicv3Mbi::kFirstVector)
			&& irq < int32(Gicv3Mbi::kFirstVector + Gicv3Mbi::kVectorCount);
		if (mbi && fMbiTrace) {
			uint32 count = uint32(atomic_add(&fMbiInterrupts[irq - Gicv3Mbi::kFirstVector], 1)) + 1;
			if (count != 0 && (count <= 8 || (count & (count - 1)) == 0)) {
				dprintf("GICv3 MBI: received vector=%" B_PRId32 " count=%" B_PRIu32
					" cpu=%" B_PRId32 "\n", irq, count, smp_get_current_cpu());
			}
		}
		if (lpi)
			fIts->TraceInterrupt(irq);
		if (irq >= 32)
			CountDeviceInterrupt();
		io_interrupt_handler(irq, (mbi || lpi) ? B_EDGE_TRIGGERED : B_LEVEL_TRIGGERED);
	}

	gic_write_eoir(irq);

	TRACE("cpu %u exit\n", smp_get_current_cpu());
}
