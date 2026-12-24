/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Copyright 2013, Paweł Dziepak, pdziepak@quarnos.org.
 * Copyright 2008-2009, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Copyright 2002-2010, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001-2002, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */


/*! Functionality for symmetrical multi-processors */


#include <smp.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arch/atomic.h>
#include <arch/cpu.h>
#include <arch/debug.h>
#include <arch/int.h>
#include <arch/smp.h>
#include <boot/kernel_args.h>
#include <cpu.h>
#include <safemode.h>
#include <driver_settings.h>
#include <generic_syscall.h>
#include <interrupts.h>
#include <spinlock_contention.h>
#include <thread.h>
#include <util/AutoLock.h>
#include <util/atomic.h>

#include "kernel_debug_config.h"


//#define TRACE_SMP
#ifdef TRACE_SMP
#	define TRACE(...) dprintf_no_syslog(__VA_ARGS__)
#else
#	define TRACE(...) (void)0
#endif


#undef try_acquire_spinlock
#undef acquire_spinlock
#undef release_spinlock

#undef try_acquire_read_spinlock
#undef acquire_read_spinlock
#undef release_read_spinlock
#undef try_acquire_write_spinlock
#undef acquire_write_spinlock
#undef release_write_spinlock

#undef try_acquire_write_seqlock
#undef acquire_write_seqlock
#undef release_write_seqlock
#undef acquire_read_seqlock
#undef release_read_seqlock


#define MSG_ALLOCATE_PER_CPU		(4)

// These macros define the number of unsuccessful iterations in
// acquire_spinlock() and acquire_write_spinlock_nocheck() after which the
// functions panic(), assuming a deadlock.
#define SPINLOCK_DEADLOCK_COUNT				100000000
#define SPINLOCK_DEADLOCK_COUNT_NO_CHECK	2000000000


/*	Inter-CPU interrupts (ICIs) and their messages.

	A CPU that wants something of others puts a message into the mailbox of
	each of them and interrupts them. Unrelated senders share nothing: no lock,
	no list, no counter; the CPUs that are not addressed are not touched. All
	that is shared is what has to be: the mailbox of a CPU, among those that
	write to it, and the message, between its sender and its targets.

	Mailbox. A list per CPU. Anyone pushes, with a compare-and-swap; only the
	CPU itself takes messages off, always with interrupts disabled. So a message
	that is in the list stays there while the CPU looks at it. A message is in
	the lists of all its targets at once, therefore it has a link for each CPU.

	Life of a message. The sender fills it, sets "pending" to the number of its
	targets, pushes it, and interrupts them. A target takes it off its list,
	runs it and, as the very last thing it does with it, decrements "pending".
	From then on the message is not its to touch.
	- Synchronous: the sender waits for "pending" to become 0, and owns the
	  message again. It is one of the two the CPU has for itself
	  (sync_messages): interrupts are disabled from the moment it is taken until
	  it is given back, so the CPU can need another one only for something it
	  runs from its own mailbox while it waits. Should that happen a third time,
	  the message comes from the pool.
	- Asynchronous: from the pool (sFreeMessages, with a lock, as these are
	  rare), and the last target returns it.

	Two things need no message:
	- SMP_MSG_RESCHEDULE: the sender has set the target's invoke_scheduler,
	  which it looks at on its way out of every interrupt.
	- SMP_MSG_CPU_HALT: a flag of the target ("halt"). Entering the kernel
	  debugger must not depend on any lock or on a message being free. The CPU
	  that panics may have interrupted itself anywhere in here.

	Who waits for whom. A sender of a synchronous message, and whoever waits for
	a free message or for a spinlock (acquire_spinlock() and the like), spins
	with interrupts disabled, and works off its own mailbox while it does. So
	CPUs that wait for each other in a circle all make progress. What must not
	happen is that a CPU waits for another one with interrupts disabled in a
	loop that does not call process_all_pending_ici(). (The lock of the pool is
	taken in such a loop, but its owner never waits for anything.)
	Functions sent with SMP_MSG_CALL_FUNCTION run with interrupts disabled, on
	the target in its interrupt handler or in one of the loops above, i.e.
	possibly while it holds spinlocks: they must not take a lock that is
	otherwise taken with interrupts enabled or that their sender holds.

	A CPU that is disabled (gCPU[].disabled) runs its idle thread, takes
	interrupts and is a target like any other. A CPU that does not take
	interrupts (parked for suspend, or stuck) holds up every synchronous sender
	until it does. In the kernel debugger the other CPUs go on emptying their
	mailboxes (debug_trap_cpu_in_kdl()), so that a sender caught in between gets
	its answer. A message that is interrupted by the debugger (its target stops
	in the middle of it) is finished when the debugger is left.

	Before smp_wake_up_non_boot_cpus() there are no ICIs: the other CPUs spin in
	smp_trap_non_boot_cpus() and flush their TLBs when they leave it.

	Order. What the sender wrote before it sent the message (page tables, in the
	case of a TLB invalidation) is visible to the target when it runs it: the
	push is a full barrier, and arch_smp_send_*ici() make sure that the
	interrupt does not overtake it.
*/
struct smp_msg {
	// written by the sender only, before the message is sent
	int32			message;
	uint32			flags;
	addr_t			data;
	addr_t			data2;
	addr_t			data3;
	void*			data_ptr;
	smp_msg*		next_free;
		// in sFreeMessages

	// Decremented by each target when it is done. On a cache line of its own,
	// so that this does not take the above from the targets that still read it.
	int32			pending CACHE_LINE_ALIGN;

