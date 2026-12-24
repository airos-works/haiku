/*
 * Copyright 2013, Paweł Dziepak, pdziepak@quarnos.org.
 * Copyright 2011, Michael Lotz, mmlr@mlotz.ch.
 * Copyright 2002-2010, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001-2002, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */


#include <interrupts.h>

#include <stdio.h>
#include <algorithm>
#include <stdlib.h>
#include <string.h>

#include <arch/debug_console.h>
#include <arch/int.h>
#include <boot/kernel_args.h>
#include <elf.h>
#include <kscheduler.h>
#include <load_tracking.h>
#include <util/AutoLock.h>
#include <util/atomic.h>
#include <smp.h>

#include "kernel_debug_config.h"


//#define TRACE_INT
#ifdef TRACE_INT
#	define TRACE(x) dprintf x
#else
#	define TRACE(x) ;
#endif


struct io_handler {
	struct io_handler	*next;
	interrupt_handler	func;
	void				*data;
	bool				use_enable_counter;
	bool				no_handled_info;
#if DEBUG_INTERRUPTS
	int64				handled_count;
#endif
};

#if DEBUG_INTERRUPTS
struct CACHE_LINE_ALIGN cpu_interrupt_counts {
	int64				handled;
	int64				unhandled;
};
#endif

struct io_vector {
	struct io_handler	*handler_list;
	spinlock			vector_lock;
	int32				enable_count;
	bool				no_lock_vector;
	bool				allocated;
		// reserved or allocated, see reserve_io_interrupt_vectors()
	interrupt_type		type;

	spinlock			load_lock;
	bigtime_t			last_measure_time;
	bigtime_t			last_measure_active;
	int32				load;

	irq_assignment*		assigned_cpu;
		// this vector's own assignment, or that of the first vector of the
		// range allocate_io_interrupt_vectors() handed out with it
	irq_assignment		assignment;

#if DEBUG_INTERRUPTS
	int64				handled_count;
	int64				unhandled_count;
	int					trigger_count;
	int					ignored_count;

	cpu_interrupt_counts*	cpu_counts;
		// by CPU, instead of the above for a per-CPU vector
#endif
};

static int32 sLastCPU;

static io_vector sVectors[NUM_IO_VECTORS];
static mutex sIOInterruptVectorAllocationLock
	= MUTEX_INITIALIZER("io_interrupt_vector_allocation");

#ifndef NUM_EXTENDED_IO_VECTORS
#	define NUM_EXTENDED_IO_VECTORS	0
#endif

#if NUM_EXTENDED_IO_VECTORS > 0
// Vectors past the static table, from EXTENDED_IO_VECTOR_BASE on (arm64:
// the GICv3 LPIs, which keep their INTIDs). Few of them are ever used, and
// only on machines with an ITS, so a static table for all of them would be
// wired memory wasted everywhere (2 MiB on arm64). Their state comes in
// blocks that reserve_io_interrupt_vectors() allocates. A block is never
// freed, so that io_interrupt_handler() can look it up without a lock.
static const int32 kExtendedVectorBlockSize = 32;
static io_vector* sExtendedVectorBlocks[
	NUM_EXTENDED_IO_VECTORS / kExtendedVectorBlockSize];
#endif


/*!	Whether each CPU has the vector for itself: the interrupts between CPUs and
	those of the local timer. All CPUs run them at once, all the time, so their
	handling must not write to anything the CPUs share.
*/
static inline bool
is_per_cpu_vector(const io_vector* vector)
{
	return vector->no_lock_vector && (vector->type == INTERRUPT_TYPE_ICI
		|| vector->type == INTERRUPT_TYPE_LOCAL_IRQ);
}


/*!	The state of interrupt vector \a vector, NULL if there is none: it is
	out of range, or an extended vector no one reserved.
*/
static inline io_vector*
get_io_vector(int32 vector)
{
	if (vector >= 0 && vector < NUM_IO_VECTORS)
		return &sVectors[vector];

#if NUM_EXTENDED_IO_VECTORS > 0
	int32 index = vector - EXTENDED_IO_VECTOR_BASE;
	if (index >= 0 && index < NUM_EXTENDED_IO_VECTORS) {
		io_vector* block = atomic_pointer_get(
			&sExtendedVectorBlocks[index / kExtendedVectorBlockSize]);
		if (block != NULL)
			return &block[index % kExtendedVectorBlockSize];
	}
#endif

	return NULL;
}


