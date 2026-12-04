/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The register layout and the way events, masks and the FIQ sources behave
 * follow m1n1 (src/aic.c, src/aic_regs.h, src/cpu_regs.h) and OpenBSD's
 * aplintc(4), both written from observation of the hardware.
 */


#include "arch_int_apple_aic.h"

// arch_s2idle.cpp: which interrupts wake the sleeping machine
void arm64_s2idle_note_interrupt(int32 vector);

#include <arch_cpu.h>
#include <arch/arm64/arm_registers.h>
#include <cpu.h>
#include <debug.h>
#include <interrupts.h>
#include <smp.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include "arch_timer.h"


// AIC registers
#define AIC_INFO				0x0004
#define  AIC_INFO_INPUTS(value)	((value) & 0xffff)
#define AIC_WHOAMI				0x2000
#define AIC_EVENT				0x2004
#define  AIC_EVENT_TYPE(value)	(((value) >> 16) & 0xff)
#define  AIC_EVENT_NUMBER(value) ((value) & 0xffff)
#define  AIC_EVENT_TYPE_NONE	0
#define  AIC_EVENT_TYPE_INPUT	1
#define  AIC_EVENT_TYPE_IPI		4
#define AIC_IPI_ACK				0x200c
#define AIC_IPI_MASK_SET		0x2024
#define  AIC_IPI_OTHER			(1u << 0)
#define  AIC_IPI_SELF			(1u << 31)
#define AIC_TARGET_CPU(input)	(0x3000 + (input) * 4)
#define AIC_SW_CLR(input)		(0x4080 + ((input) / 32) * 4)
#define AIC_MASK_SET(input)		(0x4100 + ((input) / 32) * 4)
#define AIC_MASK_CLR(input)		(0x4180 + ((input) / 32) * 4)
#define AIC_BIT(input)			(1u << ((input) % 32))

// arch_cpu_counters_apple.cpp: this CPU's counter overflow interrupt
bool arm64_apple_cpu_counters_fiq();

// Apple's own system registers
// "fast" inter-processor interrupts, delivered as FIQ
#define APL_IPI_RR_LOCAL_EL1	s3_5_c15_c0_0	// to a CPU of this cluster
#define APL_IPI_RR_GLOBAL_EL1	s3_5_c15_c0_1	// to a CPU of any cluster
#define  APL_IPI_RR_CLUSTER_SHIFT 16
#define APL_IPI_SR_EL1			s3_5_c15_c1_1
#define  APL_IPI_SR_PENDING		(1 << 0)
// which guest timers raise FIQ at EL2
#define APL_VM_TMR_FIQ_ENA_EL2	s3_5_c15_c1_3
// performance counters: how their overflow is signalled
#define APL_PMCR0_EL1			s3_1_c15_c0_0
#define  APL_PMCR0_IMODE_MASK	(7 << 8)
#define  APL_PMCR0_IACT			(1 << 11)
#define APL_UPMCR0_EL1			s3_7_c15_c0_4
#define  APL_UPMCR0_IMODE_MASK	(7 << 16)
#define APL_UPMSR_EL1			s3_7_c15_c6_4
#define  APL_UPMSR_IACT			(1 << 0)

#define TIMER_ENABLE			(1 << 0)
#define TIMER_IMASK				(1 << 1)
#define TIMER_ISTATUS			(1 << 2)

// first vector of the AIC's inputs, see the class description
#define AIC_FIRST_VECTOR		32

// events to take per IRQ exception before returning to let FIQs in
#define AIC_MAX_EVENTS_PER_IRQ	16


static inline bool
running_at_el2()
{
	return (READ_SPECIALREG(CurrentEL) >> 2) == 2;
}


