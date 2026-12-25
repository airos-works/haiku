/*
 * Copyright 2002-2008, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */


#include <arch/thread.h>

#include <string.h>

#include <arch_cpu.h>
#include <cpu.h>
#include <kernel.h>
#include <ksignal.h>
#include <interrupts.h>
#include <team.h>
#include <thread.h>
#include <util/AutoLock.h>
#include <util/atomic.h>
#include <vm/vm_types.h>
#include <vm/VMAddressSpace.h>

#include "paging/X86PagingStructures.h"
#include "paging/X86VMTranslationMap.h"
#include "x86_syscalls.h"


// from arch_interrupts.S
extern "C" void x86_return_to_userland(iframe* frame);

// from arch_cpu.cpp
#ifndef __x86_64__
extern void (*gX86SwapFPUFunc)(void *oldState, const void *newState);
#endif


static struct iframe*
find_previous_iframe(Thread* thread, addr_t frame)
{
	// iterate backwards through the stack frames, until we hit an iframe
	while (frame >= thread->kernel_stack_base
		&& frame < thread->kernel_stack_top) {
		addr_t previousFrame = *(addr_t*)frame;
		if ((previousFrame & ~(addr_t)IFRAME_TYPE_MASK) == 0) {
			if (previousFrame == 0)
				return NULL;
			return (struct iframe*)frame;
		}

		frame = previousFrame;
	}

	return NULL;
}


static struct iframe*
get_previous_iframe(struct iframe* frame)
{
	if (frame == NULL)
		return NULL;

	return find_previous_iframe(thread_get_current_thread(), frame->bp);
}


/*!
	Returns the current iframe structure of the running thread.
	This function must only be called in a context where it's actually
	sure that such iframe exists; ie. from syscalls, but usually not
	from standard kernel threads.
*/
static struct iframe*
get_current_iframe(void)
{
	return find_previous_iframe(thread_get_current_thread(),
		x86_get_stack_frame());
}


/*!
	\brief Returns the current thread's topmost (i.e. most recent)
	userland->kernel transition iframe (usually the first one, save for
	interrupts in signal handlers).
	\return The iframe, or \c NULL, if there is no such iframe (e.g. when
			the thread is a kernel thread).
*/
struct iframe*
x86_get_user_iframe(void)
{
	struct iframe* frame = get_current_iframe();

	while (frame != NULL) {
		if (IFRAME_IS_USER(frame))
			return frame;
		frame = get_previous_iframe(frame);
	}

	return NULL;
}


/*!	\brief Like x86_get_user_iframe(), just for the given thread.
	The thread must not be running and the threads spinlock must be held.
*/
struct iframe*
x86_get_thread_user_iframe(Thread *thread)
{
	if (thread->state == B_THREAD_RUNNING)
		return NULL;

	// find the user iframe
	struct iframe* frame = find_previous_iframe(thread,
		thread->arch_info.GetFramePointer());

	while (frame != NULL) {
		if (IFRAME_IS_USER(frame))
			return frame;
		frame = get_previous_iframe(frame);
	}

	return NULL;
}


struct iframe*
x86_get_current_iframe(void)
{
	return get_current_iframe();
}


phys_addr_t
x86_next_page_directory(Thread* from, Thread* to)
{
	VMAddressSpace* toAddressSpace = to->team->address_space;
	if (from->team->address_space == toAddressSpace) {
		// don't change the pgdir, same address space
		return 0;
	}

	if (toAddressSpace == NULL)
		toAddressSpace = VMAddressSpace::Kernel();

	return static_cast<X86VMTranslationMap*>(toAddressSpace->TranslationMap())
		->PagingStructures()->pgdir_phys;
}


/*!	Returns to the userland environment given by \a frame for a thread not
	having been userland before.

	Before returning to userland all potentially necessary kernel exit work is
	done.

	\param thread The current thread.
	\param frame The iframe defining the userland environment. Must point to a
		location somewhere on the caller's stack (e.g. a local variable).
*/
void
x86_initial_return_to_userland(Thread* thread, iframe* frame)
{
	// disable interrupts and set up CPU specifics for this thread
	disable_interrupts();

	get_cpu_struct()->arch.tss.sp0 = thread->kernel_stack_top;
	x86_set_tls_context(thread);
	x86_set_syscall_stack(thread->kernel_stack_top);

	// return to userland
	x86_return_to_userland(frame);
}