/*!	The first vector after \a vector that has state, -1 if there is none.
	Pass -1 to get the first one.
*/
static int32
next_io_vector(int32 vector)
{
	vector++;
	if (vector < NUM_IO_VECTORS)
		return vector;

#if NUM_EXTENDED_IO_VECTORS > 0
	if (vector < EXTENDED_IO_VECTOR_BASE)
		vector = EXTENDED_IO_VECTOR_BASE;
	while (vector < EXTENDED_IO_VECTOR_BASE + NUM_EXTENDED_IO_VECTORS) {
		if (get_io_vector(vector) != NULL)
			return vector;
		// skip the rest of the block that is not there
		vector += kExtendedVectorBlockSize
			- (vector - EXTENDED_IO_VECTOR_BASE) % kExtendedVectorBlockSize;
	}
#endif

	return -1;
}


/*!	Leaves \a vector's "allocated" and "assigned_cpu" alone: the static
	table is zeroed memory, and on x86 the PIC reserves its vectors before
	interrupts_init_post_vm() initializes the table.
*/
static void
init_io_vector(io_vector& vector, int32 number)
{
	B_INITIALIZE_SPINLOCK(&vector.vector_lock);
	vector.enable_count = 0;
	vector.no_lock_vector = false;
	vector.type = INTERRUPT_TYPE_UNKNOWN;

	B_INITIALIZE_SPINLOCK(&vector.load_lock);
	vector.last_measure_time = 0;
	vector.last_measure_active = 0;
	vector.load = 0;

#if DEBUG_INTERRUPTS
	vector.handled_count = 0;
	vector.unhandled_count = 0;
	vector.trigger_count = 0;
	vector.ignored_count = 0;
	vector.cpu_counts = NULL;
#endif
	vector.handler_list = NULL;

	vector.assignment.irq = number;
	vector.assignment.count = 1;
	vector.assignment.handlers_count = 0;
	vector.assignment.load = 0;
	vector.assignment.cpu = -1;
}


/*!	Makes sure that the vectors \a startVector to \a startVector + \a count
	- 1 have their state: the static ones always do, extended ones get the
	blocks they are in. The caller holds sIOInterruptVectorAllocationLock.
*/
static status_t
create_io_vectors(int32 count, int32 startVector)
{
	if (count < 0 || startVector < 0)
		return B_BAD_VALUE;
	if (count == 0)
		return B_OK;
	if (startVector < NUM_IO_VECTORS)
		return count <= NUM_IO_VECTORS - startVector ? B_OK : B_BAD_VALUE;

#if NUM_EXTENDED_IO_VECTORS > 0
	int32 index = startVector - EXTENDED_IO_VECTOR_BASE;
	if (index < 0 || count > NUM_EXTENDED_IO_VECTORS - index)
		return B_BAD_VALUE;

	for (int32 block = index / kExtendedVectorBlockSize;
			block <= (index + count - 1) / kExtendedVectorBlockSize; block++) {
		if (sExtendedVectorBlocks[block] != NULL)
			continue;

		io_vector* vectors = (io_vector*)malloc(
			sizeof(io_vector) * kExtendedVectorBlockSize);
		if (vectors == NULL)
			return B_NO_MEMORY;
		memset(vectors, 0, sizeof(io_vector) * kExtendedVectorBlockSize);
		for (int32 i = 0; i < kExtendedVectorBlockSize; i++) {
			init_io_vector(vectors[i], EXTENDED_IO_VECTOR_BASE
				+ block * kExtendedVectorBlockSize + i);
		}

		// publish it complete
		atomic_pointer_set(&sExtendedVectorBlocks[block], vectors);
	}
	return B_OK;
#else
	return B_BAD_VALUE;
#endif
}