AppleAICInterruptController::AppleAICInterruptController(
	phys_addr_t registers, size_t size)
	:
	InterruptController(),
	fRegisters(NULL),
	fInputCount(0),
	fSpuriousFiqs(0)
{
	B_INITIALIZE_SPINLOCK(&fLock);
	memset(fEnabled, 0, sizeof(fEnabled));
	memset(fAicCpu, 0, sizeof(fAicCpu));
	memset(fCpuKnown, 0, sizeof(fCpuKnown));

	if (size < 0x8000)
		size = 0x8000;
	area_id area = vm_map_physical_memory(B_SYSTEM_TEAM, "intc-apple-aic",
		(void**)&fRegisters, B_ANY_KERNEL_ADDRESS, size,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, registers, false);
	if (area < 0)
		panic("could not map the AIC at %#" B_PRIxPHYSADDR, registers);

	fInputCount = AIC_INFO_INPUTS(_Read(AIC_INFO));
	if (fInputCount > kMaxInputs)
		fInputCount = kMaxInputs;
	dprintf("Apple AIC at %#" B_PRIxPHYSADDR ": %" B_PRIu32 " inputs\n",
		registers, fInputCount);

	// the timers and the inter-processor interrupts are per CPU
	reserve_io_interrupt_vectors(AIC_FIRST_VECTOR, 0,
		INTERRUPT_TYPE_LOCAL_IRQ);
	reserve_io_interrupt_vectors(fInputCount, AIC_FIRST_VECTOR,
		INTERRUPT_TYPE_IRQ);
	LoadRoutingSetting();

	// Everything masked, nothing pending by software, and all of it sent to
	// this CPU (the boot CPU) until someone routes it elsewhere.
	uint32 self = _Read(AIC_WHOAMI);
	for (uint32 input = 0; input < fInputCount; input += 32) {
		_Write(AIC_MASK_SET(input), 0xffffffff);
		_Write(AIC_SW_CLR(input), 0xffffffff);
	}
	for (uint32 input = 0; input < fInputCount; input++)
		_Write(AIC_TARGET_CPU(input), 1u << self);

	// PerCpuInit() is not called separately for the boot CPU
	PerCpuInit();
}


/*!	Runs on each CPU. Quiets every per-CPU interrupt source the firmware may
	have left armed: an FIQ nobody looks after would never go away.
*/
status_t
AppleAICInterruptController::PerCpuInit()
{
	int32 cpu = smp_get_current_cpu();
	fAicCpu[cpu] = _Read(AIC_WHOAMI);
	fCpuKnown[cpu] = true;

	// The AIC's own inter-processor interrupts stay unused, the system
	// register kind is used.
	_Write(AIC_IPI_MASK_SET, AIC_IPI_SELF | AIC_IPI_OTHER);
	_Write(AIC_IPI_ACK, AIC_IPI_SELF | AIC_IPI_OTHER);
	WRITE_SPECIALREG(APL_IPI_SR_EL1, APL_IPI_SR_PENDING);

	// The timers the kernel does not use. arch_timer.cpp owns the other one:
	// at EL2 (with VHE) these names are the hypervisor timers.
	if (running_at_el2()) {
		WRITE_SPECIALREG(CNTV_CTL_EL0, TIMER_IMASK);
		// the timers of a guest, of which there is none
		WRITE_SPECIALREG(APL_VM_TMR_FIQ_ENA_EL2, 0);
	} else
		WRITE_SPECIALREG(CNTP_CTL_EL0, TIMER_IMASK);

	// performance counter overflows
	uint64 value = READ_SPECIALREG(APL_PMCR0_EL1);
	value &= ~(uint64)(APL_PMCR0_IMODE_MASK | APL_PMCR0_IACT);
	WRITE_SPECIALREG(APL_PMCR0_EL1, value);
	value = READ_SPECIALREG(APL_UPMCR0_EL1);
	value &= ~(uint64)APL_UPMCR0_IMODE_MASK;
	WRITE_SPECIALREG(APL_UPMCR0_EL1, value);

	asm volatile("isb" ::: "memory");
	return B_OK;
}


bool
AppleAICInterruptController::_IsEnabled(uint32 input) const
{
	return (fEnabled[input / 32] & AIC_BIT(input)) != 0;
}


void
AppleAICInterruptController::EnableInterrupt(int32 irq)
{
	if (irq < AIC_FIRST_VECTOR)
		return;
			// a local source: enabled where it is generated
	uint32 input = irq - AIC_FIRST_VECTOR;
	if (input >= fInputCount)
		return;

	InterruptsSpinLocker locker(fLock);
	fEnabled[input / 32] |= AIC_BIT(input);
	_Write(AIC_MASK_CLR(input), AIC_BIT(input));
}


void
AppleAICInterruptController::DisableInterrupt(int32 irq)
{
	if (irq < AIC_FIRST_VECTOR)
		return;
	uint32 input = irq - AIC_FIRST_VECTOR;
	if (input >= fInputCount)
		return;

	InterruptsSpinLocker locker(fLock);
	fEnabled[input / 32] &= ~AIC_BIT(input);
	_Write(AIC_MASK_SET(input), AIC_BIT(input));
}


