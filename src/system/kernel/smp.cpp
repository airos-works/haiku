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
#include <condition_variable.h>
#include <cpu.h>
#include <safemode.h>
#include <driver_settings.h>
#include <generic_syscall.h>
#include <interrupts.h>
#include <spinlock_contention.h>
#include <hardware_watchdog.h>
#include <kscheduler.h>
#include <team.h>
#include <thread.h>
#include <util/AutoLock.h>
#include <vm/VMAddressSpace.h>
#include <vm/VMTranslationMap.h>
#include <vm/vm_types.h>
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
// acquire_spinlock() and acquire_spinlock_nocheck() after which the functions
// panic(), assuming a deadlock.
#define SPINLOCK_DEADLOCK_COUNT				100000000
#define SPINLOCK_DEADLOCK_COUNT_NO_CHECK	2000000000


struct smp_msg {
	struct smp_msg	*next;
	int32			message;
	addr_t			data;
	addr_t			data2;
	addr_t			data3;
	void			*data_ptr;
	uint32			flags;
	int32			ref_count;
	int32			done;
	CPUSet			proc_bitmap;
};

enum mailbox_source {
	MAILBOX_LOCAL,
	MAILBOX_BCAST,
};

static int32 sBootCPUSpin = 0;

static int32 sEarlyCPUCallCount;
static CPUSet sEarlyCPUCallSet;
static void (*sEarlyCPUCallFunction)(void*, int);
static void* sEarlyCPUCallCookie;

static struct smp_msg* sFreeMessages = NULL;
static int32 sFreeMessageCount = 0;
static rw_spinlock sFreeMessageSpinlock = B_RW_SPINLOCK_INITIALIZER;

static struct smp_msg* sBroadcastMessages = NULL;
static rw_spinlock sBroadcastMessageSpinlock = B_RW_SPINLOCK_INITIALIZER;
static int32 sBroadcastMessageCounter;

static bool sICIEnabled = false;
static int32 sNumCPUs = 1;

static int32 process_pending_ici(int32 currentCPU);

// #334 diagnosis
extern "C" void smp_diag_dump(const char* format, ...);
static int32 sDiagDumpedPublic;
static int32 sDiagSpinDumped;
extern "C" void smp_diag_dump_spin(const char* format, ...);
static inline void
diag_spin_check(bigtime_t& start, const char* what, void* object, uint32 value)
{
	bigtime_t now = system_time();
	if (start == 0)
		start = now;
	else if (now - start > 1500000 && atomic_add(&sDiagSpinDumped, 1) == 0) {
		smp_diag_dump_spin("%s %p held for 1.5 s, value %#" B_PRIx32, what, object,
			value);
	}
}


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
	// count broadcast messages
	int32 count = 0;
	int32 doneCount = 0;
	int32 unreferencedCount = 0;
	smp_msg* message = sBroadcastMessages;
	while (message != NULL) {
		count++;
		if (message->done == 1)
			doneCount++;
		if (message->ref_count <= 0)
			unreferencedCount++;
		message = message->next;
	}

	kprintf("ICI broadcast messages: %" B_PRId32 ", first: %p\n", count,
		sBroadcastMessages);
	kprintf("  done:         %" B_PRId32 "\n", doneCount);
	kprintf("  unreferenced: %" B_PRId32 "\n", unreferencedCount);

	// count per-CPU messages
	for (int32 i = 0; i < sNumCPUs; i++) {
		count = 0;
		message = gCPU[i].cpu_msg;
		while (message != NULL) {
			count++;
			message = message->next;
		}

		kprintf("CPU %" B_PRId32 " messages: %" B_PRId32 ", first: %p\n", i,
			count, gCPU[i].cpu_msg);
	}

	return 0;
}


int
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
	kprintf("  next:        %p\n", message->next);
	kprintf("  message:     %" B_PRId32 "\n", message->message);
	kprintf("  data:        0x%lx\n", message->data);
	kprintf("  data2:       0x%lx\n", message->data2);
	kprintf("  data3:       0x%lx\n", message->data3);
	kprintf("  data_ptr:    %p\n", message->data_ptr);
	kprintf("  flags:       %" B_PRIx32 "\n", message->flags);
	kprintf("  ref_count:   %" B_PRIx32 "\n", message->ref_count);
	kprintf("  done:        %s\n", message->done == 1 ? "true" : "false");

	kprintf("  proc_bitmap: ");
	for (int32 i = 0; i < sNumCPUs; i++) {
		if (message->proc_bitmap.GetBit(i))
			kprintf("%s%" B_PRId32, i != 0 ? ", " : "", i);
	}
	kprintf("\n");

	return 0;
}


