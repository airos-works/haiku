/*
 * Copyright 2023, Puck Meerburg, puck@puckipedia.com.
 * Copyright 2013, Paweł Dziepak, pdziepak@quarnos.org.
 * Copyright 2002-2005, Axel Dörfler, axeld@pinc-software.de. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001-2002, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */


#include <boot/kernel_args.h>
#include <vm/vm.h>
#include <cpu.h>
#include <interrupts.h>
#include <smp.h>
#include <smp_priv.h>
#include <thread.h>
#include <timer.h>

#include <arch/atomic.h>
#include <arch/cpu.h>
#include <arch/vm.h>
#include <arch/smp.h>

#include <arch/x86/apic.h>
#include <arch/x86/arch_smp.h>
#include <arch/x86/smp_priv.h>
#include <arch/x86/timer.h>

#include <string.h>
#include <stdio.h>

#include <algorithm>


//#define TRACE_ARCH_SMP
#ifdef TRACE_ARCH_SMP
#	define TRACE(x) dprintf x
#else
#	define TRACE(x) ;
#endif


#define	ICI_TEST_VECTOR	0xfc
#define	ICI_VECTOR		0xfd


static uint32 sCPUAPICIds[SMP_MAX_CPUS];
static uint32 sAPICVersions[SMP_MAX_CPUS];

static bool sMultipleDestinations = false;
	// several logical APIC IDs can be combined to the destination of one command,
	// see x86_init_logical_ici()
static int32 sTestInterrupts[SMP_MAX_CPUS];


static int32
x86_ici_interrupt(void *data)
{
	// genuine inter-cpu interrupt
	int cpu = smp_get_current_cpu();
	TRACE(("inter-cpu interrupt on cpu %d\n", cpu));
	return smp_intercpu_interrupt_handler(cpu);
}


static int32
x86_ici_test_interrupt(void* data)
{
	atomic_add(&sTestInterrupts[smp_get_current_cpu()], 1);
	return B_HANDLED_INTERRUPT;
}


static int32
x86_spurious_interrupt(void *data)
{
	// spurious interrupt
	TRACE(("spurious interrupt on cpu %" B_PRId32 "\n", smp_get_current_cpu()));

	// spurious interrupts must not be acknowledged as it does not expect
	// a end of interrupt - if we still do it we would loose the next best
	// interrupt
	return B_HANDLED_INTERRUPT;
}


static int32
x86_smp_error_interrupt(void *data)
{
	// smp error interrupt
	TRACE(("smp error interrupt on cpu %" B_PRId32 "\n", smp_get_current_cpu()));
	return B_HANDLED_INTERRUPT;
}


uint32
x86_get_cpu_apic_id(int32 cpu)
{
	ASSERT(cpu >= 0 && cpu < SMP_MAX_CPUS);
	return sCPUAPICIds[cpu];
}


status_t
arch_smp_init(kernel_args *args)
{
	TRACE(("%s: entry\n", __func__));

	if (!apic_available()) {
		// if we don't have an apic we can't do smp
		TRACE(("%s: apic not available for smp\n", __func__));
		return B_OK;
	}

	// setup some globals
	memcpy(sCPUAPICIds, args->arch_args.cpu_apic_id, sizeof(args->arch_args.cpu_apic_id));
	memcpy(sAPICVersions, args->arch_args.cpu_apic_version, sizeof(args->arch_args.cpu_apic_version));

	// set up the local apic on the boot cpu
	arch_smp_per_cpu_init(args, 0);

	if (args->num_cpus > 1) {
		// I/O interrupts start at ARCH_INTERRUPT_BASE, so all interrupts are shifted
		reserve_io_interrupt_vectors(4, ICI_TEST_VECTOR - ARCH_INTERRUPT_BASE,
			INTERRUPT_TYPE_ICI);
		install_io_interrupt_handler(ICI_TEST_VECTOR - ARCH_INTERRUPT_BASE,
			&x86_ici_test_interrupt, NULL, B_NO_LOCK_VECTOR);
		install_io_interrupt_handler(0xfd - ARCH_INTERRUPT_BASE, &x86_ici_interrupt, NULL, B_NO_LOCK_VECTOR);
		install_io_interrupt_handler(0xfe - ARCH_INTERRUPT_BASE, &x86_smp_error_interrupt, NULL, B_NO_LOCK_VECTOR);
		install_io_interrupt_handler(0xff - ARCH_INTERRUPT_BASE, &x86_spurious_interrupt, NULL, B_NO_LOCK_VECTOR);
	}

	return B_OK;
}