#if DEBUG_INTERRUPTS
static int
dump_int_statistics(int argc, char **argv)
{
	for (int32 i = next_io_vector(-1); i >= 0; i = next_io_vector(i)) {
		io_vector& vector = *get_io_vector(i);
		struct io_handler *io;

		if (!B_SPINLOCK_IS_LOCKED(&vector.vector_lock)
			&& vector.enable_count == 0
			&& vector.handled_count == 0
			&& vector.unhandled_count == 0
			&& vector.handler_list == NULL)
			continue;

		int64 handledCount = vector.handled_count;
		int64 unhandledCount = vector.unhandled_count;
		if (vector.cpu_counts != NULL) {
			for (int32 cpu = 0; cpu < smp_get_num_cpus(); cpu++) {
				handledCount += vector.cpu_counts[cpu].handled;
				unhandledCount += vector.cpu_counts[cpu].unhandled;
			}
		}

		kprintf("int %3" B_PRId32 ", enabled %" B_PRId32 ", handled %8" B_PRId64
			", unhandled %8" B_PRId64 "%s%s\n", i, vector.enable_count,
			handledCount, unhandledCount,
			B_SPINLOCK_IS_LOCKED(&vector.vector_lock) ? ", ACTIVE" : "",
			vector.handler_list == NULL ? ", no handler" : "");

		for (io = vector.handler_list; io != NULL; io = io->next) {
			const char *symbol, *imageName;
			bool exactMatch;

			status_t error = elf_debug_lookup_symbol_address((addr_t)io->func,
				NULL, &symbol, &imageName, &exactMatch);
			if (error == B_OK && exactMatch) {
				if (strchr(imageName, '/') != NULL)
					imageName = strrchr(imageName, '/') + 1;

				int length = 4 + strlen(imageName);
				kprintf("   %s:%-*s (%p)", imageName, 45 - length, symbol,
					io->func);
			} else
				kprintf("\t\t\t\t\t   func %p", io->func);

			kprintf(", data %p, handled ", io->data);
			if (io->no_handled_info)
				kprintf("<unknown>\n");
			else if (vector.cpu_counts != NULL)
				kprintf("%8" B_PRId64 "\n", handledCount);
			else
				kprintf("%8" B_PRId64 "\n", io->handled_count);
		}

		kprintf("\n");
	}
	return 0;
}
#endif


static int
dump_int_load(int argc, char** argv)
{
	static const char* typeNames[]
		= { "exception", "irq", "local irq", "syscall", "ici", "unknown" };

	for (int32 i = next_io_vector(-1); i >= 0; i = next_io_vector(i)) {
		io_vector& vector = *get_io_vector(i);
		if (!B_SPINLOCK_IS_LOCKED(&vector.vector_lock)
			&& vector.handler_list == NULL
			&& vector.enable_count == 0)
			continue;

		kprintf("int %3" B_PRId32 ", type %s, enabled %" B_PRId32 ", load %"
			B_PRId32 "%%", i, typeNames[min_c(vector.type,
					INTERRUPT_TYPE_UNKNOWN)],
			vector.enable_count,
			vector.assigned_cpu != NULL ? vector.assigned_cpu->load / 10 : 0);

		if (vector.type == INTERRUPT_TYPE_IRQ) {
			ASSERT(vector.assigned_cpu != NULL);

			if (vector.assigned_cpu->cpu != -1)
				kprintf(", cpu %" B_PRId32, vector.assigned_cpu->cpu);
			else
				kprintf(", cpu -");
		}

		if (B_SPINLOCK_IS_LOCKED(&vector.vector_lock))
			kprintf(", ACTIVE");
		kprintf("\n");
	}

	return 0;
}


//	#pragma mark - private kernel API


bool
interrupts_enabled(void)
{
	return arch_int_are_interrupts_enabled();
}


status_t
interrupts_init(kernel_args* args)
{
	TRACE(("interrupts_init: entry\n"));

	return arch_int_init(args);
}


status_t
interrupts_init_post_vm(kernel_args* args)
{
	/* initialize the vector list */
	for (int32 i = 0; i < NUM_IO_VECTORS; i++)
		init_io_vector(sVectors[i], i);

#if DEBUG_INTERRUPTS
	add_debugger_command("ints", &dump_int_statistics,
		"list interrupt statistics");
#endif

	add_debugger_command("int_load", &dump_int_load,
		"list interrupt usage statistics");

	return arch_int_init_post_vm(args);
}


status_t
interrupts_init_io(kernel_args* args)
{
	return arch_int_init_io(args);
}


status_t
interrupts_init_post_device_manager(kernel_args* args)
{
	return arch_int_init_post_device_manager(args);
}


