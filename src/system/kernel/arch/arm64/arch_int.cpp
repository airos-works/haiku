/*
 * Copyright 2019-2026 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#include <interrupts.h>

#include <arch/smp.h>
#include <boot/kernel_args.h>
#include <device_manager.h>
#include <kscheduler.h>
#include <ksyscalls.h>
#include <interrupt_controller.h>
#include <smp.h>
#include <thread.h>
#include <timer.h>
#include <util/AutoLock.h>
#include <util/DoublyLinkedList.h>
#include <util/kernel_cpp.h>
#include <vm/vm.h>
#include <vm/vm_priv.h>
#include <vm/VMAddressSpace.h>
#include "syscall_numbers.h"
#include "VMSAv8TranslationMap.h"
#include <string.h>

#include "arch_int_apple_aic.h"
#include "arch_int_gicv2.h"
#include "arch_int_gicv3.h"
#include "soc.h"

#define TRACE_ARCH_INT
#ifdef TRACE_ARCH_INT
#	define TRACE(x) dprintf x
#else
#	define TRACE(x) ;
#endif

//#define TRACE_ARCH_INT_IFRAMES

// An iframe stack used in the early boot process when we don't have
// threads yet.
struct iframe_stack gBootFrameStack;


void
arch_int_enable_io_interrupt(int32 irq)
{
	InterruptController *ic = InterruptController::Get();
	if (ic != NULL)
		ic->EnableInterrupt(irq);
}


void
arch_int_disable_io_interrupt(int32 irq)
{
	InterruptController *ic = InterruptController::Get();
	if (ic != NULL)
		ic->DisableInterrupt(irq);
}


/*!	Routes a shared interrupt (SPI or LPI) to \a cpu through the interrupt
	controller and returns the CPU that takes it from now on. The generic
	code calls this with interrupts disabled. Per-CPU interrupts (SGIs and
	PPIs: the timers, the inter-processor interrupts) are reserved as local
	interrupts and never come here.
*/
int32
arch_int_assign_to_cpu(int32 irq, int32 cpu)
{
	InterruptController *ic = InterruptController::Get();
	if (ic == NULL)
		return 0;
	return ic->AssignToCpu(irq, cpu);
}


static int
dump_irq_routes(int argc, char** argv)
{
	InterruptController *ic = InterruptController::Get();
	if (ic != NULL)
		ic->DumpRouting();
	return 0;
}


static void
print_iframe(const char *event, struct iframe *frame)
{
	if (event)
		dprintf("Exception: %s\n", event);

	dprintf("ELR=%016lx SPSR=%016lx\n",
		frame->elr, frame->spsr);
	dprintf("LR=%016lx  SP  =%016lx\n",
		frame->lr, frame->sp);
}


status_t
arch_int_init(kernel_args *args)
{
	return B_OK;
}


status_t
arch_int_init_post_vm(kernel_args *args)
{
	InterruptController *ic = NULL;
	if (strcmp(args->arch_args.interrupt_controller.kind, INTC_KIND_GICV2) == 0) {
		ic = new(std::nothrow) GICv2InterruptController(
			args->arch_args.interrupt_controller.regs1.start,
			args->arch_args.interrupt_controller.regs2.start);
	}
	if (strcmp(args->arch_args.interrupt_controller.kind, INTC_KIND_GICV3) == 0) {
		ic = new(std::nothrow)
			GICv3InterruptController(args->arch_args.interrupt_controller.regs1.start,
				args->arch_args.interrupt_controller.regs2.start, args->num_cpus);
	}

	if (strcmp(args->arch_args.interrupt_controller.kind,
			INTC_KIND_APPLE_AIC) == 0) {
		ic = new(std::nothrow) AppleAICInterruptController(
			args->arch_args.interrupt_controller.regs1.start,
			args->arch_args.interrupt_controller.regs1.size);
	}

	if (ic == NULL) {
		dprintf("no driver for the interrupt controller \"%s\"\n",
			args->arch_args.interrupt_controller.kind);
		return B_ERROR;
	}

	add_debugger_command("irq_routes", &dump_irq_routes,
		"Shows where the interrupt controller sends each shared interrupt, "
		"and the device interrupts each CPU took");

	return B_OK;
}