status_t
arch_smp_per_cpu_init(kernel_args *args, int32 cpu)
{
	// set up the local apic on the current cpu
	TRACE(("arch_smp_init_percpu: setting up the apic on cpu %" B_PRId32 "\n",
		cpu));
	apic_per_cpu_init(args, cpu);

	// setup FPU and SSE if supported
	x86_init_fpu();

	return B_OK;
}


/*!	Makes sure that everything written so far (the message, the flag to invoke
	the scheduler) is visible to the CPU that gets the interrupt sent next.
*/
static inline void
ici_barrier()
{
	if (x2apic_available()) {
		// WRMSR on the x2APIC MSRs is neither serializing, nor a load-store
		// operation. A fence for stores does not hold it back: that takes both,
		// memory serialization *and* a load fence.
		memory_full_barrier();
		memory_read_barrier();
	} else
		memory_write_barrier();
}


static inline void
send_ici(uint32 destination, uint32 mode)
{
	while (!apic_interrupt_delivered())
		cpu_pause();
	apic_set_interrupt_command(destination, APIC_DELIVERY_MODE_FIXED
		| APIC_INTR_COMMAND_1_ASSERT | mode);
}


/*!	Sends an interrupt to all CPUs in the set (which does not contain the
	current one), addressing them by their logical APIC IDs. If \a combine is
	\c false, each gets a command of its own.

	In x2APIC mode those consist of the number of a cluster (bits 16 to 31), and
	a bit for each of the up to 16 CPUs in it: one command reaches them all. With
	the older APIC it is a bit for each of 8 CPUs, see x86_init_logical_ici().
*/
static void
send_multicast_ici_logical(const CPUSet& cpuSet, uint32 vector, bool combine)
{
	const uint32 mode = vector | APIC_INTR_COMMAND_1_DEST_MODE_LOGICAL
		| APIC_INTR_COMMAND_1_DEST_FIELD;
	const int32 cpuCount = smp_get_num_cpus();

	uint32 destination = 0;
	for (int32 i = 0; i < cpuCount; i++) {
		if (!cpuSet.GetBit(i))
			continue;

		const uint32 id = gCPU[i].arch.logical_apic_id;
		if (destination != 0
			&& (!combine || (destination >> 16) != (id >> 16))) {
			send_ici(destination, mode);
			destination = 0;
		}
		destination |= id;
	}
	if (destination != 0)
		send_ici(destination, mode);
}


/*!	Whether to interrupt all other CPUs instead of only those in the set: that
	is a single command, while otherwise each CPU takes one, for which this CPU
	waits. The CPUs that are not meant find nothing to do. They lose about as
	much time as this one wins for each target, so there may only be few of them,
	and none that sleeps.
*/
static bool
broadcast_instead(const CPUSet& cpuSet)
{
	const int32 cpuCount = smp_get_num_cpus();
	const int32 currentCPU = smp_get_current_cpu();

	int32 others = 0;
	for (int32 i = 0; i < cpuCount; i++) {
		if (cpuSet.GetBit(i) || i == currentCPU)
			continue;
		if (++others > cpuCount / 8)
			return false;
		// The idle threads are the first ones (thread_init()).
		if (gCPU[i].running_thread_id <= cpuCount)
			return false;
	}
	return true;
}


void
arch_smp_send_multicast_ici(CPUSet& cpuSet)
{
#if KDEBUG
	if (are_interrupts_enabled())
		panic("arch_smp_send_multicast_ici: called with interrupts enabled");
#endif

	ici_barrier();

	if (x2apic_available() || sMultipleDestinations) {
		send_multicast_ici_logical(cpuSet, ICI_VECTOR, sMultipleDestinations);
		return;
	}

	if (broadcast_instead(cpuSet)) {
		send_ici(0, ICI_VECTOR | APIC_INTR_COMMAND_1_DEST_MODE_PHYSICAL
			| APIC_INTR_COMMAND_1_DEST_ALL_BUT_SELF);
		return;
	}

	const int32 cpuCount = smp_get_num_cpus();
	for (int32 i = 0; i < cpuCount; i++) {
		if (cpuSet.GetBit(i)) {
			send_ici(sCPUAPICIds[i], ICI_VECTOR
				| APIC_INTR_COMMAND_1_DEST_MODE_PHYSICAL
				| APIC_INTR_COMMAND_1_DEST_FIELD);
		}
	}
}