static inline void
process_all_pending_ici(int32 currentCPU)
{
	while (process_pending_ici(currentCPU) != B_ENTRY_NOT_FOUND)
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
		bigtime_t spinStart = 0;
		int32 tag = (int32)(((uint32)(addr_t)__builtin_return_address(0)
			& 0x3ffffffc) | 1);
		while (1) {
			uint32 count = 0;
			while (lock->lock != 0) {
				if (++count == SPINLOCK_DEADLOCK_COUNT) {
					panic("acquire_spinlock(): Failed to acquire spinlock %p "
						"for a long time (value: %" B_PRIx32 ")", lock,
						lock->lock);
					count = 0;
				}
				if ((count & 0xfffff) == 0)
					diag_spin_check(spinStart, "acquire_spinlock", lock,
						lock->lock);

				process_all_pending_ici(currentCPU);
				cpu_wait(&lock->lock, 0);
			}
			if (atomic_get_and_set(&lock->lock, tag) == 0)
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
	bigtime_t spinStart = 0;
	while (true) {
		if (try_acquire_write_spinlock(lock))
			break;

		while (lock->lock != 0) {
			if (++count == SPINLOCK_DEADLOCK_COUNT) {
				panic("acquire_write_spinlock(): Failed to acquire spinlock %p "
					"for a long time!", lock);
				count = 0;
			}

			if ((count & 0xfffff) == 0)
				diag_spin_check(spinStart, "rw_spinlock", lock, lock->lock);
			process_all_pending_ici(currentCPU);
			cpu_wait(&lock->lock, 0);
		}
	}
}


static void
acquire_write_spinlock_nocheck(rw_spinlock* lock)
{
	uint32 count = 0;
	while (true) {
		if (try_acquire_write_spinlock(lock))
			break;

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


/*! Equivalent to acquire_write_spinlock(), save for currentCPU parameter
 * (in order to avoid accessing the current thread structure.) */
static void
acquire_write_spinlock_cpu(int32 currentCPU, rw_spinlock* lock)
{
	uint32 count = 0;
	bigtime_t spinStart = 0;
	while (true) {
		if (try_acquire_write_spinlock(lock))
			break;

		while (lock->lock != 0) {
			if (++count == SPINLOCK_DEADLOCK_COUNT) {
				panic("acquire_write_spinlock(): Failed to acquire spinlock %p "
					"for a long time!", lock);
				count = 0;
			}

			if ((count & 0xfffff) == 0)
				diag_spin_check(spinStart, "rw_spinlock", lock, lock->lock);
			process_all_pending_ici(currentCPU);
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
	bigtime_t spinStart = 0;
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

			if ((count & 0xfffff) == 0)
				diag_spin_check(spinStart, "rw_spinlock", lock, lock->lock);
			process_all_pending_ici(currentCPU);
			cpu_wait(&lock->lock, 0);
		}
	}
}


static void
acquire_read_spinlock_nocheck(rw_spinlock* lock)
{
	uint32 count = 0;
	while (1) {
		if (try_acquire_read_spinlock(lock))
			break;

		while ((lock->lock & (1u << 31)) != 0) {
			if (++count == SPINLOCK_DEADLOCK_COUNT_NO_CHECK) {
				panic("acquire_read_spinlock(): Failed to acquire spinlock %p "
					"for a long time!", lock);
				count = 0;
			}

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


/*!	Finds a free message and gets it.
	NOTE: has side effect of disabling interrupts
	return value is the former interrupt state
*/
static cpu_status
find_free_message(struct smp_msg** msg)
{
	TRACE("find_free_message: entry\n");

	cpu_status state;

retry:
	while (sFreeMessageCount <= 0) {
		ASSERT(are_interrupts_enabled());
		cpu_pause();
	}

	state = disable_interrupts();
	acquire_write_spinlock(&sFreeMessageSpinlock);

	if (sFreeMessageCount <= 0) {
		// someone grabbed one while we were getting the lock,
		// go back to waiting for it
		release_write_spinlock(&sFreeMessageSpinlock);
		restore_interrupts(state);
		goto retry;
	}

	*msg = sFreeMessages;
	sFreeMessages = (*msg)->next;
	sFreeMessageCount--;

	release_write_spinlock(&sFreeMessageSpinlock);

	TRACE("find_free_message: returning msg %p\n", *msg);

	return state;
}


/*!	Similar to find_free_message(), but expects the interrupts to be disabled
	already.
*/
static void
find_free_message_interrupts_disabled(int32 currentCPU,
	struct smp_msg** _message)
{
	TRACE("find_free_message_interrupts_disabled: entry\n");

	acquire_write_spinlock_cpu(currentCPU, &sFreeMessageSpinlock);
	while (sFreeMessageCount <= 0) {
		release_write_spinlock(&sFreeMessageSpinlock);
		process_all_pending_ici(currentCPU);
		cpu_pause();
		acquire_write_spinlock_cpu(currentCPU, &sFreeMessageSpinlock);
	}

	*_message = sFreeMessages;
	sFreeMessages = (*_message)->next;
	sFreeMessageCount--;

	release_write_spinlock(&sFreeMessageSpinlock);

	TRACE("find_free_message_interrupts_disabled: returning msg %p\n",
		*_message);
}


static void
return_free_message(struct smp_msg* msg)
{
	TRACE("return_free_message: returning msg %p\n", msg);

	acquire_write_spinlock_nocheck(&sFreeMessageSpinlock);
	msg->next = sFreeMessages;
	sFreeMessages = msg;
	sFreeMessageCount++;
	release_write_spinlock(&sFreeMessageSpinlock);
}


static void
prepend_message(struct smp_msg*& mailbox, struct smp_msg* msg)
{
	while (true) {
		struct smp_msg* next = atomic_pointer_get(&mailbox);
		msg->next = next;
		if (atomic_pointer_test_and_set(&mailbox, msg, next) == next)
			break;
		cpu_pause();
	}
}


static struct smp_msg*
check_for_message(int currentCPU, mailbox_source& sourceMailbox)
{
	if (!sICIEnabled)
		return NULL;

	struct smp_msg** mailbox = &gCPU[currentCPU].cpu_msg;
	struct smp_msg* msg = atomic_pointer_get(mailbox);
	if (msg != NULL) {
		// since only this CPU ever dequeues, we can just use atomics
		while (true) {
			if (atomic_pointer_test_and_set(mailbox, msg->next, msg) == msg)
				break;

			cpu_pause();
			msg = atomic_pointer_get(mailbox);
			ASSERT(msg != NULL);
		}

		TRACE(" cpu %d: found msg %p in cpu mailbox\n", currentCPU, msg);
		sourceMailbox = MAILBOX_LOCAL;
	} else if (atomic_get(&get_cpu_struct()->ici_counter)
		!= atomic_get(&sBroadcastMessageCounter)) {

		// try getting one from the broadcast mailbox
		acquire_read_spinlock_nocheck(&sBroadcastMessageSpinlock);

		msg = sBroadcastMessages;
		while (msg != NULL) {
			if (!msg->proc_bitmap.GetBitAtomic(currentCPU)) {
				// we have handled this one already
				msg = msg->next;
				continue;
			}

			// mark it so we won't try to process this one again
			msg->proc_bitmap.ClearBitAtomic(currentCPU);
			atomic_add(&gCPU[currentCPU].ici_counter, 1);

			sourceMailbox = MAILBOX_BCAST;
			break;
		}
		release_read_spinlock(&sBroadcastMessageSpinlock);

		if (msg != NULL) {
			TRACE(" cpu %d: found msg %p in broadcast mailbox\n", currentCPU,
				msg);
		}
	}

	return msg;
}


static void
finish_message_processing(int currentCPU, struct smp_msg* msg,
	mailbox_source sourceMailbox)
{
	if (atomic_add(&msg->ref_count, -1) != 1)
		return;

	// we were the last one to decrement the ref_count
	// it's our job to remove it from the list & possibly clean it up

	// clean up the message
	if (sourceMailbox == MAILBOX_BCAST)
		acquire_write_spinlock_nocheck(&sBroadcastMessageSpinlock);

	TRACE("cleaning up message %p\n", msg);

	if (sourceMailbox != MAILBOX_BCAST) {
		// local mailbox -- the message has already been removed in
		// check_for_message()
	} else if (msg == sBroadcastMessages) {
		sBroadcastMessages = msg->next;
	} else {
		// we need to walk to find the message in the list.
		// we can't use any data found when previously walking through
		// the list, since the list may have changed. But, we are guaranteed
		// to at least have msg in it.
		struct smp_msg* last = NULL;
		struct smp_msg* msg1;

		msg1 = sBroadcastMessages;
		while (msg1 != NULL && msg1 != msg) {
			last = msg1;
			msg1 = msg1->next;
		}

		// by definition, last must be something
		if (msg1 == msg && last != NULL)
			last->next = msg->next;
		else
			panic("last == NULL or msg != msg1");
	}

	if (sourceMailbox == MAILBOX_BCAST)
		release_write_spinlock(&sBroadcastMessageSpinlock);

	if ((msg->flags & SMP_MSG_FLAG_FREE_ARG) != 0 && msg->data_ptr != NULL)
		free(msg->data_ptr);

	if ((msg->flags & SMP_MSG_FLAG_SYNC) != 0) {
		atomic_set(&msg->done, 1);
		// the caller cpu should now free the message
	} else {
		// in the !SYNC case, we get to free the message
		return_free_message(msg);
	}
}


static void
invoke_smp_msg(struct smp_msg* msg, int currentCPU, bool* haltCPU)
{
	switch (msg->message) {
		case SMP_MSG_INVALIDATE_PAGE_RANGE:
			arch_cpu_invalidate_tlb_range(msg->data, msg->data2, msg->data3);
			break;
		case SMP_MSG_INVALIDATE_PAGE_LIST:
			arch_cpu_invalidate_tlb_list(msg->data, (addr_t*)msg->data2, (int)msg->data3);
			break;
		case SMP_MSG_USER_INVALIDATE_PAGES:
			arch_cpu_user_tlb_invalidate(msg->data);
			break;
		case SMP_MSG_GLOBAL_INVALIDATE_PAGES:
			arch_cpu_global_tlb_invalidate();
			break;
		case SMP_MSG_CPU_HALT:
			*haltCPU = true;
			break;
		case SMP_MSG_CALL_FUNCTION:
		{
			smp_call_func func = (smp_call_func)msg->data_ptr;
			if (func != NULL)
				func(msg->data, currentCPU, msg->data2, msg->data3);
			break;
		}
		case SMP_MSG_RESCHEDULE:
			scheduler_reschedule_ici();
			break;

		default:
			dprintf("smp_intercpu_interrupt_handler: got unknown message %" B_PRId32 "\n",
				msg->message);
			break;
	}
}


static status_t
process_pending_ici(int32 currentCPU)
{
	mailbox_source sourceMailbox;
	struct smp_msg* msg = check_for_message(currentCPU, sourceMailbox);
	if (msg == NULL)
		return B_ENTRY_NOT_FOUND;

	TRACE("  cpu %" B_PRId32 " message = %" B_PRId32 "\n", currentCPU, msg->message);

	bool haltCPU = false;
	invoke_smp_msg(msg, currentCPU, &haltCPU);

	// finish dealing with this message, possibly removing it from the list
	finish_message_processing(currentCPU, msg, sourceMailbox);

	// special case for the halt message
	if (haltCPU)
		debug_trap_cpu_in_kdl(currentCPU, false);

	return B_OK;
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

	// find_free_message leaves interrupts disabled
	struct smp_msg *msg;
	cpu_status state = find_free_message(&msg);

	int currentCPU = smp_get_current_cpu();
	if (targetCPU == currentCPU) {
		// nope, can't do that
		ASSERT(false);
		return_free_message(msg);
		restore_interrupts(state);
		return;
	}

	// set up the message
	msg->message = message;
	msg->data = data;
	msg->data2 = data2;
	msg->data3 = data3;
	msg->data_ptr = dataPointer;
	msg->ref_count = 1;
	msg->flags = flags;
	msg->done = 0;

	// stick it in the appropriate cpu's mailbox
	prepend_message(gCPU[targetCPU].cpu_msg, msg);

	arch_smp_send_ici(targetCPU);

	if ((flags & SMP_MSG_FLAG_SYNC) != 0) {
		// wait for the other cpu to finish processing it
		// the interrupt handler will ref count it to <0
		// if the message is sync after it has removed it from the mailbox
		uint32 syncSpins = 0;
		bigtime_t syncStart = 0;
		while (msg->done == 0) {
			if ((++syncSpins & 0xfffff) == 0)
				diag_spin_check(syncStart, "sync ICI", msg, msg->done);
			process_all_pending_ici(currentCPU);
			cpu_wait(&msg->done, 1);
		}
		// for SYNC messages, it's our responsibility to put it
		// back into the free list
		return_free_message(msg);
	}

	restore_interrupts(state);
}


void
smp_broadcast_ici(int32 message, addr_t data, addr_t data2, addr_t data3,
	void *dataPointer, uint32 flags)
{
	if (!sICIEnabled) {
		smp_msg dummy;
		dummy.message = message;
		dummy.data = data;
		dummy.data2 = data2;
		dummy.data3 = data3;
		dummy.data_ptr = dataPointer;

		cpu_status state = disable_interrupts();
		invoke_smp_msg(&dummy, 0, NULL);
		restore_interrupts(state);
		return;
	}

	TRACE("smp_broadcast_ici: cpu %" B_PRId32 " mess 0x%" B_PRIx32 ", data 0x%lx, data2 "
		"0x%lx, data3 0x%lx, ptr %p, flags 0x%" B_PRIx32 "\n", smp_get_current_cpu(),
		message, data, data2, data3, dataPointer, flags);

	// find_free_message leaves interrupts disabled
	struct smp_msg *msg;
	cpu_status state = find_free_message(&msg);

	int32 currentCPU = smp_get_current_cpu();

	msg->message = message;
	msg->data = data;
	msg->data2 = data2;
	msg->data3 = data3;
	msg->data_ptr = dataPointer;
	msg->ref_count = sNumCPUs;
	msg->flags = flags;
	msg->proc_bitmap.SetAll();
	msg->done = 0;

	TRACE("smp_broadcast_ici%d: inserting msg %p into broadcast "
		"mbox\n", currentCPU, msg);

	// stick it in the appropriate cpu's mailbox
	acquire_read_spinlock_nocheck(&sBroadcastMessageSpinlock);
	prepend_message(sBroadcastMessages, msg);
	release_read_spinlock(&sBroadcastMessageSpinlock);

	atomic_add(&sBroadcastMessageCounter, 1);

	arch_smp_send_broadcast_ici();

	TRACE("smp_broadcast_ici: sent interrupt\n");

	if ((flags & SMP_MSG_FLAG_SYNC) != 0) {
		// wait for the other cpus to finish processing it
		// the interrupt handler will ref count it to <0
		// if the message is sync after it has removed it from the mailbox
		TRACE("smp_broadcast_ici: waiting for ack\n");

		uint32 syncSpins = 0;
		bigtime_t syncStart = 0;
		while (msg->done == 0) {
			if ((++syncSpins & 0xfffff) == 0)
				diag_spin_check(syncStart, "sync ICI", msg, msg->done);
			process_all_pending_ici(currentCPU);
			cpu_wait(&msg->done, 1);
		}

		TRACE("smp_broadcast_ici: returning message to free list\n");

		// for SYNC messages, it's our responsibility to put it
		// back into the free list
		return_free_message(msg);
	} else {
		// make sure this CPU has processed the message at least
		process_all_pending_ici(currentCPU);
	}

	restore_interrupts(state);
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
	int32 currentCPU = smp_get_current_cpu();
	bool self = cpuMask.GetBit(currentCPU);

	int32 targetCPUs = 0, firstNonCurrentCPU = -1;
	for (int32 i = 0; i < sNumCPUs; i++) {
		if (cpuMask.GetBit(i)) {
			targetCPUs++;
			if (firstNonCurrentCPU < 0 && i != currentCPU)
				firstNonCurrentCPU = i;
		}
	}

	if (targetCPUs == 0) {
		panic("smp_multicast_ici(): 0 CPU mask");
		return;
	}

	// find_free_message leaves interrupts disabled
	struct smp_msg *msg;
	cpu_status state = find_free_message(&msg);

	msg->message = message;
	msg->data = data;
	msg->data2 = data2;
	msg->data3 = data3;
	msg->data_ptr = dataPointer;
	msg->ref_count = targetCPUs;
	msg->flags = flags;
	msg->done = 0;
	msg->proc_bitmap = cpuMask;

	if ((!self && targetCPUs == 1) || (self && targetCPUs == 2)) {
		// stick it in the appropriate cpu's mailbox
		prepend_message(gCPU[firstNonCurrentCPU].cpu_msg, msg);

		arch_smp_send_ici(firstNonCurrentCPU);

		if (self) {
			// invoke for ourselves
			invoke_smp_msg(msg, currentCPU, NULL);
			finish_message_processing(currentCPU, msg, MAILBOX_LOCAL);
		}
	} else {
		bool broadcast = (!self && targetCPUs == sNumCPUs - 1)
			|| (self && targetCPUs == sNumCPUs);

		// stick it in the broadcast mailbox
		acquire_read_spinlock_nocheck(&sBroadcastMessageSpinlock);
		prepend_message(sBroadcastMessages, msg);
		release_read_spinlock(&sBroadcastMessageSpinlock);

		atomic_add(&sBroadcastMessageCounter, 1);
		for (int32 i = 0; i < sNumCPUs; i++) {
			if (!cpuMask.GetBit(i))
				atomic_add(&gCPU[i].ici_counter, 1);
		}

		if (broadcast) {
			arch_smp_send_broadcast_ici();
		} else {
			CPUSet sendMask = cpuMask;
			sendMask.ClearBit(currentCPU);
			arch_smp_send_multicast_ici(sendMask);
		}
	}

	if ((flags & SMP_MSG_FLAG_SYNC) != 0) {
		// wait for the other cpus to finish processing it
		// the interrupt handler will ref count it to <0
		// if the message is sync after it has removed it from the mailbox
		uint32 syncSpins = 0;
		bigtime_t syncStart = 0;
		while (msg->done == 0) {
			if ((++syncSpins & 0xfffff) == 0)
				diag_spin_check(syncStart, "sync ICI", msg, msg->done);
			process_all_pending_ici(currentCPU);
			cpu_wait(&msg->done, 1);
		}

		// for SYNC messages, it's our responsibility to put it
		// back into the free list
		return_free_message(msg);
	} else if (self) {
		// if broadcast, make sure this CPU has processed the message at least
		process_all_pending_ici(currentCPU);
	}

	restore_interrupts(state);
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

	int32 targetCPUs = 0;
	for (int32 i = 0; i < sNumCPUs; i++) {
		if (cpuMask.GetBit(i))
			targetCPUs++;
	}

	if (targetCPUs == 0) {
		panic("smp_multicast_ici_interrupts_disabled(): 0 CPU mask");
		return;
	}

	struct smp_msg *msg;
	find_free_message_interrupts_disabled(currentCPU, &msg);

	msg->message = message;
	msg->data = data;
	msg->data2 = data2;
	msg->data3 = data3;
	msg->data_ptr = dataPointer;
	msg->ref_count = targetCPUs;
	msg->flags = flags;
	msg->done = 0;
	msg->proc_bitmap = cpuMask;

	bool self = cpuMask.GetBit(currentCPU);
	bool broadcast = (!self && targetCPUs == sNumCPUs - 1)
		|| (self && targetCPUs == sNumCPUs);

	TRACE("smp_multicast_ici_interrupts_disabled %" B_PRId32 ": inserting msg %p "
		"into broadcast mbox\n", currentCPU, msg);

	// stick it in the appropriate cpu's mailbox
	acquire_write_spinlock_nocheck(&sBroadcastMessageSpinlock);
	msg->next = sBroadcastMessages;
	sBroadcastMessages = msg;
	release_write_spinlock(&sBroadcastMessageSpinlock);

	atomic_add(&sBroadcastMessageCounter, 1);
	for (int32 i = 0; i < sNumCPUs; i++) {
		if (!cpuMask.GetBit(i))
			atomic_add(&gCPU[i].ici_counter, 1);
	}

	if (broadcast) {
		arch_smp_send_broadcast_ici();
	} else {
		CPUSet sendMask = cpuMask;
		sendMask.ClearBit(currentCPU);
		arch_smp_send_multicast_ici(sendMask);
	}

	TRACE("smp_multicast_ici_interrupts_disabled %" B_PRId32 ": sent interrupt\n",
		currentCPU);

	if ((flags & SMP_MSG_FLAG_SYNC) != 0) {
		// wait for the other cpus to finish processing it
		// the interrupt handler will ref count it to <0
		// if the message is sync after it has removed it from the mailbox
		TRACE("smp_multicast_ici_interrupts_disabled %" B_PRId32 ": waiting for "
			"ack\n", currentCPU);

		uint32 syncSpins = 0;
		bigtime_t syncStart = 0;
		while (msg->done == 0) {
			if ((++syncSpins & 0xfffff) == 0)
				diag_spin_check(syncStart, "sync ICI", msg, msg->done);
			process_all_pending_ici(currentCPU);
			cpu_wait(&msg->done, 1);
		}

		TRACE("smp_multicast_ici_interrupts_disabled %" B_PRId32 ": returning "
			"message to free list\n", currentCPU);

		// for SYNC messages, it's our responsibility to put it
		// back into the free list
		return_free_message(msg);
	} else if (self) {
		// make sure this CPU has processed the message at least
		process_all_pending_ici(currentCPU);
	}

	TRACE("smp_multicast_ici_interrupts_disabled: done\n");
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
// #334 diagnosis: what the watch reports also goes straight to the disk,
// past the file system in the air/OS partition, through the SSD driver's
// polled write (gEmergencyDiskWrite), which needs neither the syslog daemon
// nor the I/O scheduler.
extern "C" {
status_t (*gEmergencyDiskWrite)(off_t offset, phys_addr_t physical,
	size_t length) = NULL;
}
static const off_t kDumpOffset = (off_t)(89056006 + 1048576) * 4096;
static const size_t kDumpSlotSize = 128 * 1024;
static bool sDumpQuiet;
static char* sDumpBuffer;
static phys_addr_t sDumpPhysical;
static size_t sDumpLength;


static void
watch_printf(const char* format, ...)
{
	char line[512];
	va_list args;
	va_start(args, format);
	vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	if (!sDumpQuiet)
		dprintf("%s", line);
	if (sDumpBuffer == NULL)
		return;
	size_t length = strlen(line);
	if (sDumpLength + length >= kDumpSlotSize - 1)
		return;
	memcpy(sDumpBuffer + sDumpLength, line, length);
	sDumpLength += length;
}


static void
watch_dump_init()
{
	void* address;
	area_id area = create_area("ici watch dump", &address, B_ANY_KERNEL_ADDRESS,
		kDumpSlotSize, B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (area < 0)
		return;
	physical_entry entry;
	if (get_memory_map(address, B_PAGE_SIZE, &entry, 1) != B_OK)
		return;
	sDumpPhysical = entry.address;
	sDumpBuffer = (char*)address;
}


static void
watch_dump_begin()
{
	if (sDumpBuffer == NULL)
		return;
	memset(sDumpBuffer, 0, kDumpSlotSize);
	sDumpLength = 0;
	watch_printf("I334DUMP rtc %" B_PRIu32 " uptime %" B_PRId64 "\n",
		(uint32)real_time_clock(), system_time());
}


static void
watch_dump_write(int32 slot)
{
	if (sDumpBuffer == NULL || gEmergencyDiskWrite == NULL) {
		if (!sDumpQuiet)
			dprintf("smp: no disk for the dump\n");
		return;
	}
	size_t length = (sDumpLength + 4095) & ~(size_t)4095;
	if (length == 0)
		length = 4096;
	status_t status = B_OK;
	for (size_t done = 0; done < length && status == B_OK; done += 4096) {
		status = gEmergencyDiskWrite(kDumpOffset + slot * kDumpSlotSize
			+ done, sDumpPhysical + done, 4096);
	}
	if (!sDumpQuiet)
		dprintf("smp: dump slot %" B_PRId32 ": %s\n", slot, strerror(status));
	else {
		watch_printf("DIAG (the write before: %s, %" B_PRIuSIZE " bytes)\n",
			strerror(status), length);
	}
}


#ifdef __aarch64__
extern "C" void arm64_diag_validate_map(VMTranslationMap* map,
	void (*print)(const char*, ...));
extern "C" void arm64_diag_walk(VMTranslationMap* map, addr_t va,
	void (*print)(const char*, ...));
extern "C" void arm64_dump_exception_records(int32 cpu,
	void (*print)(const char*, ...));
#endif


static void
dump_stuck_stack(int32 cpu, Thread* thread)
{
	addr_t self = (addr_t)&dump_stuck_stack;
	addr_t low = self > 0x400000 ? self - 0x400000 : 0;
	addr_t high = self + 0x400000;
	watch_printf("smp: CPU %" B_PRId32 ": kernel stack of thread %" B_PRId32
		" %#" B_PRIxADDR " - %#" B_PRIxADDR ", this function at %#"
		B_PRIxADDR "\n", cpu, thread->id, thread->kernel_stack_base,
		thread->kernel_stack_top, self);

	char line[256];
	int32 length = 0;
	int32 found = 0;
	VMTranslationMap* kernelMap = VMAddressSpace::Kernel()->TranslationMap();
	for (addr_t page = thread->kernel_stack_base;
			page < thread->kernel_stack_top; page += B_PAGE_SIZE) {
		phys_addr_t physical = 0;
		uint32 flags = 0;
		status_t status = kernelMap->QueryInterrupt(page, &physical, &flags);
		watch_printf("smp: stack page %#" B_PRIxADDR ": %s, physical %#"
			B_PRIxPHYSADDR ", flags %#" B_PRIx32 "\n", page, strerror(status),
			physical, flags);
		if (status != B_OK || (flags & PAGE_PRESENT) == 0)
			continue;
	}
	for (addr_t address = thread->kernel_stack_base;
			address + sizeof(addr_t) <= thread->kernel_stack_top && found < 96;
			address += sizeof(addr_t)) {
		if ((address & (B_PAGE_SIZE - 1)) == 0) {
			phys_addr_t physical = 0;
			uint32 flags = 0;
			if (kernelMap->QueryInterrupt(address, &physical, &flags) != B_OK
				|| (flags & PAGE_PRESENT) == 0) {
				address += B_PAGE_SIZE - sizeof(addr_t);
				continue;
			}
		}
		addr_t value = *(addr_t*)address;
		if (value < low || value >= high || (value & 3) != 0)
			continue;
		found++;
		length += snprintf(line + length, sizeof(line) - length, " %#"
			B_PRIxADDR "@%#" B_PRIxADDR, value,
			thread->kernel_stack_top - address);
		if (length > 200) {
			watch_printf("smp: stack:%s\n", line);
			length = 0;
		}
	}
	if (length > 0)
		watch_printf("smp: stack:%s\n", line);
}


/*!	The ICI watch: a thread that looks four times a second for a CPU whose
	mailbox has held a message for a second (an ICI that did not arrive,
	or a CPU that does not take interrupts any more) and for the pool of
	messages running low, which hangs every sender (they wait for a free
	message with interrupts off). It says so in the syslog and sends the
	CPU's interrupt again, without another message.
*/
static int32 __attribute__((unused))
ici_watch(void*)
{
	int32 seen[SMP_MAX_CPUS] = {};
	int32 reports = 0;
	int32 lowReports = 0;

	// on the boot CPU, which takes the device interrupts when they are
	// not spread ("irq_routing false"): the syslog has to reach the disk
	{
		Thread* self = thread_get_current_thread();
		CPUSet mask;
		mask.SetBit(0);
		InterruptsSpinLocker schedulerLocker(self->scheduler_lock);
		self->cpumask = mask;
	}
	while (smp_get_current_cpu() != 0)
		snooze(10000);
	thread_pin_to_current_cpu(thread_get_current_thread());
	dprintf("smp: the ICI watch runs on CPU %" B_PRId32 "\n",
		smp_get_current_cpu());

	// #334 diagnosis: the SoC watchdog as a probe of this thread's life.
	// Petted every round; once a CPU has been stuck for 20 s it is no
	// longer petted, so a reset some 30 s after a hang means the watch saw
	// it, one some 10 s after means the watch itself stopped.
	bool armed = false;
	bool dumpTested = false;
	watch_dump_init();
	int32 stuckRounds = 0;
	int32 heldFor[SMP_MAX_CPUS] = {};
	for (;;) {
		snooze(250000);
		if (!armed)
			armed = hardware_watchdog_arm(10000000) == B_OK;
		if (!dumpTested && gEmergencyDiskWrite != NULL
			&& system_time() > 60000000) {
			dumpTested = true;
			watch_dump_begin();
			watch_printf("smp: the watch's dump works\n");
			watch_dump_write(4);
		}
		if (armed && stuckRounds < 80)
			hardware_watchdog_pet();
		bool anyStuck = false;
		for (int32 i = 0; i < sNumCPUs; i++) {
			if (atomic_pointer_get(&gCPU[i].cpu_msg) != NULL) {
				if (++heldFor[i] >= 8)
					anyStuck = true;
			} else
				heldFor[i] = 0;
		}
		if (anyStuck)
			stuckRounds++;
		else if (stuckRounds < 80)
			stuckRounds = 0;
		for (int32 i = 0; i < sNumCPUs; i++) {
			struct smp_msg* msg = atomic_pointer_get(&gCPU[i].cpu_msg);
			if (msg == NULL || gCPU[i].disabled) {
				seen[i] = 0;
				continue;
			}
			if (++seen[i] < 4)
				continue;
			seen[i] = 0;

			Thread* running = gCPU[i].running_thread;
			if (reports++ < 100 || reports % 1000 == 0) {
				bool full = reports <= 3 || reports % 5 == 0;
				if (full)
					watch_dump_begin();
				watch_printf("smp: CPU %" B_PRId32 " has not taken its ICI "
					"messages for a second (first: %" B_PRId32 ", flags %#"
					B_PRIx32 "), %" B_PRId32 " free; it runs thread %" B_PRId32
					" (%s), invoke_scheduler %d; sending its interrupt again (%"
					B_PRId32 ")\n", i, msg->message, msg->flags,
					atomic_get(&sFreeMessageCount),
					running != NULL ? running->id : -1,
					running != NULL ? running->name : "?",
					(int)gCPU[i].invoke_scheduler, reports);
				if (full) {
					if (running != NULL) {
						watch_printf("smp: thread %" B_PRId32 " state %d cpu %p"
							" in_kernel %d team %" B_PRId32 " flags %#" B_PRIx32
							" stack %#" B_PRIxADDR "\n", running->id,
							(int)running->state, running->cpu,
							(int)running->in_kernel, running->team != NULL
								? running->team->id : -1, running->flags,
							(addr_t)running->arch_info.regs[12]);
#ifdef __aarch64__
						iframe_stack& frames = running->arch_info.iframes;
						int32 count = frames.index;
						watch_printf("smp: thread %" B_PRId32 ": %" B_PRId32
							" iframes\n", running->id, count);
						for (int32 k = count - 1; k >= 0 && k >= count - 4
								&& k < IFRAME_TRACE_DEPTH; k--) {
							iframe* f = frames.frames[k];
							if (f == NULL)
								continue;
							watch_printf("smp:  iframe %" B_PRId32 ": elr %#"
								B_PRIx64 " spsr %#" B_PRIx64 " esr %#" B_PRIx64
								" far %#" B_PRIx64 " sp %#" B_PRIx64 " lr %#"
								B_PRIx64 " x0 %#" B_PRIx64 "\n", k, f->elr,
								f->spsr, f->esr, f->far, f->sp, f->lr, f->x[0]);
						}
#endif
						dump_stuck_stack(i, running);
					}
#ifdef __aarch64__
					for (int32 j = 0; j < sNumCPUs; j++) {
						Thread* other = gCPU[j].running_thread;
						watch_printf("smp: CPU %" B_PRId32 " runs %" B_PRId32
							" (%s), message %p\n", j,
							other != NULL ? other->id : -1,
							other != NULL ? other->name : "?",
							atomic_pointer_get(&gCPU[j].cpu_msg));
						arm64_dump_exception_records(j, &watch_printf);
					}
#endif
					watch_dump_write(reports <= 3 ? reports - 1 : 3);
				}
				if (reports == 6 && !gCPU[i].disabled) {
					dprintf("smp: taking CPU %" B_PRId32 " out of the "
						"scheduler\n", i);
					cpu_status state = disable_interrupts();
					scheduler_set_cpu_enabled(i, false);
					restore_interrupts(state);
					dprintf("smp: CPU %" B_PRId32 " is out\n", i);
				}
			}
			if (i != smp_get_current_cpu()) {
				cpu_status state = disable_interrupts();
				arch_smp_send_ici(i);
				restore_interrupts(state);
			}
		}

		int32 free = atomic_get(&sFreeMessageCount);
		if (free < sNumCPUs && (lowReports++ < 100 || lowReports % 1000 == 0)) {
			dprintf("smp: only %" B_PRId32 " ICI messages free\n", free);
		}
	}
	return 0;
}


/*!	#334 diagnosis: everything the CPUs show of themselves, to the disk
	(slot 5), once: from panic() and from a CPU that has spun on a lock or
	on a synchronous ICI for 1.5 s. Runs with interrupts off, on a CPU that
	may be the only one left: no dprintf(), no lock but the SSD driver's.
*/
static int32 sDiagDumped;
static int32 sDiagFocusCPU = -1;

static void smp_diag_dump_slot(int32 dumpIndex, const char* format,
	va_list args);


extern "C" void
smp_diag_dump_va(const char* format, va_list args)
{
	int32 dumpIndex = atomic_add(&sDiagDumped, 1);
	atomic_set(&sDiagDumpedPublic, 1);
	if (dumpIndex >= 2)
		return;
	smp_diag_dump_slot(dumpIndex, format, args);
}


extern "C" void
smp_diag_dump_spin(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	smp_diag_dump_slot(2, format, args);
	va_end(args);
}


static int32 sDumpBufferBusy;


static void
smp_diag_dump_slot(int32 dumpIndex, const char* format, va_list args)
{
	if (sDumpBuffer == NULL)
		return;
	bigtime_t waitStart = system_time();
	while (atomic_test_and_set(&sDumpBufferBusy, 1, 0) != 0) {
		if (system_time() - waitStart > 3000000)
			break;
		cpu_pause();
	}
	// the reset's time says how far this got: 30 s after the hang when
	// nothing reached the disk, 60 s when the dump did
	if (dumpIndex == 0)
		hardware_watchdog_arm(30000000);
	cpu_status state = disable_interrupts();
	sDumpQuiet = true;
	watch_dump_begin();

	char message[256];
	vsnprintf(message, sizeof(message), format, args);
	int32 self = smp_get_current_cpu();
	Thread* current = thread_get_current_thread();
	watch_printf("DIAG on CPU %" B_PRId32 " (thread %" B_PRId32 " %s): %s\n",
		self, current != NULL ? current->id : -1,
		current != NULL ? current->name : "?", message);
	// what is known so far, first
	watch_dump_write(5 + dumpIndex);
	watch_printf("DIAG kernel: smp_diag_dump_va at %p\n", &smp_diag_dump_va);

	// this CPU's calls, by the frame pointers
	addr_t fp = (addr_t)__builtin_frame_address(0);
	for (int k = 0; k < 40 && fp != 0; k++) {
		if (current != NULL && (fp < current->kernel_stack_base
				|| fp + 16 > current->kernel_stack_top)) {
			break;
		}
		addr_t* frame = (addr_t*)fp;
		watch_printf("DIAG  frame %d: lr %#" B_PRIxADDR "\n", k, frame[1]);
		fp = frame[0];
	}
	watch_dump_write(5 + dumpIndex);

	for (int32 j = 0; j < sNumCPUs; j++) {
		Thread* other = gCPU[j].running_thread;
		watch_printf("DIAG CPU %" B_PRId32 " runs %" B_PRId32 " (%s), "
			"message %p, invoke_scheduler %d\n", j,
			other != NULL ? other->id : -1, other != NULL ? other->name : "?",
			atomic_pointer_get(&gCPU[j].cpu_msg),
			(int)gCPU[j].invoke_scheduler);
#ifdef __aarch64__
		arm64_dump_exception_records(j, &watch_printf);
		if (other != NULL) {
			watch_printf("DIAG  thread %" B_PRId32 " waits: type %" B_PRIu32
				" object %p\n", other->id, other->wait.type,
				other->wait.object);
			if (other->wait.type == THREAD_BLOCK_TYPE_CONDITION_VARIABLE
				&& IS_KERNEL_ADDRESS(other->wait.object)) {
				ConditionVariable* v = (ConditionVariable*)other->wait.object;
				watch_printf("DIAG  variable %p: lock %#" B_PRIx32 " entries %"
					B_PRId32 " type %p\n", v, v->DiagLockValue(),
					v->DiagEntriesCount(), v->ObjectType());
			}
			iframe_stack& frames = other->arch_info.iframes;
			int32 count = frames.index;
			for (int32 k = count - 1; k >= 0 && k >= count - 3
					&& k < IFRAME_TRACE_DEPTH; k--) {
				iframe* f = frames.frames[k];
				if (f == NULL)
					continue;
				watch_printf("DIAG  iframe %" B_PRId32 ": elr %#" B_PRIx64
					" spsr %#" B_PRIx64 " esr %#" B_PRIx64 " far %#" B_PRIx64
					" lr %#" B_PRIx64 "\n", k, f->elr, f->spsr, f->esr,
					f->far, f->lr);
			}
		}
#endif
	}
	watch_dump_write(5 + dumpIndex);
	if (sDiagFocusCPU >= 0 && sDiagFocusCPU < sNumCPUs) {
		Thread* other = gCPU[sDiagFocusCPU].running_thread;
		if (other != NULL) {
			watch_printf("DIAG thread %" B_PRId32 " %p: state %d"
				" cpu %p (CPU %" B_PRId32 " is %p) previous_cpu %p team %p (%"
				B_PRId32 ") flags %#" B_PRIx32 " in_kernel %d stack %#"
				B_PRIxADDR " - %#" B_PRIxADDR " saved sp %#" B_PRIx64 "\n",
				other->id, other, (int)other->state,
				other->cpu, sDiagFocusCPU, &gCPU[sDiagFocusCPU],
				other->previous_cpu, other->team,
				other->team != NULL ? other->team->id : -1, other->flags,
				(int)other->in_kernel, other->kernel_stack_base,
				other->kernel_stack_top, other->arch_info.regs[12]);
			watch_dump_write(5 + dumpIndex);
#ifdef __aarch64__
			iframe_stack& frames = other->arch_info.iframes;
			if (frames.index > 0 && frames.index <= IFRAME_TRACE_DEPTH) {
				iframe* f = frames.frames[frames.index - 1];
				watch_printf("DIAG thread %" B_PRId32 " iframe: x0 %#" B_PRIx64
					" x1 %#" B_PRIx64 " x2 %#" B_PRIx64 " x3 %#" B_PRIx64
					" sp %#" B_PRIx64 " elr %#" B_PRIx64 "\n", other->id,
					f->x[0], f->x[1], f->x[2], f->x[3], f->sp, f->elr);
				Team* team = other->team;
				if (team != NULL && team != team_get_kernel_team()
					&& team->address_space != NULL) {
					VMTranslationMap* map
						= team->address_space->TranslationMap();
					arm64_diag_walk(map, f->x[0], &watch_printf);
					arm64_diag_walk(map, f->x[1], &watch_printf);
					arm64_diag_walk(map, f->sp, &watch_printf);
					arm64_diag_walk(map, f->elr, &watch_printf);
					watch_dump_write(5 + dumpIndex);
					arm64_diag_validate_map(map, &watch_printf);
				}
			}
			watch_dump_write(5 + dumpIndex);
#endif
			{
				// the raw words around where it last stopped
				addr_t top = other->kernel_stack_top;
				addr_t from = (addr_t)other->arch_info.regs[12];
				if (from < other->kernel_stack_base || from >= top)
					from = top - 0x1000;
				from = (from - 0x800) & ~(addr_t)31;
				if (from < other->kernel_stack_base)
					from = other->kernel_stack_base;
				VMTranslationMap* kernelMap
					= VMAddressSpace::Kernel()->TranslationMap();
				for (addr_t a = from; a < top; a += 32) {
					if ((a & (B_PAGE_SIZE - 1)) == 0 || a == from) {
						phys_addr_t physical;
						uint32 flags = 0;
						if (kernelMap->QueryInterrupt(a, &physical, &flags)
								!= B_OK || (flags & PAGE_PRESENT) == 0) {
							a = ((a + B_PAGE_SIZE) & ~(addr_t)(B_PAGE_SIZE - 1))
								- 32;
							continue;
						}
					}
					uint64* w = (uint64*)a;
					watch_printf("RAW %" B_PRIxADDR ": %" B_PRIx64 " %" B_PRIx64
						" %" B_PRIx64 " %" B_PRIx64 "\n", top - a, w[0], w[1],
						w[2], w[3]);
				}
				watch_dump_write(5 + dumpIndex);
			}
			dump_stuck_stack(sDiagFocusCPU, other);
		}
	}
	watch_dump_write(5 + dumpIndex);
	if (dumpIndex == 0)
		hardware_watchdog_arm(60000000);
	sDumpQuiet = false;
	atomic_set(&sDumpBufferBusy, 0);
	restore_interrupts(state);
}


extern "C" void
smp_diag_dump(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	smp_diag_dump_va(format, args);
	va_end(args);
}


/*!	#334 diagnosis: a watch on two CPUs (one of each cluster). Every
	100 ms it sends each other CPU an ICI that does nothing (when its
	mailbox is empty) and looks whether the last one was taken; a CPU that
	has not taken one for a second is reported (smp_diag_dump(), to the
	disk), again 3 and 10 s later. Either watch pets the SoC watchdog
	(10 s): a machine whose watches both stopped resets.
*/
static void
diag_noop(void*, int)
{
}


static int32
diag_watch(void* data)
{
	int32 cpu = (int32)(addr_t)data;
	{
		Thread* self = thread_get_current_thread();
		CPUSet mask;
		mask.SetBit(cpu);
		InterruptsSpinLocker schedulerLocker(self->scheduler_lock);
		self->cpumask = mask;
	}
	while (smp_get_current_cpu() != cpu)
		snooze(10000);
	thread_pin_to_current_cpu(thread_get_current_thread());
	dprintf("smp: diag watch on CPU %" B_PRId32 "\n", cpu);
	if (cpu == 0)
		watch_dump_init();
	else {
		while (sDumpBuffer == NULL)
			snooze(100000);
	}

	int32 heldFor[SMP_MAX_CPUS] = {};
	bigtime_t firstReport = 0;
	int32 reports = 0;
	bool dumpTested = cpu != 0;
	for (int32 round = 0;; round++) {
		snooze(100000);
		if (atomic_get(&sDiagDumpedPublic) == 0)
			hardware_watchdog_arm(10000000);
		if (!dumpTested && gEmergencyDiskWrite != NULL
			&& system_time() > 60000000) {
			dumpTested = true;
			watch_dump_begin();
			watch_printf("smp: the watch's dump works\n");
			watch_dump_write(4);
		}
		for (int32 i = 0; i < sNumCPUs; i++) {
			if (i == cpu || gCPU[i].disabled)
				continue;
			if (atomic_pointer_get(&gCPU[i].cpu_msg) != NULL) {
				heldFor[i]++;
				continue;
			}
			heldFor[i] = 0;
			smp_send_ici(i, SMP_MSG_CALL_FUNCTION, 0, 0, 0,
				(void*)&diag_noop, SMP_MSG_FLAG_ASYNC);
		}
		for (int32 i = 0; i < sNumCPUs; i++) {
			if (heldFor[i] < 10)
				continue;
			bigtime_t now = system_time();
			if (firstReport == 0)
				firstReport = now;
			if ((reports == 0) || (reports == 1 && now - firstReport > 3000000)
				|| (reports == 2 && now - firstReport > 10000000)) {
				reports++;
				Thread* running = gCPU[i].running_thread;
				sDiagFocusCPU = i;
				smp_diag_dump("watch on CPU %" B_PRId32 ": CPU %" B_PRId32
					" has not taken an ICI for %" B_PRId32 " ms; it runs "
					"thread %" B_PRId32 " (%s) (report %" B_PRId32 ")", cpu, i,
					heldFor[i] * 100, running != NULL ? running->id : -1,
					running != NULL ? running->name : "?", reports);
			}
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
	wanted = true;	// #334 diagnosis build
#ifdef __aarch64__
	{
		// #334 diagnosis: LSE atomics for the kernel's own atomic functions
		// when the kernel settings say "arm64_lse_atomics true"
		extern bool __aarch64_have_lse_atomics;
		void* kernelSettings = load_driver_settings("kernel");
		bool lse = kernelSettings != NULL && get_driver_boolean_parameter(
			kernelSettings, "arm64_lse_atomics", false, true);
		if (kernelSettings != NULL)
			unload_driver_settings(kernelSettings);
		uint64 isar0;
		asm volatile("mrs %0, ID_AA64ISAR0_EL1" : "=r"(isar0));
		if (lse && ((isar0 >> 20) & 0xf) >= 2)
			__aarch64_have_lse_atomics = true;
		dprintf("smp: kernel atomics: %s (ISAR0 %#" B_PRIx64 ")\n",
			__aarch64_have_lse_atomics ? "LSE" : "LL/SC", isar0);
	}
#endif
	if (!wanted)
		return;
	dprintf("smp: ICI watch on\n");
	thread_id thread = spawn_kernel_thread(&diag_watch, "diag watch 0",
		B_URGENT_PRIORITY, (void*)(addr_t)0);
	if (thread >= 0)
		resume_thread(thread);
	thread = spawn_kernel_thread(&diag_watch, "diag watch",
		B_URGENT_PRIORITY, (void*)(addr_t)(sNumCPUs - 1));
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

		struct smp_msg* messages;
		size_t size = ROUNDUP(sNumCPUs * MSG_ALLOCATE_PER_CPU * sizeof(smp_msg), B_PAGE_SIZE);
		area_id area = create_area("smp ici msgs", (void**)&messages, B_ANY_KERNEL_ADDRESS,
			size, B_FULL_LOCK, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		if (area < 0) {
			panic("error creating smp msgs");
			return area;
		}
		memset((void*)messages, 0, size);

		for (size_t i = 0; i < (size / sizeof(smp_msg)); i++) {
			struct smp_msg* msg = &messages[i];
			msg->next = sFreeMessages;
			sFreeMessages = msg;
			sFreeMessageCount++;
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