//	#pragma mark -


status_t
arch_team_init_team_struct(Team* p, bool kernel)
{
	return B_OK;
}


status_t
arch_thread_init_tls(Thread *thread)
{
	thread->user_local_storage =
		thread->user_stack_base + thread->user_stack_size;
	return B_OK;
}


#ifdef __x86_64__

/*	Lazy TLB. A kernel thread, the idle thread above all, does not use the lower
	half of the address space. So a CPU that switches to one keeps the page
	tables of the program that ran before: when the program goes on, as it does
	after most short waits, the TLB still has its entries, and CR3 has not been
	written twice. (That empties the TLB on CPUs without PCIDs, as AMD's up to
	Zen 2.)

	Meanwhile the CPU is not in the paging structures' active_on_cpus: nobody
	interrupts it to invalidate something it does not use. Instead it compares
	tlb_generation when it comes back, and loads the page tables again if it is
	not the one it had when it loaded them for the last time. That is, also if
	the program itself has unmapped something since then: tlb_generation cannot
	tell whether this CPU has seen the last invalidation.

	Entering the bit in active_on_cpus and reading tlb_generation, in this
	order, against changing tlb_generation and reading active_on_cpus in
	X86VMTranslationMap::Flush(): either we see the change, or the other one
	sees that this CPU has to be interrupted.

	Before X86VMTranslationMap64Bit frees page tables, it makes the CPUs that
	have them loaded without using them leave them: a CPU may read page tables
	ahead at any time. See x86_leave_paging_structures(), for all tables of an
	address space, and x86_leave_lazy_paging_structures(), for some.

	The states are accessed by the CPU itself only, with interrupts disabled.

	A mistake in this would have programs see or change memory that is not
	theirs. So until it has run on enough different processors, it has to be
	switched on: "lazy_tlb true" in the kernel settings.
*/
bool gX86LazyTLBEnabled = false;

struct CACHE_LINE_ALIGN lazy_tlb_state {
	int64	generation;
		// tlb_generation of the active_paging_structures as they were loaded
	bool	lazy;
		// active_paging_structures are loaded, but not used
};

static lazy_tlb_state sLazyTLBStates[SMP_MAX_CPUS];


static inline X86PagingStructures*
kernel_paging_structures()
{
	static X86PagingStructures* sKernelStructures = NULL;
	if (sKernelStructures == NULL) {
		sKernelStructures = static_cast<X86VMTranslationMap*>(
			VMAddressSpace::Kernel()->TranslationMap())->PagingStructures();
	}
	return sKernelStructures;
}


/*!	The CR3 value for switching to \a structures with PCIDs (#104): the
	kernel's own address space is PCID 0 and never needs a flush; a team's
	gets one of the CPU's PCID slots, and its entries survive as long as
	nothing invalidated them meanwhile. The caller has marked the address
	space active on this CPU before: an invalidation after the generation is
	read here interrupts this CPU, one before it shows in the generation.
*/
static inline addr_t
pcid_page_directory(cpu_ent* cpu, X86PagingStructures* structures,
	int64 generation)
{
	addr_t pageDirectory = structures->pgdir_phys;
	if (structures == kernel_paging_structures())
		return pageDirectory | X86_CR3_NOFLUSH;

	auto& slots = cpu->arch.pcid_slots;
	for (uint32 i = 0; i < X86_PCID_SLOTS; i++) {
		if (slots[i].id != structures->pcid_id)
			continue;
		if (slots[i].generation == generation)
			return pageDirectory | (i + 1) | X86_CR3_NOFLUSH;
		slots[i].generation = generation;
		return pageDirectory | (i + 1);
	}

	// take the next slot round robin; loading it without the no-flush bit
	// drops what its previous address space left
	uint32 i = cpu->arch.pcid_next++ % X86_PCID_SLOTS;
	slots[i].id = structures->pcid_id;
	slots[i].generation = generation;
	return pageDirectory | (i + 1);
}