	// the links in the mailboxes, by CPU
	smp_msg*		next[0] CACHE_LINE_ALIGN;
};

#define SYNC_MESSAGES_PER_CPU		(2)

struct CACHE_LINE_ALIGN smp_cpu {
	// written by other CPUs
	smp_msg*		mailbox;
	int32			halt;

	// used by the CPU itself only
	int32			sync_messages_used CACHE_LINE_ALIGN;
	smp_msg*		sync_messages[SYNC_MESSAGES_PER_CPU];
};

static smp_cpu sSMPCPUs[SMP_MAX_CPUS];

static int32 sBootCPUSpin = 0;

static int32 sEarlyCPUCallCount;
static CPUSet sEarlyCPUCallSet;
static void (*sEarlyCPUCallFunction)(void*, int);
static void* sEarlyCPUCallCookie;

static smp_msg* sFreeMessages = NULL;
static int32 sFreeMessageCount = 0;
static rw_spinlock sFreeMessageSpinlock = B_RW_SPINLOCK_INITIALIZER;

static bool sICIEnabled = false;
static int32 sNumCPUs = 1;

static bool process_pending_ici(int32 currentCPU);


#if DEBUG_SPINLOCKS
static int
dump_spinlock(int argc, char** argv)
{
	if (argc != 2) {
		print_debugger_command_usage(argv[0]);
		return 0;
	}

	uint64 address;
	if (!evaluate_debug_expression(argv[1], &address, false))
		return 0;

	spinlock* lock = (spinlock*)(addr_t)address;
	kprintf("spinlock %p:\n", lock);
	bool locked = B_SPINLOCK_IS_LOCKED(lock);
	if (locked)
		kprintf("  locked\n");
	else
		kprintf("  not locked\n");

#if B_DEBUG_SPINLOCK_CONTENTION
	kprintf("  failed try_acquire():		%d\n", lock->failed_try_acquire);
	kprintf("  total wait time:		%" B_PRIdBIGTIME "\n", lock->total_wait);
	kprintf("  total held time:		%" B_PRIdBIGTIME "\n", lock->total_held);
	kprintf("  last acquired at:		%" B_PRIdBIGTIME "\n", lock->last_acquired);
#endif

	return 0;
}
#endif	// DEBUG_SPINLOCKS


#if B_DEBUG_SPINLOCK_CONTENTION


static inline void
update_lock_contention(spinlock* lock, bigtime_t start)
{
	const bigtime_t now = system_time();
	lock->last_acquired = now;
	lock->total_wait += (now - start);
}


static inline void
update_lock_held(spinlock* lock)
{
	const bigtime_t held = (system_time() - lock->last_acquired);
	lock->total_held += held;

//#define DEBUG_SPINLOCK_LATENCIES 2000
#if DEBUG_SPINLOCK_LATENCIES
	if (held > DEBUG_SPINLOCK_LATENCIES) {
		panic("spinlock %p was held for %" B_PRIdBIGTIME " usecs (%d allowed)\n",
			lock, held, DEBUG_SPINLOCK_LATENCIES);
	}
#endif // DEBUG_SPINLOCK_LATENCIES
}


#endif // B_DEBUG_SPINLOCK_CONTENTION


static int
dump_ici_messages(int argc, char** argv)
{
	kprintf("free messages: %" B_PRId32 "\n", sFreeMessageCount);

	for (int32 i = 0; i < sNumCPUs; i++) {
		int32 count = 0;
		for (smp_msg* message = sSMPCPUs[i].mailbox; message != NULL;
				message = message->next[i]) {
			count++;
		}

		kprintf("CPU %" B_PRId32 " messages: %" B_PRId32 ", first: %p%s\n", i,
			count, sSMPCPUs[i].mailbox, sSMPCPUs[i].halt != 0 ? ", halt" : "");

		for (int32 k = 0; k < sSMPCPUs[i].sync_messages_used
				&& k < SYNC_MESSAGES_PER_CPU; k++) {
			smp_msg* message = sSMPCPUs[i].sync_messages[k];
			kprintf("  has sent %p, %" B_PRId32 " to answer\n", message,
				message->pending);
		}
	}

	return 0;
}


static int
dump_ici_message(int argc, char** argv)
{
	if (argc != 2) {
		print_debugger_command_usage(argv[0]);
		return 0;
	}

	uint64 address;
	if (!evaluate_debug_expression(argv[1], &address, false))
		return 0;

	smp_msg* message = (smp_msg*)(addr_t)address;
	kprintf("ICI message %p:\n", message);
	kprintf("  message:     %" B_PRId32 "\n", message->message);
	kprintf("  data:        0x%lx\n", message->data);
	kprintf("  data2:       0x%lx\n", message->data2);
	kprintf("  data3:       0x%lx\n", message->data3);
	kprintf("  data_ptr:    %p\n", message->data_ptr);
	kprintf("  flags:       %" B_PRIx32 "\n", message->flags);
	kprintf("  pending:     %" B_PRId32 "\n", message->pending);

	return 0;
}


static inline void
process_all_pending_ici(int32 currentCPU)
{
	while (process_pending_ici(currentCPU))
		;
}