status_t
arch_int_init_io(kernel_args* args)
{
	return B_OK;
}


status_t
arch_int_init_post_device_manager(struct kernel_args *args)
{
	return B_ENTRY_NOT_FOUND;
}


// TODO: reuse things from VMSAv8TranslationMap



// #334 diagnosis: the last exceptions each CPU took, for the ICI watch
struct arm64_exception_record {
	uint64	time;
	uint64	elr;
	uint64	esr;
	uint64	far;
	uint64	spsr;
	uint64	kind;
};
static const int kExceptionRecords = 32;
static arm64_exception_record sExceptionRecords[SMP_MAX_CPUS][kExceptionRecords];
static uint32 sExceptionRecordIndex[SMP_MAX_CPUS];


static inline void
record_exception(iframe* frame, uint64 kind)
{
	int32 cpu = smp_get_current_cpu();
	uint32 index = sExceptionRecordIndex[cpu]++ % kExceptionRecords;
	arm64_exception_record& record = sExceptionRecords[cpu][index];
	record.time = READ_SPECIALREG(CNTPCT_EL0);
	record.elr = frame->elr;
	record.esr = frame->esr;
	record.far = frame->far;
	record.spsr = frame->spsr;
	record.kind = kind;
}


extern "C" void
arm64_record_switch(uint64 from, uint64 to)
{
	int32 cpu = smp_get_current_cpu();
	uint32 index = sExceptionRecordIndex[cpu]++ % kExceptionRecords;
	arm64_exception_record& record = sExceptionRecords[cpu][index];
	record.time = READ_SPECIALREG(CNTPCT_EL0);
	record.elr = from;
	record.esr = to;
	record.far = 0;
	record.spsr = READ_SPECIALREG(DAIF);
	record.kind = 'W';
}


extern "C" void
arm64_breadcrumb(uint64 code)
{
	int32 cpu = smp_get_current_cpu();
	uint32 index = sExceptionRecordIndex[cpu]++ % kExceptionRecords;
	arm64_exception_record& record = sExceptionRecords[cpu][index];
	record.time = READ_SPECIALREG(CNTPCT_EL0);
	record.elr = (uint64)__builtin_return_address(0);
	record.esr = code;
	record.far = 0;
	record.spsr = READ_SPECIALREG(DAIF);
	record.kind = 'B';
}


extern "C" void
arm64_dump_exception_records(int32 cpu, void (*print)(const char*, ...))
{
	uint64 now = READ_SPECIALREG(CNTPCT_EL0);
	uint32 last = sExceptionRecordIndex[cpu];
	print("smp: CPU %" B_PRId32 ": %" B_PRIu32 " records\n", cpu, last);
	for (int i = 0; i < kExceptionRecords; i++) {
		uint32 n = last - kExceptionRecords + i;
		arm64_exception_record& r = sExceptionRecords[cpu][n % kExceptionRecords];
		if (r.kind == 0)
			continue;
		print("smp:  %c %" B_PRId64 " us ago: elr %#" B_PRIx64 " esr %#"
			B_PRIx64 " far %#" B_PRIx64 " spsr %#" B_PRIx64 "\n",
			(char)r.kind, (int64)(now - r.time) / 24, r.elr, r.esr, r.far,
			r.spsr);
	}
}

static int page_bits = 12;

static uint64_t*
TableFromPa(phys_addr_t pa)
{
	return reinterpret_cast<uint64_t*>(KERNEL_PMAP_BASE + pa);
}


// PSTATE.PAN as saved in SPSR_EL1
static const uint64 kSpsrPAN = 1UL << 22;


/*!	Drops this CPU's TLB entry of \a va, after its page table entry \a pte
	was made less restrictive (access flag set, write permission given). A
	stale entry on another CPU only makes that CPU fault once more, which ends
	in fixup_entry() as well: no broadcast to every CPU is needed (#237).
*/
static void
invalidate_local_entry(uint64_t pte, addr_t va)
{
	uint64_t page = (va >> 12) & kTLBIMask;
	asm volatile("dsb ishst" ::: "memory");
	if ((pte & kAttrNG) == 0)
		asm volatile("tlbi vaae1, %0" :: "r"(page) : "memory");
	else {
		uint64_t asid = READ_SPECIALREG(TTBR0_EL1) >> 48;
		asm volatile("tlbi vae1, %0" :: "r"(page | (asid << 48)) : "memory");
	}
	asm volatile("dsb nsh" ::: "memory");
	asm volatile("isb" ::: "memory");
}