void
arch_smp_send_broadcast_ici(void)
{
#if KDEBUG
	if (are_interrupts_enabled())
		panic("arch_smp_send_broadcast_ici: called with interrupts enabled");
#endif

	ici_barrier();

	send_ici(0, ICI_VECTOR | APIC_INTR_COMMAND_1_DEST_MODE_PHYSICAL
		| APIC_INTR_COMMAND_1_DEST_ALL_BUT_SELF);
}


void
arch_smp_send_ici(int32 target_cpu)
{
#if KDEBUG
	if (are_interrupts_enabled())
		panic("arch_smp_send_ici: called with interrupts enabled");
#endif

	ici_barrier();

	send_ici(sCPUAPICIds[target_cpu], ICI_VECTOR
		| APIC_INTR_COMMAND_1_DEST_MODE_PHYSICAL
		| APIC_INTR_COMMAND_1_DEST_FIELD);
}


/*!	Tries whether an interrupt sent to the logical IDs of the CPUs in the set
	arrives at each of them, and nowhere else.
*/
static bool
test_logical_ici(const CPUSet& cpuSet)
{
	const int32 cpuCount = smp_get_num_cpus();
	for (int32 i = 0; i < cpuCount; i++)
		atomic_set(&sTestInterrupts[i], 0);

	cpu_status state = disable_interrupts();
	ici_barrier();
	send_multicast_ici_logical(cpuSet, ICI_TEST_VECTOR, true);
	restore_interrupts(state);

	const bigtime_t end = system_time() + 100000;
	for (int32 i = 0; i < cpuCount; i++) {
		while (cpuSet.GetBit(i) && atomic_get(&sTestInterrupts[i]) == 0) {
			if (system_time() > end)
				return false;
			cpu_pause();
		}
	}

	spin(100);
	for (int32 i = 0; i < cpuCount; i++) {
		if (atomic_get(&sTestInterrupts[i]) != (cpuSet.GetBit(i) ? 1 : 0))
			return false;
	}
	return true;
}


/*!	One command can interrupt a set of CPUs, if they are addressed by their
	logical APIC IDs: with x2APIC those of a cluster (the hardware has given them
	their IDs), with the older APIC all of up to 8 CPUs (apic_per_cpu_init() gave
	each a bit). There are machines known on which logical addressing does not
	work, and a CPU that is left out would hold up the sender forever. So this
	uses it only after it has seen it work, and as before otherwise. Called when
	all CPUs are running and take interrupts.
*/
void
x86_init_logical_ici()
{
	const int32 cpuCount = smp_get_num_cpus();
	if (!apic_available() || cpuCount < 3
		|| (!x2apic_available() && cpuCount > 8)) {
		return;
	}

	for (int32 i = 0; i < cpuCount; i++) {
		// exactly one bit each, with the older APIC the one we have set
		const uint32 id = gCPU[i].arch.logical_apic_id;
		const uint32 bit = x2apic_available() ? id & 0xffff : id;
		if (bit == 0 || (bit & (bit - 1)) != 0
			|| (!x2apic_available() && id != (1u << i))) {
			dprintf("smp: CPU %" B_PRId32 " has logical APIC ID %#" B_PRIx32
				"\n", i, id);
			return;
		}
	}

	Thread* thread = thread_get_current_thread();
	thread_pin_to_current_cpu(thread);
	const int32 currentCPU = smp_get_current_cpu();

	// everyone else, then two sets for each bit of the CPU number: those that
	// have it, and those that do not
	bool works = true;
	for (int32 bit = -1; works && (bit < 0 || (1 << bit) < cpuCount); bit++) {
		for (int32 value = 0; works && value < (bit < 0 ? 1 : 2); value++) {
			CPUSet cpuSet;
			for (int32 i = 0; i < cpuCount; i++) {
				if (i != currentCPU
					&& (bit < 0 || ((i >> bit) & 1) == value)) {
					cpuSet.SetBit(i);
				}
			}
			if (!cpuSet.IsEmpty())
				works = test_logical_ici(cpuSet);
		}
	}
	sMultipleDestinations = works;

	thread_unpin_from_current_cpu(thread);

	dprintf("smp: logical APIC destinations %s\n",
		works ? "work" : "do not work, not using them");
}