/*!	IRQ: a device interrupt. Reading the event register hands out the highest
	pending input and masks it; it is unmasked again after its handlers ran,
	unless one of them disabled it.
*/
void
AppleAICInterruptController::HandleInterrupt()
{
	for (int32 i = 0; i < AIC_MAX_EVENTS_PER_IRQ; i++) {
		uint32 event = _Read(AIC_EVENT);
		uint32 type = AIC_EVENT_TYPE(event);
		if (type == AIC_EVENT_TYPE_NONE)
			return;

		if (type == AIC_EVENT_TYPE_IPI) {
			// not used, and masked: acknowledge it and leave it masked
			_Write(AIC_IPI_ACK, AIC_IPI_SELF | AIC_IPI_OTHER);
			continue;
		}
		if (type != AIC_EVENT_TYPE_INPUT) {
			dprintf("AIC: unexpected event %#" B_PRIx32 "\n", event);
			continue;
		}

		uint32 input = AIC_EVENT_NUMBER(event);
		if (input >= fInputCount)
			continue;

		CountDeviceInterrupt();
		arm64_s2idle_note_interrupt(AIC_FIRST_VECTOR + input);
		io_interrupt_handler(AIC_FIRST_VECTOR + input, B_LEVEL_TRIGGERED);

		SpinLocker locker(fLock);
		if (_IsEnabled(input))
			_Write(AIC_MASK_CLR(input), AIC_BIT(input));
	}
}


/*!	FIQ: one of the per-CPU sources. They share the one line and there is no
	register that names the one that fired, so each is asked in turn.
	Always returns true: an FIQ is expected on this controller.
*/
bool
AppleAICInterruptController::HandleFiq()
{
	bool handled = false;

	if ((READ_SPECIALREG(APL_IPI_SR_EL1) & APL_IPI_SR_PENDING) != 0) {
		WRITE_SPECIALREG(APL_IPI_SR_EL1, APL_IPI_SR_PENDING);
		asm volatile("isb" ::: "memory");
		smp_intercpu_interrupt_handler(smp_get_current_cpu());
		handled = true;
	}

	if (arm64_timer_interrupt_pending()) {
		io_interrupt_handler(arm64_timer_irq(), B_LEVEL_TRIGGERED);
		handled = true;
	}

	// the performance counters' overflow, for the profiler
	if (arm64_apple_cpu_counters_fiq())
		handled = true;

	if (handled)
		return true;

	// Something that should have been off since PerCpuInit(), or that
	// nothing asked for. Turn it off (again) rather than take it forever.
	uint64 value = READ_SPECIALREG(APL_PMCR0_EL1);
	if ((value & APL_PMCR0_IACT) != 0) {
		value &= ~(uint64)(APL_PMCR0_IMODE_MASK | APL_PMCR0_IACT);
		WRITE_SPECIALREG(APL_PMCR0_EL1, value);
		handled = true;
	}
	if ((READ_SPECIALREG(APL_UPMSR_EL1) & APL_UPMSR_IACT) != 0) {
		value = READ_SPECIALREG(APL_UPMCR0_EL1);
		value &= ~(uint64)APL_UPMCR0_IMODE_MASK;
		WRITE_SPECIALREG(APL_UPMCR0_EL1, value);
		handled = true;
	}
	uint64 otherTimer = running_at_el2()
		? READ_SPECIALREG(CNTV_CTL_EL0) : READ_SPECIALREG(CNTP_CTL_EL0);
	if ((otherTimer & (TIMER_ENABLE | TIMER_IMASK | TIMER_ISTATUS))
			== (TIMER_ENABLE | TIMER_ISTATUS)) {
		if (running_at_el2())
			WRITE_SPECIALREG(CNTV_CTL_EL0, TIMER_IMASK);
		else
			WRITE_SPECIALREG(CNTP_CTL_EL0, TIMER_IMASK);
		handled = true;
	}
	asm volatile("isb" ::: "memory");

	// Nothing asked for it. That happens: a timer that fired and was then
	// reprogrammed with interrupts off no longer asks by the time the FIQ is
	// taken, most of all under m1n1's hypervisor, which latches the FIQ.
	// (A source that is unknown here would fire again at once, forever; the
	// counter in "irq_routes" shows that.)
	int64 count = atomic_add64(&fSpuriousFiqs, 1);
	if (handled || count < 2) {
		dprintf("AIC: FIQ from %s source on CPU %" B_PRId32 "%s\n",
			handled ? "a disabled" : "no known", smp_get_current_cpu(),
			handled ? "" : " (the next ones are only counted)");
	}
	return true;
}