static void
update_int_load(io_vector& vector)
{
	if (!try_acquire_spinlock(&vector.load_lock))
		return;

	int32 oldLoad = vector.load;
	compute_load(vector.last_measure_time, vector.last_measure_active,
		vector.load, system_time());

	// The vector can have been freed since its handlers ran: the vector lock
	// isn't held here. free_io_interrupt_vectors() clears assigned_cpu with
	// the load lock held, so it can't change under us.
	if (oldLoad != vector.load && vector.assigned_cpu != NULL)
		atomic_add(&vector.assigned_cpu->load, vector.load - oldLoad);

	release_spinlock(&vector.load_lock);
}


/*!	io_interrupt_handler() for a per-CPU vector: no locks, no load tracking (it
	is there to move vectors to other CPUs), and counters by CPU. */
static int
per_cpu_interrupt_handler(io_vector* vector, interrupt_trigger_mode triggerMode,
	bigtime_t start)
{
	int status = B_UNHANDLED_INTERRUPT;
	bool handled = false;

	for (io_handler* io = vector->handler_list; io != NULL; io = io->next) {
		status = io->func(io->data);
		if (status != B_UNHANDLED_INTERRUPT) {
			handled = true;
			if (triggerMode == B_LEVEL_TRIGGERED)
				break;
		}
	}

	ASSERT_PRINT(!are_interrupts_enabled(),
		"interrupts enabled after calling handlers for vector %" B_PRId32,
		vector->assignment.irq);

	cpu_ent* cpu = get_cpu_struct();

#if DEBUG_INTERRUPTS
	if (vector->cpu_counts != NULL) {
		cpu_interrupt_counts& counts = vector->cpu_counts[cpu->cpu_num];
		if (handled)
			counts.handled++;
		else
			counts.unhandled++;
	}
#endif

	cpu->interrupt_time += system_time() - start;

	if (triggerMode == B_LEVEL_TRIGGERED)
		return status;
	return handled ? B_HANDLED_INTERRUPT : B_UNHANDLED_INTERRUPT;
}


/*!	Actually process an interrupt via the handlers registered for that
	vector (IRQ).
*/
int
io_interrupt_handler(int vector, interrupt_trigger_mode triggerMode)
{
	int status = B_UNHANDLED_INTERRUPT;
	struct io_handler* io;
	bool handled = false;

	bigtime_t start = system_time();

	io_vector* ioVector = get_io_vector(vector);
	if (ioVector == NULL) {
		dprintf("unhandled io interrupt %d\n", vector);
		return B_UNHANDLED_INTERRUPT;
	}

	// exceptions and syscalls have their own handlers
	ASSERT(ioVector->type != INTERRUPT_TYPE_EXCEPTION
		&& ioVector->type != INTERRUPT_TYPE_SYSCALL);

	if (is_per_cpu_vector(ioVector) && ioVector->handler_list != NULL)
		return per_cpu_interrupt_handler(ioVector, triggerMode, start);

	SpinLocker vectorLocker(ioVector->vector_lock, false, !ioVector->no_lock_vector);

#if !DEBUG_INTERRUPTS
	// The list can be empty at this place
	if (ioVector->handler_list == NULL) {
		dprintf("unhandled io interrupt %d\n", vector);
		return B_UNHANDLED_INTERRUPT;
	}
#endif

	// For level-triggered interrupts, we actually handle the return
	// value (ie. B_HANDLED_INTERRUPT) to decide whether or not we
	// want to call another interrupt handler.
	// For edge-triggered interrupts, however, we always need to call
	// all handlers, as multiple interrupts cannot be identified. We
	// still make sure the return code of this function will issue
	// whatever the driver thought would be useful.

	for (io = ioVector->handler_list; io != NULL; io = io->next) {
		status = io->func(io->data);

#if DEBUG_INTERRUPTS
		if (status != B_UNHANDLED_INTERRUPT) {
			if (vectorLocker.IsLocked())
				io->handled_count++;
			else
				atomic_add64(&io->handled_count, 1);
		}
#endif
		if (triggerMode == B_LEVEL_TRIGGERED && status != B_UNHANDLED_INTERRUPT)
			break;

		if (status == B_HANDLED_INTERRUPT || status == B_INVOKE_SCHEDULER)
			handled = true;
	}

	ASSERT_PRINT(!are_interrupts_enabled(),
		"interrupts enabled after calling handlers for vector %d", vector);

#if DEBUG_INTERRUPTS
	// Handlers on a no-lock vector can run concurrently. Serialize the
	// accounting window and its reset after the handlers have returned.
	vectorLocker.Lock();
	ioVector->trigger_count++;
	if (status != B_UNHANDLED_INTERRUPT || handled) {
		ioVector->handled_count++;
	} else {
		ioVector->unhandled_count++;
		ioVector->ignored_count++;
	}

	if (ioVector->trigger_count > 10000) {
		if (ioVector->ignored_count > 9900) {
			struct io_handler *last = ioVector->handler_list;
			while (last && last->next)
				last = last->next;

			if (last != NULL && last->no_handled_info) {
				// we have an interrupt handler installed that does not
				// know whether or not it has actually handled the interrupt,
				// so this unhandled count is inaccurate and we can't just
				// disable
			} else {
				if (ioVector->handler_list == NULL
					|| ioVector->handler_list->next == NULL) {
					// this interrupt vector is not shared, disable it
					ioVector->enable_count = -100;
					arch_int_disable_io_interrupt(vector);
					dprintf("Disabling unhandled io interrupt %d\n", vector);
				} else {
					// this is a shared interrupt vector, we cannot just disable it
					dprintf("More than 99%% interrupts of vector %d are unhandled\n",
						vector);
				}
			}
		}

		ioVector->trigger_count = 0;
		ioVector->ignored_count = 0;
	}
#endif

	vectorLocker.Unlock();

	SpinLocker loadLocker(ioVector->load_lock);
	bigtime_t deltaTime = system_time() - start;
	ioVector->last_measure_active += deltaTime;
	loadLocker.Unlock();

	cpu_ent* cpu = get_cpu_struct();
	if (ioVector->type == INTERRUPT_TYPE_IRQ
		|| ioVector->type == INTERRUPT_TYPE_ICI
		|| ioVector->type == INTERRUPT_TYPE_LOCAL_IRQ) {
		cpu->interrupt_time += deltaTime;
		if (ioVector->type == INTERRUPT_TYPE_IRQ)
			cpu->irq_time += deltaTime;
	}

	update_int_load(*ioVector);

	if (triggerMode == B_LEVEL_TRIGGERED)
		return status;

	// edge triggered return value

	if (handled)
		return B_HANDLED_INTERRUPT;

	return B_UNHANDLED_INTERRUPT;
}