bool
try_acquire_spinlock(spinlock* lock)
{
#if DEBUG_SPINLOCKS
	if (are_interrupts_enabled()) {
		panic("try_acquire_spinlock: attempt to acquire lock %p with "
			"interrupts enabled", lock);
	}
#endif

	if (atomic_get_and_set(&lock->lock, 1) != 0) {
#if B_DEBUG_SPINLOCK_CONTENTION
		atomic_add(&lock->failed_try_acquire, 1);
#endif
		return false;
	}

#if B_DEBUG_SPINLOCK_CONTENTION
	update_lock_contention(lock, system_time());
#endif

	return true;
}


void
acquire_spinlock(spinlock* lock)
{
#if KDEBUG
	if (are_interrupts_enabled()) {
		panic("acquire_spinlock: attempt to acquire lock %p with interrupts "
			"enabled", lock);
	}
#endif

	if (sNumCPUs > 1) {
#if B_DEBUG_SPINLOCK_CONTENTION
		const bigtime_t start = system_time();
#endif
		int currentCPU = smp_get_current_cpu();
		while (1) {
			uint32 count = 0;
			while (lock->lock != 0) {
				if (++count == SPINLOCK_DEADLOCK_COUNT) {
					panic("acquire_spinlock(): Failed to acquire spinlock %p "
						"for a long time (value: %" B_PRIx32 ")", lock,
						lock->lock);
					count = 0;
				}

				process_all_pending_ici(currentCPU);
				cpu_wait(&lock->lock, 0);
			}
			if (atomic_get_and_set(&lock->lock, 1) == 0)
				break;
		}

#if B_DEBUG_SPINLOCK_CONTENTION
		update_lock_contention(lock, start);
#endif
	} else {
#if B_DEBUG_SPINLOCK_CONTENTION
		lock->last_acquired = system_time();
#endif
#if DEBUG_SPINLOCKS
		int32 oldValue = atomic_get_and_set(&lock->lock, 1);
		if (oldValue != 0) {
			panic("acquire_spinlock: attempt to acquire lock %p twice on "
				"non-SMP system (value %" B_PRIx32 ")", lock, oldValue);
		}
#endif
	}
}


void
release_spinlock(spinlock *lock)
{
#if KDEBUG
	if (are_interrupts_enabled()) {
		panic("release_spinlock: attempt to release lock %p with "
			"interrupts enabled", lock);
	}
#endif

#if B_DEBUG_SPINLOCK_CONTENTION
	update_lock_held(lock);
#endif

	if (sNumCPUs > 1) {
#if DEBUG_SPINLOCKS
		if (atomic_get_and_set(&lock->lock, 0) != 1)
			panic("release_spinlock: lock %p was already released\n", lock);
#else
		atomic_set(&lock->lock, 0);
#endif
	} else {
#if DEBUG_SPINLOCKS
		if (atomic_get_and_set(&lock->lock, 0) != 1)
			panic("release_spinlock: lock %p was already released\n", lock);
#endif
	}
}


bool
try_acquire_write_spinlock(rw_spinlock* lock)
{
#if DEBUG_SPINLOCKS
	if (are_interrupts_enabled()) {
		panic("try_acquire_write_spinlock: attempt to acquire lock %p with "
			"interrupts enabled", lock);
	}

	if (sNumCPUs < 2 && lock->lock != 0) {
		panic("try_acquire_write_spinlock(): attempt to acquire lock %p twice "
			"on non-SMP system", lock);
	}
#endif

	return atomic_test_and_set(&lock->lock, 1u << 31, 0) == 0;
}


void
acquire_write_spinlock(rw_spinlock* lock)
{
	uint32 count = 0;
	int32 currentCPU = smp_get_current_cpu();
	while (true) {
		if (try_acquire_write_spinlock(lock))
			break;

		while (lock->lock != 0) {
			if (++count == SPINLOCK_DEADLOCK_COUNT) {
				panic("acquire_write_spinlock(): Failed to acquire spinlock %p "
					"for a long time!", lock);
				count = 0;
			}

			process_all_pending_ici(currentCPU);
			cpu_wait(&lock->lock, 0);
		}
	}
}


/*!	Does not process ICIs while it waits: only for a lock that is never held
	while its owner waits for something itself. */
static void
acquire_write_spinlock_nocheck(rw_spinlock* lock)
{
	uint32 count = 0;
	while (!try_acquire_write_spinlock(lock)) {
		while (lock->lock != 0) {
			if (++count == SPINLOCK_DEADLOCK_COUNT_NO_CHECK) {
				panic("acquire_write_spinlock(): Failed to acquire spinlock %p "
					"for a long time!", lock);
				count = 0;
			}

			cpu_wait(&lock->lock, 0);
		}
	}
}


void
release_write_spinlock(rw_spinlock* lock)
{
#if DEBUG_SPINLOCKS
	uint32 previous = atomic_get_and_set(&lock->lock, 0);
	if ((previous & 1u << 31) == 0) {
		panic("release_write_spinlock: lock %p was already released (value: "
			"%#" B_PRIx32 ")\n", lock, previous);
	}
#else
	atomic_set(&lock->lock, 0);
#endif
}


bool
try_acquire_read_spinlock(rw_spinlock* lock)
{
#if DEBUG_SPINLOCKS
	if (are_interrupts_enabled()) {
		panic("try_acquire_read_spinlock: attempt to acquire lock %p with "
			"interrupts enabled", lock);
	}

	if (sNumCPUs < 2 && lock->lock != 0) {
		panic("try_acquire_read_spinlock(): attempt to acquire lock %p twice "
			"on non-SMP system", lock);
	}
#endif

	uint32 previous = atomic_add(&lock->lock, 1);
	return (previous & (1u << 31)) == 0;
}