/*!	Handles an access flag fault, or a permission fault of a write, in
	software where the CPU does not manage the access flag and the dirty state
	itself (Cortex-A72). Returns whether the access can be retried.
	\a user and \a pan tell how the access was made, so that a write the entry
	does not allow is left to vm_page_fault().
*/
static bool
fixup_entry(phys_addr_t ptPa, int level, addr_t va, bool wr, bool user,
	bool pan)
{
	int tableBits = page_bits - 3;
	uint64_t tableMask = (1UL << tableBits) - 1;

	int shift = tableBits * (3 - level) + page_bits;
	uint64_t entrySize = 1UL << shift;
	uint64_t entryMask = entrySize - 1;

	int index = (va >> shift) & tableMask;

	uint64_t *pte = &TableFromPa(ptPa)[index];
	uint64_t oldPte = atomic_get64((int64*)pte);

	int type = oldPte & kPteTypeMask;
	uint64_t addr = oldPte & kPteAddrMask;

	if ((level == 3 && type == kPteTypeL3Page) || (level < 3 && type == kPteTypeL12Block)) {
		if (!wr) {
			if ((oldPte & kAttrAF) != 0) {
				// Another CPU set it meanwhile. An entry without the access
				// flag is never held in a TLB: just try again.
				return true;
			}
			uint64_t newPte = oldPte | kAttrAF;
            if ((uint64_t)atomic_test_and_set64((int64*)pte, newPte, oldPte) != oldPte)
				return true; // If something changed, handle it by taking another fault
			asm("dsb ishst");
			asm("isb");
			return true;
		}

		bool allowed = user ? (oldPte & kAttrAPUserAccess) != 0
			: !pan || (oldPte & kAttrAPUserAccess) == 0;
		if (!allowed || (oldPte & kAttrSWDBM) == 0)
			return false;

		if ((oldPte & kAttrAPReadOnly) != 0) {
			// the first write: the entry becomes writable, and dirty
			uint64_t newPte = (oldPte & ~kAttrAPReadOnly) | kAttrAF;
            if ((uint64_t)atomic_test_and_set64((int64*)pte, newPte, oldPte) != oldPte)
				return true;

			invalidate_local_entry(oldPte, va);
			return true;
		}

		// Writable already: this CPU used an entry it held from before
		// another one gave the write permission (a store, or a DC IVAC,
		// #296). The access flag may have been cleared since without an
		// invalidation (TestAndClearAccessed()): the access sets it again.
		if ((oldPte & kAttrAF) == 0) {
			uint64_t newPte = oldPte | kAttrAF;
			if ((uint64_t)atomic_test_and_set64((int64*)pte, newPte, oldPte)
					!= oldPte) {
				return true;
			}
		}
		invalidate_local_entry(oldPte, va);
		return true;
	} else if (level < 3 && type == kPteTypeL012Table) {
		return fixup_entry(addr, level + 1, va, wr, user, pan);
	}

	return false;
}


void
after_exception()
{
	Thread* thread = thread_get_current_thread();
	cpu_status state = disable_interrupts();
	if (thread->post_interrupt_callback != NULL) {
		void (*callback)(void*) = thread->post_interrupt_callback;
		void* data = thread->post_interrupt_data;

		thread->post_interrupt_callback = NULL;
		thread->post_interrupt_data = NULL;

		restore_interrupts(state);

		callback(data);
	} else if (thread->cpu->invoke_scheduler) {
		SpinLocker schedulerLocker(thread->scheduler_lock);
		scheduler_reschedule(B_THREAD_READY);
		schedulerLocker.Unlock();
		restore_interrupts(state);
	}
}


class InterruptScope {
public:
	InterruptScope(struct iframe *iframe) {
		fThread = thread_get_current_thread();
		if (fThread)
			arm64_push_iframe(&fThread->arch_info.iframes, iframe);
		else
			arm64_push_iframe(&gBootFrameStack, iframe);
	}