//	#pragma mark - public API


#undef disable_interrupts
#undef restore_interrupts


cpu_status
disable_interrupts(void)
{
	return arch_int_disable_interrupts();
}


void
restore_interrupts(cpu_status status)
{
	arch_int_restore_interrupts(status);
}


/*!	The capacity of the CPUs that new interrupts go to where they are not
	all alike (big.LITTLE, hybrid x86): the fastest in low latency mode, so
	that the fastest devices are not served by the slowest cores, the
	slowest in power saving mode. 0 when they are all alike or the
	architecture cannot tell.
*/
static uint32
preferred_capacity()
{
	uint32 lowest = UINT32_MAX;
	uint32 highest = 0;
	for (int32 i = 0; i < smp_get_num_cpus(); i++) {
		if (gCPU[i].disabled)
			continue;
		lowest = std::min(lowest, gCPU[i].capacity);
		highest = std::max(highest, gCPU[i].capacity);
	}
	if (lowest == 0 || lowest >= highest)
		return 0;
	return _user_get_scheduler_mode() == SCHEDULER_MODE_POWER_SAVING
		? lowest : highest;
}


/*!	The next enabled CPU, round robin over the topology so that interrupts
	are spread over packages and cores first, among the CPUs of the
	preferred capacity.
*/
static
uint32 assign_cpu(void)
{
	uint32 capacity = preferred_capacity();
	int32 tries = 4 * smp_get_num_cpus();
	const cpu_topology_node* node;
	while (true) {
		int32 nextID = atomic_add(&sLastCPU, 1);
		node = get_cpu_topology();

		while (node->level != CPU_TOPOLOGY_SMT) {
			int levelSize = node->children_count;
			node = node->children[nextID % levelSize];
			nextID /= levelSize;
		}

		if (gCPU[node->id].disabled)
			continue;
		if (capacity == 0 || gCPU[node->id].capacity == capacity || --tries <= 0)
			break;
	}

	return node->id;
}