void
acquire_read_spinlock(rw_spinlock* lock)
{
	uint32 count = 0;
	int currentCPU = smp_get_current_cpu();
	while (1) {
		if (try_acquire_read_spinlock(lock))
			break;

		while ((lock->lock & (1u << 31)) != 0) {
			if (++count == SPINLOCK_DEADLOCK_COUNT) {
				panic("acquire_read_spinlock(): Failed to acquire spinlock %p "
					"for a long time!", lock);
				count = 0;
			}

			process_all_pending_ici(currentCPU);
			cpu_wait(&lock->lock, 0);
		}
	}
}


void
release_read_spinlock(rw_spinlock* lock)
{
#if DEBUG_SPINLOCKS
	uint32 previous = atomic_add(&lock->lock, -1);
	if ((previous & 1u << 31) != 0) {
		panic("release_read_spinlock: lock %p was already released (value:"
			" %#" B_PRIx32 ")\n", lock, previous);
	}
#else
	atomic_add(&lock->lock, -1);
#endif
}


bool
try_acquire_write_seqlock(seqlock* lock)
{
	bool succeed = try_acquire_spinlock(&lock->lock);
	if (succeed)
		atomic_add((int32*)&lock->count, 1);
	return succeed;
}


void
acquire_write_seqlock(seqlock* lock)
{
	acquire_spinlock(&lock->lock);
	atomic_add((int32*)&lock->count, 1);
}


void
release_write_seqlock(seqlock* lock)
{
	atomic_add((int32*)&lock->count, 1);
	release_spinlock(&lock->lock);
}


uint32
acquire_read_seqlock(seqlock* lock)
{
	return atomic_get((int32*)&lock->count);
}


bool
release_read_seqlock(seqlock* lock, uint32 count)
{
	memory_read_barrier();

	uint32 current = *(volatile int32*)&lock->count;

	if (count % 2 == 1 || current != count) {
		cpu_pause();
		return false;
	}

	return true;
}


/*!	Gets a message from the pool, waiting for one if there is none. Interrupts
	must be disabled.
*/
static smp_msg*
get_free_message(int32 currentCPU)
{
	while (true) {
		acquire_write_spinlock_nocheck(&sFreeMessageSpinlock);
		smp_msg* msg = sFreeMessages;
		if (msg != NULL) {
			sFreeMessages = msg->next_free;
			sFreeMessageCount--;
		}
		release_write_spinlock(&sFreeMessageSpinlock);

		if (msg != NULL)
			return msg;

		// The others return theirs when they have processed them, which may
		// need us to process ours.
		process_all_pending_ici(currentCPU);
		cpu_pause();
	}
}


static void
return_free_message(smp_msg* msg)
{
	acquire_write_spinlock_nocheck(&sFreeMessageSpinlock);
	msg->next_free = sFreeMessages;
	sFreeMessages = msg;
	sFreeMessageCount++;
	release_write_spinlock(&sFreeMessageSpinlock);
}


/*!	Gets a message to send. Interrupts must be disabled, and stay so until
	wait_for_message() has been called.
*/
static smp_msg*
prepare_message(int32 currentCPU, int32 message, addr_t data, addr_t data2,
	addr_t data3, void* dataPointer, uint32 flags)
{
	smp_msg* msg;
	if ((flags & SMP_MSG_FLAG_SYNC) != 0) {
		smp_cpu& cpu = sSMPCPUs[currentCPU];
		int32 index = cpu.sync_messages_used++;
		if (index < SYNC_MESSAGES_PER_CPU)
			msg = cpu.sync_messages[index];
		else
			msg = get_free_message(currentCPU);
	} else
		msg = get_free_message(currentCPU);

	msg->message = message;
	msg->data = data;
	msg->data2 = data2;
	msg->data3 = data3;
	msg->data_ptr = dataPointer;
	msg->flags = flags;
	return msg;
}


/*!	The counterpart of prepare_message(): waits until all targets have
	processed the message, if it is a synchronous one. The message must not be
	used anymore afterwards.
*/
static void
wait_for_message(int32 currentCPU, smp_msg* msg, uint32 flags)
{
	if ((flags & SMP_MSG_FLAG_SYNC) == 0) {
		// The last target returns it, and may have done so already.
		return;
	}

	while (atomic_get(&msg->pending) != 0) {
		process_all_pending_ici(currentCPU);
		cpu_wait(&msg->pending, 0);
	}

	if (--sSMPCPUs[currentCPU].sync_messages_used >= SYNC_MESSAGES_PER_CPU)
		return_free_message(msg);
}


static inline void
push_message(int32 targetCPU, smp_msg* msg)
{
	smp_msg** mailbox = &sSMPCPUs[targetCPU].mailbox;
	smp_msg* next = atomic_pointer_get(mailbox);
	while (true) {
		msg->next[targetCPU] = next;
		smp_msg* previous = atomic_pointer_test_and_set(mailbox, msg, next);
		if (previous == next)
			break;
		next = previous;
	}
}


/*!	Takes the next message out of the CPU's mailbox. Only the CPU itself does
	that, with interrupts disabled.
*/
static inline smp_msg*
pop_message(int32 currentCPU)
{
	smp_msg** mailbox = &sSMPCPUs[currentCPU].mailbox;
	smp_msg* msg = atomic_pointer_get(mailbox);
	while (msg != NULL) {
		smp_msg* first = atomic_pointer_test_and_set(mailbox,
			msg->next[currentCPU], msg);
		if (first == msg)
			break;
		msg = first;
	}
	return msg;
}