	virtual ~InterruptScope() {
		if (fThread == NULL) {
			arm64_pop_iframe(&gBootFrameStack);
			return;
		}

		iframe *frame = fThread->arch_info.iframes.frames[fThread->arch_info.iframes.index - 1];
		bool isUser = (frame->spsr & PSR_M_MASK) == PSR_M_EL0t;
		if (isUser) {
			disable_interrupts();
			atomic_and(&thread_get_current_thread()->flags, ~THREAD_FLAGS_SYSCALL_RESTARTED);
			if ((thread_get_current_thread()->flags
				& (THREAD_FLAGS_SIGNALS_PENDING
				| THREAD_FLAGS_DEBUG_THREAD
				| THREAD_FLAGS_TRAP_FOR_CORE_DUMP)) != 0) {
				enable_interrupts();
				thread_at_kernel_exit();
			} else {
				thread_at_kernel_exit_no_signals();
			}
			if ((THREAD_FLAGS_RESTART_SYSCALL & thread_get_current_thread()->flags) != 0) {
				atomic_and(&thread_get_current_thread()->flags, ~THREAD_FLAGS_RESTART_SYSCALL);
				atomic_or(&thread_get_current_thread()->flags, THREAD_FLAGS_SYSCALL_RESTARTED);

				// Restore old syscall argument and go
				// back an instruction
				frame->x[0] = thread_get_current_thread()->arch_info.old_x0;
				frame->elr -= 4;
			}
		}
		arm64_pop_iframe(&fThread->arch_info.iframes);
	}
private:
	Thread* fThread;
};