void
AppleAICInterruptController::SendUnicastIci(int32 targetCPU)
{
	uint64 target = gCPU[targetCPU].arch.mpidr;
	uint64 self = READ_SPECIALREG(MPIDR_EL1);

	// The message in the target's mailbox has to be visible before the
	// interrupt is: the write to a system register is no memory access, and
	// nothing else orders it after the stores before it. Without this the
	// target could take the interrupt, find its mailbox empty and go back
	// to sleep, while a sender of a synchronous message waits for it for
	// ever with interrupts off (the GIC's path has the same barrier).
	asm volatile("dsb ishst" ::: "memory");

	// affinity level 1 is the cluster, level 0 the CPU in it
	if (CPU_AFF1(target) == CPU_AFF1(self)) {
		WRITE_SPECIALREG(APL_IPI_RR_LOCAL_EL1, (uint64)CPU_AFF0(target));
	} else {
		WRITE_SPECIALREG(APL_IPI_RR_GLOBAL_EL1, (uint64)CPU_AFF0(target)
			| ((uint64)CPU_AFF1(target) << APL_IPI_RR_CLUSTER_SHIFT));
	}
	asm volatile("isb" ::: "memory");
}


void
AppleAICInterruptController::SendMulticastIci(CPUSet& cpuSet)
{
	int32 count = smp_get_num_cpus();
	for (int32 i = 0; i < count; i++) {
		if (cpuSet.GetBit(i))
			SendUnicastIci(i);
	}
}


void
AppleAICInterruptController::SendBroadcastIci()
{
	int32 self = smp_get_current_cpu();
	int32 count = smp_get_num_cpus();
	for (int32 i = 0; i < count; i++) {
		if (i != self)
			SendUnicastIci(i);
	}
}


/*!	Routes the input behind \a irq to \a cpu. The AIC takes a set of CPUs per
	input and gives the event to the first one that asks; one CPU is set, so
	that an interrupt has a home.
*/
int32
AppleAICInterruptController::AssignToCpu(int32 irq, int32 cpu)
{
	if (irq < AIC_FIRST_VECTOR)
		return cpu;
	uint32 input = irq - AIC_FIRST_VECTOR;
	if (input >= fInputCount)
		return cpu;
	if (!RoutingEnabled())
		return 0;

	cpu = UsableCpu(cpu);
	if (cpu >= SMP_MAX_CPUS || !fCpuKnown[cpu]) {
		// that CPU has not come up (yet): leave the interrupt where it is
		uint32 current = _Read(AIC_TARGET_CPU(input));
		for (int32 i = 0; i < smp_get_num_cpus(); i++) {
			if (fCpuKnown[i] && (current & (1u << fAicCpu[i])) != 0)
				return i;
		}
		return 0;
	}

	InterruptsSpinLocker locker(fLock);
	uint32 target = 1u << fAicCpu[cpu];
	if (_Read(AIC_TARGET_CPU(input)) != target) {
		_Write(AIC_TARGET_CPU(input), target);
		CountMove(_IsEnabled(input));
	}
	return cpu;
}


void
AppleAICInterruptController::DumpRouting()
{
	DumpDeviceInterrupts();
	kprintf("FIQs from no or a disabled source: %" B_PRId64 "\n",
		fSpuriousFiqs);
	for (uint32 input = 0; input < fInputCount; input++) {
		if (!_IsEnabled(input))
			continue;
		uint32 target = _Read(AIC_TARGET_CPU(input));
		kprintf("AIC input %3" B_PRIu32 " (vector %" B_PRIu32 "): target %#"
			B_PRIx32 " ->", input, input + AIC_FIRST_VECTOR, target);
		for (int32 i = 0; i < smp_get_num_cpus(); i++) {
			if (fCpuKnown[i] && (target & (1u << fAicCpu[i])) != 0)
				kprintf(" cpu%" B_PRId32, i);
		}
		kprintf("\n");
	}
}