static void
invoke_smp_msg(int32 message, addr_t data, addr_t data2, addr_t data3,
	void* dataPointer, int32 currentCPU)
{
	switch (message) {
		case SMP_MSG_INVALIDATE_PAGE_RANGE:
			arch_cpu_invalidate_tlb_range(data, data2, data3);
			break;
		case SMP_MSG_INVALIDATE_PAGE_LIST:
			arch_cpu_invalidate_tlb_list(data, (addr_t*)data2, (int)data3);
			break;
		case SMP_MSG_USER_INVALIDATE_PAGES:
			arch_cpu_user_tlb_invalidate(data);
			break;
		case SMP_MSG_GLOBAL_INVALIDATE_PAGES:
			arch_cpu_global_tlb_invalidate();
			break;
		case SMP_MSG_CALL_FUNCTION:
		{
			smp_call_func func = (smp_call_func)dataPointer;
			if (func != NULL)
				func(data, currentCPU, data2, data3);
			break;
		}

		default:
			dprintf("smp: got unknown ICI message %" B_PRId32 "\n", message);
			break;
	}
}


/*!	Processes one message, if there is any.
	\return \c false, if there was none.
*/
static bool
process_pending_ici(int32 currentCPU)
{
	smp_cpu& cpu = sSMPCPUs[currentCPU];

	if (atomic_get(&cpu.halt) != 0
		&& atomic_get_and_set(&cpu.halt, 0) != 0) {
		// (returns at once, if the debugger has been left already)
		debug_trap_cpu_in_kdl(currentCPU, false);
		return true;
	}

	smp_msg* msg = pop_message(currentCPU);
	if (msg == NULL)
		return false;

	TRACE("  cpu %" B_PRId32 " message = %" B_PRId32 "\n", currentCPU,
		msg->message);

	invoke_smp_msg(msg->message, msg->data, msg->data2, msg->data3,
		msg->data_ptr, currentCPU);

	// Decrementing "pending" gives a synchronous message back to its sender.
	const bool sync = (msg->flags & SMP_MSG_FLAG_SYNC) != 0;
	if (atomic_add(&msg->pending, -1) == 1 && !sync)
		return_free_message(msg);

	return true;
}


#if B_DEBUG_SPINLOCK_CONTENTION


static status_t
spinlock_contention_syscall(const char* subsystem, uint32 function,
	void* buffer, size_t bufferSize)
{
	if (function != GET_SPINLOCK_CONTENTION_INFO)
		return B_BAD_VALUE;

	if (bufferSize < sizeof(spinlock_contention_info))
		return B_BAD_VALUE;

	// TODO: This isn't very useful at the moment...

	spinlock_contention_info info;
	info.thread_creation_spinlock = gThreadCreationLock.total_wait;

	if (!IS_USER_ADDRESS(buffer)
		|| user_memcpy(buffer, &info, sizeof(info)) != B_OK) {
		return B_BAD_ADDRESS;
	}

	return B_OK;
}


#endif	// B_DEBUG_SPINLOCK_CONTENTION


static void
process_early_cpu_call(int32 cpu)
{
	sEarlyCPUCallFunction(sEarlyCPUCallCookie, cpu);
	sEarlyCPUCallSet.ClearBitAtomic(cpu);
	atomic_add(&sEarlyCPUCallCount, 1);
}


static void
call_all_cpus_early(void (*function)(void*, int), void* cookie)
{
	ASSERT(!are_interrupts_enabled());

	if (sNumCPUs > 1) {
		sEarlyCPUCallFunction = function;
		sEarlyCPUCallCookie = cookie;

		atomic_set(&sEarlyCPUCallCount, 1);
		sEarlyCPUCallSet.SetAll();
		sEarlyCPUCallSet.ClearBit(0);

		// wait for all CPUs to finish
		while (sEarlyCPUCallCount < sNumCPUs)
			cpu_wait(&sEarlyCPUCallCount, sNumCPUs);
	}

	function(cookie, 0);
}


//	#pragma mark -


int
smp_intercpu_interrupt_handler(int32 cpu)
{
	TRACE("smp_intercpu_interrupt_handler: entry on cpu %" B_PRId32 "\n", cpu);

	process_all_pending_ici(cpu);

	TRACE("smp_intercpu_interrupt_handler: done on cpu %" B_PRId32 "\n", cpu);

	return B_HANDLED_INTERRUPT;
}


void
smp_send_ici(int32 targetCPU, int32 message, addr_t data, addr_t data2,
	addr_t data3, void* dataPointer, uint32 flags)
{
	if (!sICIEnabled)
		return;

	TRACE("smp_send_ici: target 0x%" B_PRIx32 ", mess 0x%" B_PRIx32 ", data 0x%lx, data2 0x%lx, "
		"data3 0x%lx, ptr %p, flags 0x%" B_PRIx32 "\n", targetCPU, message, data, data2,
		data3, dataPointer, flags);

	InterruptsLocker _;

	int32 currentCPU = smp_get_current_cpu();
	if (targetCPU == currentCPU) {
		// nope, can't do that
		ASSERT(false);
		return;
	}

	if (message == SMP_MSG_RESCHEDULE) {
		// The interrupt is all it takes, see above.
		arch_smp_send_ici(targetCPU);
		return;
	}

	smp_msg* msg = prepare_message(currentCPU, message, data, data2, data3,
		dataPointer, flags);
	msg->pending = 1;
	push_message(targetCPU, msg);
	arch_smp_send_ici(targetCPU);

	wait_for_message(currentCPU, msg, flags);
}