extern "C" void
do_sync_handler(iframe * frame)
{
	record_exception(frame, 'S');
#ifdef TRACE_ARCH_INT_IFRAMES
	print_iframe("Sync abort", frame);
#endif

	InterruptScope scope(frame);

	// Any exception not handled below is an instruction this thread may not
	// execute: an undefined one (EXCP_UNKNOWN), say one of a newer
	// architecture version that programs probe for with a SIGILL handler.
	debug_exception_type exceptionType = B_INVALID_OPCODE_EXCEPTION;
	uint32 signalNumber = SIGILL;
	int32 signalCode = ILL_ILLOPC;
	uint64 signalAddress = frame->elr;

	bool isUser = (frame->spsr & PSR_M_MASK) == PSR_M_EL0t;
	bool isExec = false;
	switch (ESR_ELx_EXCEPTION(frame->esr)) {
		case EXCP_MSR:
			// a system register EL0 may not access
			signalCode = ILL_PRVREG;
			break;
		case EXCP_PC_ALIGN:
			exceptionType = B_ALIGNMENT_EXCEPTION;
			signalNumber = SIGBUS;
			signalCode = BUS_ADRALN;
			break;
		case EXCP_SP_ALIGN:
			exceptionType = B_ALIGNMENT_EXCEPTION;
			signalNumber = SIGBUS;
			signalCode = BUS_ADRALN;
			signalAddress = frame->sp;
			break;
		case EXCP_TRAP_FP:
		{
			exceptionType = B_FLOATING_POINT_EXCEPTION;
			signalNumber = SIGFPE;
			signalCode = 0;
			const uint64 iss = frame->esr;
			if ((iss & (1 << 0)) != 0)
				signalCode = FPE_FLTINV;
			else if ((iss & (1 << 1)) != 0)
				signalCode = FPE_FLTDIV;
			else if ((iss & (1 << 2)) != 0)
				signalCode = FPE_FLTOVF;
			else if ((iss & (1 << 3)) != 0)
				signalCode = FPE_FLTUND;
			else if ((iss & (1 << 4)) != 0)
				signalCode = FPE_FLTRES;
			break;
		}
		case EXCP_BRK:
			if (isUser) {
				enable_interrupts();
				user_debug_breakpoint_hit(false);
				return;
			}
			break;
		case EXCP_INSN_ABORT_L:
		case EXCP_INSN_ABORT:
			isExec = true;
		case EXCP_DATA_ABORT_L:
		case EXCP_DATA_ABORT:
		{
			// An abort of a cache maintenance instruction (CM set) is always
			// reported as a write (WnR set). DC CVAU (clear_caches()), DC CVAC
			// and DC CIVAC need only read access: a translation or access
			// flag fault of one is taken as a read, so that it can fault in a
			// page of a read+execute area (#238). DC IVAC, which may discard
			// data, needs write access, and at EL1, which can read every page
			// it maps (PAN does not apply to cache maintenance), a permission
			// fault with CM set can only be that: it is a write. A clean page
			// of a writable area (read-only until its first write, the
			// software dirty bit) or a stale read-only TLB entry of a page
			// another CPU made writable (only the local entry is dropped,
			// #237) is fixed up as for a store, and the rest goes to
			// vm_page_fault() as a write (#296). At EL0, where DC IVAC is not
			// allowed, such a permission fault is one of read access.
			bool cacheMaintenance = !isExec
				&& (frame->esr & ISS_DATA_CM) != 0;
			bool write = !isExec && (frame->esr & ISS_DATA_WnR) != 0
				&& !cacheMaintenance;
			bool known = false;

			int initialLevel = VMSAv8TranslationMap::CalcStartLevel(48, 12);
			phys_addr_t ptPa;
			bool addrType = (frame->far & (1UL << 63)) != 0;
			if (addrType)
				ptPa = READ_SPECIALREG(TTBR1_EL1);
			else
				ptPa = READ_SPECIALREG(TTBR0_EL1);
			ptPa &= kTtbrBasePhysAddrMask;

			switch (frame->esr & ISS_DATA_DFSC_MASK) {
				case ISS_DATA_DFSC_TF_L0:
				case ISS_DATA_DFSC_TF_L1:
				case ISS_DATA_DFSC_TF_L2:
				case ISS_DATA_DFSC_TF_L3:
					known = true;
				break;

				case ISS_DATA_DFSC_AFF_L1:
				case ISS_DATA_DFSC_AFF_L2:
				case ISS_DATA_DFSC_AFF_L3:
					known = true;
					if (fixup_entry(ptPa, initialLevel, frame->far, false,
							isUser, (frame->spsr & kSpsrPAN) != 0)) {
						return;
					}
				break;

				case ISS_DATA_DFSC_PF_L1:
				case ISS_DATA_DFSC_PF_L2:
				case ISS_DATA_DFSC_PF_L3:
					known = true;
					if (cacheMaintenance && !isUser)
						write = true;
					if (write && fixup_entry(ptPa, initialLevel, frame->far,
							true, isUser, (frame->spsr & kSpsrPAN) != 0)) {
						return;
					}
				break;
			}

			if (!known) {
				// alignment faults and the like
				exceptionType = (frame->esr & ISS_DATA_DFSC_MASK) == 0x21
					? B_ALIGNMENT_EXCEPTION : B_SEGMENT_VIOLATION;
				signalNumber = SIGBUS;
				signalCode = exceptionType == B_ALIGNMENT_EXCEPTION
					? BUS_ADRALN : BUS_OBJERR;
				signalAddress = frame->far;
				break;
			}

			if (debug_debugger_running()) {
				Thread* thread = thread_get_current_thread();
				if (thread != NULL) {
					cpu_ent* cpu = &gCPU[smp_get_current_cpu()];
					if (cpu->fault_handler != 0) {
						debug_set_page_fault_info(frame->far, frame->elr,
							write ? DEBUG_PAGE_FAULT_WRITE : 0);
						frame->elr = cpu->fault_handler;
						frame->sp = cpu->fault_handler_stack_pointer;
						return;
					}
				}
			}

			Thread *thread = thread_get_current_thread();
			ASSERT(thread);

			if ((frame->spsr & PSR_I) != 0) {
				// interrupts disabled
				uintptr_t handler = reinterpret_cast<uintptr_t>(thread->fault_handler);
				if (thread->fault_handler != 0) {
					frame->elr = handler;
					return;
				}
			} else if (thread->page_faults_allowed != 0) {
				enable_interrupts();
				addr_t ret = 0;
				vm_page_fault(frame->far, frame->elr, write, isExec, isUser, &ret);
				if (ret != 0) {
					frame->elr = ret;
					return;
				}

				if (write && (VMSAv8TranslationMap::fHwFeature
						& VMSAv8TranslationMap::HW_DIRTY) == 0) {
					// The page was mapped for a write that is about to be
					// retried: give it the write permission now, instead of in
					// a permission fault right after this one (#237). The
					// table root may have been created by this fault.
					phys_addr_t root = (addrType ? READ_SPECIALREG(TTBR1_EL1)
						: READ_SPECIALREG(TTBR0_EL1)) & kTtbrBasePhysAddrMask;
					fixup_entry(root, initialLevel, frame->far, true, isUser,
						(frame->spsr & kSpsrPAN) != 0);
				}
				return;
			}

			panic("unhandled pagefault! FAR=%lx ELR=%lx ESR=%lx",
				frame->far, frame->elr, frame->esr);
			break;
		}

		case EXCP_SVC64:
		{
			uint32 syscall = (frame->esr & 0xffff);
			if (syscall >= (uint32)kSyscallCount) {
				// the immediate of the svc is the program's: nothing of the
				// table is behind its end (#158)
				frame->x[0] = B_BAD_VALUE;
				return;
			}
			uint32 count = kExtendedSyscallInfos[syscall].parameter_count;

			uint64_t args[20];
			if (count > 20) {
				frame->x[0] = B_ERROR;
				return;
			}

			memset(args, 0, sizeof(args));
			memcpy(args, frame->x, (count < 8 ? count : 8) * 8);

			if (count > 8) {
				if (!IS_USER_ADDRESS(frame->sp)
					|| user_memcpy(&args[8], (void*)frame->sp, (count - 8) * 8) != B_OK) {
					frame->x[0] = B_BAD_ADDRESS;
					return;
				}
			}

			thread_at_kernel_entry(system_time());
			thread_get_current_thread()->arch_info.old_x0 = frame->x[0];

			enable_interrupts();
			syscall_dispatcher(syscall, (void*)args, &frame->x[0]);
			arm64_breadcrumb(0x100 + syscall);
			return;
		}
	}

	if (isUser) {
		struct sigaction action;
		Thread* thread = thread_get_current_thread();

		enable_interrupts();

		if ((sigaction(signalNumber, NULL, &action) == 0
				&& action.sa_handler != SIG_DFL
				&& action.sa_handler != SIG_IGN)
			|| user_debug_exception_occurred(exceptionType, signalNumber)) {
			Signal signal(signalNumber, signalCode, B_ERROR,
				thread->team->id);
			signal.SetAddress((void*)signalAddress);
			send_signal_to_thread(thread, signal, 0);
		}
	} else {
		panic("unhandled exception! FAR=%lx ELR=%lx ESR=%lx (EC=%lx)",
			frame->far, frame->elr, frame->esr, (frame->esr >> 26) & 0x3f);
	}
}