/*!	Install a handler to be called when an interrupt is triggered
	for the given interrupt number with \a data as the argument.
*/
status_t
install_io_interrupt_handler(int32 vector, interrupt_handler handler, void *data,
	uint32 flags)
{
	struct io_handler *io = NULL;
	cpu_status state;

	io_vector* ioVector = get_io_vector(vector);
	if (ioVector == NULL)
		return B_BAD_VALUE;

	io = (struct io_handler *)malloc(sizeof(struct io_handler));
	if (io == NULL)
		return B_NO_MEMORY;

#if DEBUG_INTERRUPTS
	if ((ioVector->type == INTERRUPT_TYPE_ICI
			|| ioVector->type == INTERRUPT_TYPE_LOCAL_IRQ)
		&& (flags & B_NO_LOCK_VECTOR) != 0 && ioVector->cpu_counts == NULL) {
		// (never freed: a vector like that is not given back. Without it
		// there are just no numbers.)
		size_t size = sizeof(cpu_interrupt_counts) * smp_get_num_cpus();
		void* counts = memalign(CACHE_LINE_SIZE, size);
		if (counts != NULL) {
			memset(counts, 0, size);
			ioVector->cpu_counts = (cpu_interrupt_counts*)counts;
		}
	}
#endif

	arch_debug_remove_interrupt_handler(vector);
		// There might be a temporary debug interrupt installed on this
		// vector that should be removed now.

	io->func = handler;
	io->data = data;
	io->use_enable_counter = (flags & B_NO_ENABLE_COUNTER) == 0;
	io->no_handled_info = (flags & B_NO_HANDLED_INFO) != 0;
#if DEBUG_INTERRUPTS
	io->handled_count = 0LL;
#endif

	// Disable the interrupts, get the spinlock for this irq only
	// and then insert the handler
	state = disable_interrupts();
	acquire_spinlock(&ioVector->vector_lock);

	// Initial attempt to balance IRQs, the scheduler will correct this
	// if some cores end up being overloaded.
	if (ioVector->type == INTERRUPT_TYPE_IRQ
		&& ioVector->handler_list == NULL
		&& ioVector->assigned_cpu->cpu == -1) {

		int32 cpuID = assign_cpu();
		cpuID = arch_int_assign_to_cpu(vector, cpuID);
		ioVector->assigned_cpu->cpu = cpuID;

		cpu_ent* cpu = &gCPU[cpuID];
		SpinLocker _(cpu->irqs_lock);
		atomic_add(&ioVector->assigned_cpu->handlers_count, 1);
		cpu->irqs.Add(ioVector->assigned_cpu);
	}

	if ((flags & B_NO_HANDLED_INFO) != 0
		&& ioVector->handler_list != NULL) {
		// The driver registering this interrupt handler doesn't know
		// whether or not it actually handled the interrupt after the
		// handler returns. This is incompatible with shared interrupts
		// as we'd potentially steal interrupts from other handlers
		// resulting in interrupt storms. Therefore we enqueue this interrupt
		// handler as the very last one, meaning all other handlers will
		// get their go at any interrupt first.
		struct io_handler *last = ioVector->handler_list;
		while (last->next)
			last = last->next;

		io->next = NULL;
		last->next = io;
	} else {
		// A normal interrupt handler, just add it to the head of the list.
		io->next = ioVector->handler_list;
		ioVector->handler_list = io;
	}

	// If B_NO_ENABLE_COUNTER is set, we're being asked to not alter
	// whether the interrupt should be enabled or not
	if (io->use_enable_counter) {
		if (ioVector->enable_count++ == 0)
			arch_int_enable_io_interrupt(vector);
	}

	// If B_NO_LOCK_VECTOR is specified this is a vector that is not supposed
	// to have multiple handlers and does not require locking of the vector
	// when entering the handler. For example this is used by internally
	// registered interrupt handlers like for handling local APIC interrupts
	// that may run concurently on multiple CPUs. Locking with a spinlock
	// would in that case defeat the purpose as it would serialize calling the
	// handlers in parallel on different CPUs.
	if (flags & B_NO_LOCK_VECTOR)
		ioVector->no_lock_vector = true;

	release_spinlock(&ioVector->vector_lock);

	restore_interrupts(state);

	return B_OK;
}