/*!	Loads the page tables of \a structures, which must be marked active on this
	CPU already.
*/
static inline void
load_paging_structures(cpu_ent* cpu, X86PagingStructures* structures)
{
	const int64 generation = atomic_get64(&structures->tlb_generation);
	sLazyTLBStates[cpu->cpu_num].generation = generation;

	x86_swap_pgdir(gX86PCIDEnabled
		? pcid_page_directory(cpu, structures, generation)
		: structures->pgdir_phys);
}


static void
leave_paging_structures(addr_t _structures, int currentCPU, addr_t, addr_t)
{
	X86PagingStructures* structures = (X86PagingStructures*)_structures;
	cpu_ent* cpu = &gCPU[currentCPU];
	if (cpu->arch.active_paging_structures != structures)
		return;

	X86PagingStructures* kernelStructures = kernel_paging_structures();
	kernelStructures->active_on_cpus.SetBitAtomic(currentCPU);
	kernelStructures->AddReference();
	sLazyTLBStates[currentCPU].lazy = false;
	load_paging_structures(cpu, kernelStructures);
	cpu->arch.active_paging_structures = kernelStructures;
	structures->active_on_cpus.ClearBitAtomic(currentCPU);

	structures->RemoveReference();
}


static void
leave_lazy_paging_structures(addr_t structures, int currentCPU, addr_t, addr_t)
{
	if (sLazyTLBStates[currentCPU].lazy)
		leave_paging_structures(structures, currentCPU, 0, 0);
}


/*!	Calls \a function on all CPUs that have the page tables of \a structures
	loaded now, and waits for it. Interrupts must be enabled.
*/
static void
call_cpus_with_paging_structures(X86PagingStructures* structures,
	smp_call_func function)
{
	CPUSet cpus;
	bool any = false;
	const int32 cpuCount = smp_get_num_cpus();
	for (int32 i = 0; i < cpuCount; i++) {
		if (atomic_pointer_get(&gCPU[i].arch.active_paging_structures)
				== structures) {
			cpus.SetBit(i);
			any = true;
		}
	}
	if (!any)
		return;

	if (cpuCount == 1) {
		InterruptsLocker interruptsLocker;
		function((addr_t)structures, 0, 0, 0);
		return;
	}

	Thread* thread = thread_get_current_thread();
	thread_pin_to_current_cpu(thread);
	smp_multicast_ici(cpus, SMP_MSG_CALL_FUNCTION, (addr_t)structures, 0, 0,
		(void*)function, SMP_MSG_FLAG_SYNC);
	thread_unpin_from_current_cpu(thread);
}


/*!	Makes all CPUs that still have the page tables of \a structures loaded, but
	have no use for them, load the kernel's. There can be such CPUs without lazy
	TLB, too: the last thread of a program goes on in the kernel's team without a
	thread switch, and does not change them. To be called before the page tables
	are freed, when there is no thread anymore that could use them. Interrupts
	must be enabled.
*/
void
x86_leave_paging_structures(X86PagingStructures* structures)
{
	// No CPU can load them anymore, so none that we find not using them here
	// has to be asked.
	call_cpus_with_paging_structures(structures, &leave_paging_structures);
}


/*!	Makes the CPUs that have the page tables of \a structures loaded, but do
	not use them (lazy TLB), load the kernel's. To be called when page tables
	were taken out of an address space that goes on, before they are freed, and
	after the invalidation for all CPUs that do use it. Interrupts must be
	enabled.
	A CPU that loads the page tables, or goes on using them, after that
	invalidation sees the new tlb_generation and drops what it had, so it does
	not matter if it is missed here.
*/
void
x86_leave_lazy_paging_structures(X86PagingStructures* structures)
{
	if (gX86LazyTLBEnabled) {
		call_cpus_with_paging_structures(structures,
			&leave_lazy_paging_structures);
	}
}

#endif	// __x86_64__