extern "C" void
do_error_handler(iframe * frame)
{
	record_exception(frame, 'E');
#ifdef TRACE_ARCH_INT_IFRAMES
	print_iframe("Error", frame);
#endif

	InterruptScope scope(frame);

	panic("unhandled error! FAR=%lx ELR=%lx ESR=%lx", frame->far, frame->elr, frame->esr);
}


extern "C" void
do_irq_handler(iframe * frame)
{
	record_exception(frame, 'I');
#ifdef TRACE_ARCH_INT_IFRAMES
	print_iframe("IRQ", frame);
#endif

	InterruptScope scope(frame);

	InterruptController *ic = InterruptController::Get();
	if (ic != NULL)
		ic->HandleInterrupt();

	after_exception();
}


extern "C" void
do_fiq_handler(iframe * frame)
{
	record_exception(frame, 'F');
#ifdef TRACE_ARCH_INT_IFRAMES
	print_iframe("FIQ", frame);
#endif

	InterruptScope scope(frame);

	// Only Apple's interrupt controller uses FIQs (for the timers and the
	// inter-processor interrupts); anywhere else one is unexpected.
	InterruptController *ic = InterruptController::Get();
	if (ic == NULL || !ic->HandleFiq())
		panic("do_fiq_handler");

	after_exception();
}