/*!	Remove a previously installed interrupt handler */
status_t
remove_io_interrupt_handler(int32 vector, interrupt_handler handler, void *data)
{
	status_t status = B_BAD_VALUE;
	struct io_handler *io = NULL;
	struct io_handler *last = NULL;
	cpu_status state;

	io_vector* ioVector = get_io_vector(vector);
	if (ioVector == NULL)
		return B_BAD_VALUE;

	/* lock the structures down so it is not modified while we search */
	state = disable_interrupts();
	acquire_spinlock(&ioVector->vector_lock);

	/* loop through the available handlers and try to find a match.
	 * We go forward through the list but this means we start with the
	 * most recently added handlers.
	 */
	for (io = ioVector->handler_list; io != NULL; io = io->next) {
		/* we have to match both function and data */
		if (io->func == handler && io->data == data) {
			if (last != NULL)
				last->next = io->next;
			else
				ioVector->handler_list = io->next;

			// Check if we need to disable the interrupt
			if (io->use_enable_counter && --ioVector->enable_count == 0)
				arch_int_disable_io_interrupt(vector);

			status = B_OK;
			break;
		}

		last = io;
	}

	if (ioVector->handler_list == NULL
		&& ioVector->type == INTERRUPT_TYPE_IRQ
		&& ioVector->assigned_cpu != NULL
		&& ioVector->assigned_cpu->handlers_count > 0) {

		int32 oldHandlersCount
			= atomic_add(&ioVector->assigned_cpu->handlers_count, -1);

		if (oldHandlersCount == 1) {
			int32 oldCPU;
			SpinLocker locker;
			cpu_ent* cpu;

			do {
				locker.Unlock();

				oldCPU = ioVector->assigned_cpu->cpu;

				ASSERT(oldCPU != -1);
				cpu = &gCPU[oldCPU];

				locker.SetTo(cpu->irqs_lock, false);
			} while (ioVector->assigned_cpu->cpu != oldCPU);

			ioVector->assigned_cpu->cpu = -1;
			cpu->irqs.Remove(ioVector->assigned_cpu);
		}
	}

	release_spinlock(&ioVector->vector_lock);
	restore_interrupts(state);

	// if the handler could be found and removed, we still have to free it
	if (status == B_OK)
		free(io);

	return status;
}


/*	Mark \a count contigous interrupts starting at \a startVector as in use.
	This will prevent them from being allocated by others. Only use this when
	the reserved range is hardwired to the given vector, otherwise allocate
	vectors using allocate_io_interrupt_vectors() instead.
	A range may also lie in the extended vectors (EXTENDED_IO_VECTOR_BASE and
	up, where the architecture has them): their state is allocated here.
*/
status_t
reserve_io_interrupt_vectors(int32 count, int32 startVector, interrupt_type type)
{
	MutexLocker locker(&sIOInterruptVectorAllocationLock);

	if (startVector >= 0 && startVector < NUM_IO_VECTORS
		&& count > NUM_IO_VECTORS - startVector) {
		// Only what fits: writing past the static table would overwrite
		// whatever follows it.
		dprintf("reserve_io_interrupt_vectors: vectors %" B_PRId32 " to %"
			B_PRId32 " are past the last one, %d\n", NUM_IO_VECTORS,
			startVector + count - 1, NUM_IO_VECTORS - 1);
		count = NUM_IO_VECTORS - startVector;
	}

	status_t status = create_io_vectors(count, startVector);
	if (status != B_OK) {
		dprintf("reserve_io_interrupt_vectors: cannot reserve %" B_PRId32
			" vectors starting from %" B_PRId32 ": %s\n", count, startVector,
			strerror(status));
		return status;
	}

	for (int32 i = 0; i < count; i++) {
		if (get_io_vector(startVector + i)->allocated) {
			panic("reserved interrupt vector range %" B_PRId32 "-%" B_PRId32 " overlaps already "
				"allocated vector %" B_PRId32, startVector, startVector + count - 1,
				startVector + i);
			return B_BUSY;
		}
	}

	for (int32 i = 0; i < count; i++) {
		io_vector& vector = *get_io_vector(startVector + i);
		vector.type = type;
		vector.assigned_cpu = &vector.assignment;
		vector.assignment.count = 1;
		vector.allocated = true;
	}

	dprintf("reserve_io_interrupt_vectors: reserved %" B_PRId32 " vectors starting "
		"from %" B_PRId32 "\n", count, startVector);
	return B_OK;
}