void
smp_broadcast_ici(int32 message, addr_t data, addr_t data2, addr_t data3,
	void *dataPointer, uint32 flags)
{
	InterruptsLocker _;

	if (!sICIEnabled) {
		invoke_smp_msg(message, data, data2, data3, dataPointer, 0);
		return;
	}

	int32 currentCPU = smp_get_current_cpu();

	TRACE("smp_broadcast_ici: cpu %" B_PRId32 " mess 0x%" B_PRIx32 ", data 0x%lx, data2 "
		"0x%lx, data3 0x%lx, ptr %p, flags 0x%" B_PRIx32 "\n", currentCPU,
		message, data, data2, data3, dataPointer, flags);

	smp_msg* msg = prepare_message(currentCPU, message, data, data2, data3,
		dataPointer, flags);
	msg->pending = sNumCPUs - 1;
	for (int32 i = 0; i < sNumCPUs; i++) {
		if (i != currentCPU)
			push_message(i, msg);
	}
	arch_smp_send_broadcast_ici();

	// (not from the message, which can be someone else's already)
	invoke_smp_msg(message, data, data2, data3, dataPointer, currentCPU);

	wait_for_message(currentCPU, msg, flags);
}


void
smp_multicast_ici(const CPUSet& cpuMask, int32 message, addr_t data,
	addr_t data2, addr_t data3, void *dataPointer, uint32 flags)
{
	if (!sICIEnabled) {
		// how did you decide what CPUs to interrupt?
		ASSERT(false);
		return;
	}

	ASSERT(thread_get_current_thread()->pinned_to_cpu);

	InterruptsLocker _;
	smp_multicast_ici_interrupts_disabled(smp_get_current_cpu(), cpuMask,
		message, data, data2, data3, dataPointer, flags);
}


void
smp_multicast_ici_interrupts_disabled(int32 currentCPU, const CPUSet& cpuMask,
	int32 message, addr_t data, addr_t data2, addr_t data3, void *dataPointer, uint32 flags)
{
	if (!sICIEnabled)
		return;

	TRACE("smp_multicast_ici_interrupts_disabled: cpu %" B_PRId32 " mess 0x%" B_PRIx32 ", "
		"data 0x%lx, data2 0x%lx, data3 0x%lx, ptr %p, flags 0x%" B_PRIx32 "\n",
		currentCPU, message, data, data2, data3, dataPointer, flags);

	CPUSet targets;
	int32 targetCount = 0;
	int32 lastTarget = -1;
	for (int32 i = 0; i < sNumCPUs; i++) {
		if (i != currentCPU && cpuMask.GetBit(i)) {
			targets.SetBit(i);
			targetCount++;
			lastTarget = i;
		}
	}
	const bool self = cpuMask.GetBit(currentCPU);

	if (targetCount == 0 && !self) {
		panic("smp_multicast_ici_interrupts_disabled(): 0 CPU mask");
		return;
	}

	smp_msg* msg = NULL;
	if (message == SMP_MSG_CPU_HALT) {
		// no message, see above
		for (int32 i = 0; i < sNumCPUs; i++) {
			if (targets.GetBit(i))
				atomic_set(&sSMPCPUs[i].halt, 1);
		}
	} else if (targetCount > 0) {
		msg = prepare_message(currentCPU, message, data, data2, data3,
			dataPointer, flags);
		msg->pending = targetCount;
		for (int32 i = 0; i < sNumCPUs; i++) {
			if (targets.GetBit(i))
				push_message(i, msg);
		}
	}

	if (targetCount == 1)
		arch_smp_send_ici(lastTarget);
	else if (targetCount == sNumCPUs - 1)
		arch_smp_send_broadcast_ici();
	else if (targetCount > 0)
		arch_smp_send_multicast_ici(targets);

	if (self && message != SMP_MSG_CPU_HALT)
		invoke_smp_msg(message, data, data2, data3, dataPointer, currentCPU);

	if (msg != NULL)
		wait_for_message(currentCPU, msg, flags);
}


/*!	Spin on non-boot CPUs until smp_wake_up_non_boot_cpus() has been called.

	\param cpu The index of the calling CPU.
	\param rendezVous A rendez-vous variable to make sure that the boot CPU
		does not return before all other CPUs have started waiting.
	\return \c true on the boot CPU, \c false otherwise.
*/
bool
smp_trap_non_boot_cpus(int32 cpu, uint32* rendezVous)
{
	ASSERT(!are_interrupts_enabled());

	if (cpu == 0) {
		smp_cpu_rendezvous(rendezVous);
		return true;
	}

	smp_cpu_rendezvous(rendezVous);

	while (sBootCPUSpin == 0) {
		if (sEarlyCPUCallSet.GetBitAtomic(cpu))
			process_early_cpu_call(cpu);

		cpu_pause();
	}

	return false;
}


void
smp_wake_up_non_boot_cpus()
{
	// ICIs were previously being ignored
	if (sNumCPUs > 1)
		sICIEnabled = true;

	// resume non boot CPUs
	atomic_set(&sBootCPUSpin, 1);
}