void
arch_thread_context_switch(Thread* from, Thread* to)
{
	cpu_ent* cpuData = to->cpu;

	cpuData->arch.tss.sp0 = to->kernel_stack_top;
	x86_set_syscall_stack(to->kernel_stack_top);

	// set TLS GDT entry to the current thread - since this action is
	// dependent on the current CPU, we have to do it here
	if (to->user_local_storage != 0)
		x86_set_tls_context(to);

	X86PagingStructures* activePagingStructures
		= cpuData->arch.active_paging_structures;
	VMAddressSpace* toAddressSpace = to->team->address_space;

	X86PagingStructures* toPagingStructures = activePagingStructures;
	if (toAddressSpace != NULL) {
		toPagingStructures = static_cast<X86VMTranslationMap*>(
			toAddressSpace->TranslationMap())->PagingStructures();
	}

	const int cpu = cpuData->cpu_num;
#ifdef __x86_64__
	bool& lazy = sLazyTLBStates[cpu].lazy;
	if (toAddressSpace == NULL) {
		// (has always been left as it is)
	} else if (toPagingStructures == activePagingStructures) {
		if (lazy) {
			// The program goes on where it was.
			lazy = false;
			activePagingStructures->active_on_cpus.SetBitAtomic(cpu);
			if (atomic_get64(&activePagingStructures->tlb_generation)
					!= sLazyTLBStates[cpu].generation) {
				load_paging_structures(cpuData, activePagingStructures);
			}
		}
	} else if (gX86LazyTLBEnabled
		&& toPagingStructures == kernel_paging_structures()) {
		// A kernel thread can do with any page tables.
		if (!lazy) {
			lazy = true;
			activePagingStructures->active_on_cpus.ClearBitAtomic(cpu);
		}
	} else
#endif
	if (toPagingStructures != activePagingStructures) {
		// update on which CPUs the address space is used
		toPagingStructures->active_on_cpus.SetBitAtomic(cpu);

		// assign the new paging structures to the CPU
		toPagingStructures->AddReference();

		// set the new page directory
#ifdef __x86_64__
		lazy = false;
		load_paging_structures(cpuData, toPagingStructures);
#else
		x86_swap_pgdir(toPagingStructures->pgdir_phys);
#endif

		// This CPU no longer uses the previous paging structures. (Not said
		// before: while they are loaded, it may read page tables ahead, which
		// must not be freed then.)
		cpuData->arch.active_paging_structures = toPagingStructures;
		activePagingStructures->active_on_cpus.ClearBitAtomic(cpu);
		activePagingStructures->RemoveReference();
	}

#ifndef __x86_64__
	gX86SwapFPUFunc(from->arch_info.fpu_state, to->arch_info.fpu_state);
#endif
	x86_context_switch(&from->arch_info, &to->arch_info);
}


bool
arch_on_signal_stack(Thread *thread)
{
	struct iframe* frame = get_current_iframe();

	return frame->user_sp >= thread->signal_stack_base
		&& frame->user_sp < thread->signal_stack_base
			+ thread->signal_stack_size;
}


/*!	Saves everything needed to restore the frame in the child fork in the
	arch_fork_arg structure to be passed to arch_restore_fork_frame().
	Also makes sure to return the right value.
*/
void
arch_store_fork_frame(struct arch_fork_arg* arg)
{
	struct iframe* frame = x86_get_current_iframe();

	// we need to copy the threads current iframe
	arg->iframe = *frame;

	// we also want fork() to return 0 for the child
	arg->iframe.ax = 0;
}


/*!	Restores the frame from a forked team as specified by the provided
	arch_fork_arg structure.
	Needs to be called from within the child team, i.e. instead of
	arch_thread_enter_userspace() as thread "starter".
	This function does not return to the caller, but will enter userland
	in the child team at the same position where the parent team left of.

	\param arg The architecture specific fork arguments including the
		environment to restore. Must point to a location somewhere on the
		caller's stack.
*/
void
arch_restore_fork_frame(struct arch_fork_arg* arg)
{
	x86_initial_return_to_userland(thread_get_current_thread(), &arg->iframe);
}