/*!	Allocate \a count contiguous interrupt vectors. The vectors are allocated
	as available so that they do not overlap with any other reserved vector.
	The first vector to be used is returned in \a startVector on success.
*/
status_t
allocate_io_interrupt_vectors(int32 count, int32 *startVector,
	interrupt_type type)
{
	MutexLocker locker(&sIOInterruptVectorAllocationLock);

	// from the static table only: extended vectors are hardwired ones
	int32 vector = 0;
	bool runFound = true;
	for (int32 i = 0; i < NUM_IO_VECTORS - (count - 1); i++) {
		if (sVectors[i].allocated)
			continue;

		vector = i;
		runFound = true;
		for (uint16 j = 1; j < count; j++) {
			if (sVectors[i + j].allocated) {
				runFound = false;
				i += j;
				break;
			}
		}

		if (runFound)
			break;
	}

	if (!runFound) {
		dprintf("found no free vectors to allocate %" B_PRId32 " io interrupts\n", count);
		return B_NO_MEMORY;
	}

	for (int32 i = 0; i < count; i++) {
		sVectors[vector + i].type = type;
		sVectors[vector + i].assigned_cpu = &sVectors[vector].assignment;
		sVectors[vector + i].allocated = true;
	}

	sVectors[vector].assignment.irq = vector;
	sVectors[vector].assignment.count = count;

	*startVector = vector;
	dprintf("allocate_io_interrupt_vectors: allocated %" B_PRId32 " vectors starting "
		"from %" B_PRId32 "\n", count, vector);
	return B_OK;
}


/*!	Free/unreserve interrupt vectors previously allocated with the
	{reserve|allocate}_io_interrupt_vectors() functions. The \a count and
	\a startVector can be adjusted from the allocation calls to partially free
	a vector range.
*/
void
free_io_interrupt_vectors(int32 count, int32 startVector)
{
	for (int32 i = 0; i < count; i++) {
		if (get_io_vector(startVector + i) == NULL) {
			panic("invalid start vector %" B_PRId32 " or count %" B_PRId32
				" supplied to free_io_interrupt_vectors\n", startVector, count);
			return;
		}
	}

	dprintf("free_io_interrupt_vectors: freeing %" B_PRId32 " vectors starting "
		"from %" B_PRId32 "\n", count, startVector);

	MutexLocker locker(sIOInterruptVectorAllocationLock);
	for (int32 i = 0; i < count; i++) {
		io_vector& vector = *get_io_vector(startVector + i);
		if (!vector.allocated) {
			panic("io interrupt vector %" B_PRId32 " was not allocated\n",
				startVector + i);
		}

		InterruptsSpinLocker vectorLocker(vector.vector_lock);
		if (vector.assigned_cpu != NULL && vector.assigned_cpu->cpu != -1) {
			panic("freeing io interrupt vector %" B_PRId32 " that is still asigned to a "
				"cpu", startVector + i);
			continue;
		}

		// An interrupt that came in just before its handler was removed can
		// still be updating the load of this vector, without the vector lock.
		SpinLocker loadLocker(vector.load_lock);
		vector.assigned_cpu = NULL;
		loadLocker.Unlock();
		vector.allocated = false;
	}
}


void
assign_io_interrupt_to_cpu(int32 vector, int32 newCPU)
{
	io_vector* ioVector = get_io_vector(vector);
	ASSERT(ioVector != NULL && ioVector->type == INTERRUPT_TYPE_IRQ);
	if (ioVector == NULL)
		return;

	int32 oldCPU = ioVector->assigned_cpu->cpu;

	if (newCPU == -1)
		newCPU = assign_cpu();

	if (newCPU == oldCPU)
		return;

	ASSERT(oldCPU != -1);
	cpu_ent* cpu = &gCPU[oldCPU];

	SpinLocker locker(cpu->irqs_lock);
	ASSERT(ioVector->assigned_cpu->cpu == oldCPU);
	ioVector->assigned_cpu->cpu = -1;
	cpu->irqs.Remove(ioVector->assigned_cpu);
	locker.Unlock();

	newCPU = arch_int_assign_to_cpu(vector, newCPU);
	ioVector->assigned_cpu->cpu = newCPU;
	cpu = &gCPU[newCPU];
	locker.SetTo(cpu->irqs_lock, false);
	cpu->irqs.Add(ioVector->assigned_cpu);
}