/*!	Spin until all CPUs have reached the rendez-vous point.

	The rendez-vous variable \c *var must have been initialized to 0 before the
	function is called. The variable will be non-null when the function returns.

	Note that when the function returns on one CPU, it only means that all CPU
	have already entered the function. It does not mean that the variable can
	already be reset. Only when all CPUs have returned (which would have to be
	ensured via another rendez-vous) the variable can be reset.
*/
void
smp_cpu_rendezvous(uint32* var)
{
	atomic_add((int32*)var, 1);

	while (*var < (uint32)sNumCPUs)
		cpu_wait((int32*)var, sNumCPUs);
}


/*!	What a CPU that takes no interrupts is doing, as well as that can be
	told from outside: the words of its thread's kernel stack that look
	like addresses of the kernel's code (return addresses of the calls it
	is in, and older ones), with where they are on the stack. The address
	of this function says where the kernel is. */
static void
dump_stuck_stack(int32 cpu, Thread* thread)
{
	addr_t self = (addr_t)&dump_stuck_stack;
	addr_t low = self > 0x400000 ? self - 0x400000 : 0;
	addr_t high = self + 0x400000;
	dprintf("smp: CPU %" B_PRId32 ": kernel stack of thread %" B_PRId32
		" %#" B_PRIxADDR " - %#" B_PRIxADDR ", this function at %#"
		B_PRIxADDR "\n", cpu, thread->id, thread->kernel_stack_base,
		thread->kernel_stack_top, self);

	char line[256];
	int32 length = 0;
	int32 found = 0;
	for (addr_t address = thread->kernel_stack_base;
			address + sizeof(addr_t) <= thread->kernel_stack_top && found < 96;
			address += sizeof(addr_t)) {
		addr_t value = *(addr_t*)address;
		if (value < low || value >= high || (value & 3) != 0)
			continue;
		found++;
		length += snprintf(line + length, sizeof(line) - length, " %#"
			B_PRIxADDR "@%#" B_PRIxADDR, value,
			thread->kernel_stack_top - address);
		if (length > 200) {
			dprintf("smp: stack:%s\n", line);
			length = 0;
		}
	}
	if (length > 0)
		dprintf("smp: stack:%s\n", line);
}


/*!	The ICI watch: a thread that looks four times a second for a CPU whose
	mailbox has held a message for a second (an ICI that did not arrive,
	or a CPU that does not take interrupts any more) and for the pool of
	messages running low, which hangs the senders of asynchronous messages
	(they wait for a free one with interrupts off). It says so in the syslog
	and sends the CPU's interrupt again, without another message.
*/
static int32
ici_watch(void*)
{
	int32 seen[SMP_MAX_CPUS] = {};
	int32 reports = 0;
	int32 lowReports = 0;

	// on the boot CPU, which takes the device interrupts when they are
	// not spread ("irq_routing false"): the syslog has to reach the disk
	while (smp_get_current_cpu() != 0)
		snooze(10000);
	thread_pin_to_current_cpu(thread_get_current_thread());

	for (;;) {
		snooze(250000);
		for (int32 i = 0; i < sNumCPUs; i++) {
			smp_msg* msg = atomic_pointer_get(&sSMPCPUs[i].mailbox);
			if (msg == NULL || gCPU[i].disabled) {
				seen[i] = 0;
				continue;
			}
			if (++seen[i] < 4)
				continue;
			seen[i] = 0;

			Thread* running = gCPU[i].running_thread;
			if (reports++ < 100 || reports % 1000 == 0) {
				dprintf("smp: CPU %" B_PRId32 " has not taken its ICI messages "
					"for a second (first: %" B_PRId32 ", flags %#" B_PRIx32
					"), %" B_PRId32 " free; it runs thread %" B_PRId32 " (%s), "
					"invoke_scheduler %d; sending its interrupt again (%"
					B_PRId32 ")\n", i, msg->message, msg->flags,
					atomic_get(&sFreeMessageCount),
					running != NULL ? running->id : -1,
					running != NULL ? running->name : "?",
					(int)gCPU[i].invoke_scheduler, reports);
				if (reports <= 3 && running != NULL)
					dump_stuck_stack(i, running);
			}
			if (i != smp_get_current_cpu()) {
				cpu_status state = disable_interrupts();
				arch_smp_send_ici(i);
				restore_interrupts(state);
			}
		}

		int32 free = atomic_get(&sFreeMessageCount);
		if (free < min_c(sNumCPUs, 4) && (lowReports++ < 100 || lowReports % 1000 == 0)) {
			dprintf("smp: only %" B_PRId32 " ICI messages free\n", free);
		}
	}
	return 0;
}


/*!	Starts the ICI watch when the kernel settings ask for it:
	"ici_watch true" (a diagnosis tool, off by default: it wakes the boot
	CPU four times a second). */
void
smp_start_ici_watch()
{
	if (sNumCPUs < 2)
		return;
	void* settings = load_driver_settings(B_SAFEMODE_DRIVER_SETTINGS);
	bool wanted = false;
	if (settings != NULL) {
		wanted = get_driver_boolean_parameter(settings, "ici_watch", false,
			true);
		unload_driver_settings(settings);
	}
	settings = load_driver_settings("kernel");
	if (settings != NULL) {
		wanted |= get_driver_boolean_parameter(settings, "ici_watch", false,
			true);
		unload_driver_settings(settings);
	}
	if (!wanted)
		return;
	dprintf("smp: ICI watch on\n");
	thread_id thread = spawn_kernel_thread(&ici_watch, "ici watch",
		B_URGENT_PRIORITY, NULL);
	if (thread >= 0)
		resume_thread(thread);
}


status_t
smp_init(kernel_args* args)
{
	TRACE("smp_init: entry\n");

#if DEBUG_SPINLOCKS
	add_debugger_command_etc("spinlock", &dump_spinlock,
		"Dump info on a spinlock",
		"\n"
		"Dumps info on a spinlock.\n", 0);
#endif
	add_debugger_command_etc("ici", &dump_ici_messages,
		"Dump info on pending ICI messages",
		"\n"
		"Dumps info on pending ICI messages.\n", 0);
	add_debugger_command_etc("ici_message", &dump_ici_message,
		"Dump info on an ICI message",
		"\n"
		"Dumps info on an ICI message.\n", 0);

	if (args->num_cpus > 1) {
		sNumCPUs = args->num_cpus;

		// for each CPU its own ones and a share of the pool
		const size_t messageSize = ROUNDUP(sizeof(smp_msg)
			+ sNumCPUs * sizeof(smp_msg*), CACHE_LINE_SIZE);
		const size_t count = sNumCPUs
			* (SYNC_MESSAGES_PER_CPU + MSG_ALLOCATE_PER_CPU);
		uint8* messages;
		size_t size = ROUNDUP(count * messageSize, B_PAGE_SIZE);
		area_id area = create_area("smp ici msgs", (void**)&messages, B_ANY_KERNEL_ADDRESS,
			size, B_FULL_LOCK, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		if (area < 0) {
			panic("error creating smp msgs");
			return area;
		}
		memset((void*)messages, 0, size);

		for (int32 i = 0; i < sNumCPUs; i++) {
			for (int32 k = 0; k < SYNC_MESSAGES_PER_CPU; k++) {
				sSMPCPUs[i].sync_messages[k] = (smp_msg*)messages;
				messages += messageSize;
			}
			for (int32 k = 0; k < MSG_ALLOCATE_PER_CPU; k++) {
				smp_msg* msg = (smp_msg*)messages;
				messages += messageSize;
				msg->next_free = sFreeMessages;
				sFreeMessages = msg;
				sFreeMessageCount++;
			}
		}
	}
	TRACE("smp_init: calling arch_smp_init\n");

	return arch_smp_init(args);
}


status_t
smp_per_cpu_init(kernel_args* args, int32 cpu)
{
	return arch_smp_per_cpu_init(args, cpu);
}


status_t
smp_init_post_generic_syscalls(void)
{
#if B_DEBUG_SPINLOCK_CONTENTION
	return register_generic_syscall(SPINLOCK_CONTENTION,
		&spinlock_contention_syscall, 0, 0);
#else
	return B_OK;
#endif
}


void
smp_set_num_cpus(int32 numCPUs)
{
	sNumCPUs = numCPUs;
}


int32
smp_get_num_cpus()
{
	return sNumCPUs;
}


int32
smp_get_current_cpu(void)
{
	return thread_get_current_thread()->cpu->cpu_num;
}


static void
call_single_cpu(uint32 targetCPU, void (*func)(void*, int), void* cookie, bool sync)
{
	thread_pin_to_current_cpu(thread_get_current_thread());

	if (targetCPU == (uint32)smp_get_current_cpu()) {
		cpu_status state = disable_interrupts();
		if (func != NULL)
			func(cookie, smp_get_current_cpu());
		restore_interrupts(state);
		thread_unpin_from_current_cpu(thread_get_current_thread());
		return;
	}

	if (!sICIEnabled) {
		// Early mechanism not available
		panic("call_single_cpu is not yet available");
		thread_unpin_from_current_cpu(thread_get_current_thread());
		return;
	}

	smp_send_ici(targetCPU, SMP_MSG_CALL_FUNCTION, (addr_t)cookie,
		0, 0, (void*)func, sync ? SMP_MSG_FLAG_SYNC : SMP_MSG_FLAG_ASYNC);

	thread_unpin_from_current_cpu(thread_get_current_thread());
}


void
call_single_cpu(uint32 targetCPU, void (*func)(void*, int), void* cookie)
{
	return call_single_cpu(targetCPU, func, cookie, false);
}


void
call_single_cpu_sync(uint32 targetCPU, void (*func)(void*, int), void* cookie)
{
	return call_single_cpu(targetCPU, func, cookie, true);
}


// #pragma mark - public exported functions


static void
call_all_cpus(void (*function)(void*, int), void* cookie, bool sync)
{
	if (sNumCPUs == 1) {
		cpu_status state = disable_interrupts();
		if (function != NULL)
			function(cookie, 0);
		restore_interrupts(state);
		return;
	}

	// if inter-CPU communication is not yet enabled, use the early mechanism
	if (!sICIEnabled) {
		call_all_cpus_early(function, cookie);
		return;
	}

	smp_broadcast_ici(SMP_MSG_CALL_FUNCTION, (addr_t)cookie,
		0, 0, (void*)function, sync ? SMP_MSG_FLAG_SYNC : SMP_MSG_FLAG_ASYNC);
}


void
call_all_cpus(void (*func)(void*, int), void* cookie)
{
	call_all_cpus(func, cookie, false);
}


void
call_all_cpus_sync(void (*func)(void*, int), void* cookie)
{
	call_all_cpus(func, cookie, true);
}


// Ensure the symbols for memory_barriers are still included
// in the kernel for binary compatibility. Calls are forwarded
// to the more efficent per-processor atomic implementations.
#undef memory_read_barrier
#undef memory_write_barrier


void
memory_read_barrier()
{
	memory_read_barrier_inline();
}


void
memory_write_barrier()
{
	memory_write_barrier_inline();
}

