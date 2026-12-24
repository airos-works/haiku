/*
 * Copyright 2002-2011, Haiku. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */


/*! Policy info for timers */


#include <timer.h>

#include <malloc.h>
#include <string.h>

#include <OS.h>

#include <arch/timer.h>
#include <boot/kernel_args.h>
#include <cpu.h>
#include <debug.h>
#include <elf.h>
#include <real_time_clock.h>
#include <smp.h>
#include <thread.h>
#include <util/AutoLock.h>


// The scheduled timers of a CPU are in a heap (each entry has four children):
// adding and removing one takes a few steps, however many there are. The entries
// have the times with them, so that only the timers that move are touched.
// While a timer is in the heap its "next" is not a pointer, but the index of its
// entry, so that cancel_timer() finds it. (The structure is public, there is no
// room for more in it.)
// The heap does not grow, as timers are added with interrupts disabled. In the
// unlikely case that it is full, timers go to a sorted list instead.
struct timer_entry {
	bigtime_t		time;
	timer*			event;
};

static const int32 kMaxHeapTimers = 1024;

struct CACHE_LINE_ALIGN per_cpu_timer_data {
	spinlock		lock;
	timer*			current_event;
	int32			hook_count;
						// incremented before and after each hook: odd while one
						// is being executed
	int32			heap_count;
	timer_entry*	heap;
	timer*			overflow_events;
	bigtime_t		real_time_offset;
};

static per_cpu_timer_data sPerCPU[SMP_MAX_CPUS];


//#define TRACE_TIMER
#ifdef TRACE_TIMER
#	define TRACE(x) dprintf x
#else
#	define TRACE(x) ;
#endif


/*!	Sets the hardware timer to the given absolute time.

	\param scheduleTime The absolute system time for the timer expiration.
	\param now The current system time.
*/
static void
set_hardware_timer(bigtime_t scheduleTime, bigtime_t now)
{
	arch_timer_set_hardware_timer(scheduleTime > now ? scheduleTime - now : 0);
}


/*!	Sets the hardware timer to the given absolute time.

	\param scheduleTime The absolute system time for the timer expiration.
*/
static inline void
set_hardware_timer(bigtime_t scheduleTime)
{
	set_hardware_timer(scheduleTime, system_time());
}


static inline void
set_heap_entry(per_cpu_timer_data& cpuData, int32 index,
	const timer_entry& entry)
{
	cpuData.heap[index] = entry;
	entry.event->next = (timer*)(addr_t)index;
}


/*!	Puts \a entry at \a index, or as far above it as it has to be. */
static void
move_heap_entry_up(per_cpu_timer_data& cpuData, int32 index, timer_entry entry)
{
	while (index > 0) {
		const int32 parent = (index - 1) / 4;
		if (cpuData.heap[parent].time <= entry.time)
			break;

		set_heap_entry(cpuData, index, cpuData.heap[parent]);
		index = parent;
	}
	set_heap_entry(cpuData, index, entry);
}


/*!	Puts \a entry at \a index, or as far below it as it has to be. */
static void
move_heap_entry_down(per_cpu_timer_data& cpuData, int32 index,
	timer_entry entry)
{
	while (true) {
		const int32 firstChild = index * 4 + 1;
		const int32 end = min_c(firstChild + 4, cpuData.heap_count);
		if (firstChild >= end)
			break;

		int32 child = firstChild;
		for (int32 i = firstChild + 1; i < end; i++) {
			if (cpuData.heap[i].time < cpuData.heap[child].time)
				child = i;
		}
		if (entry.time <= cpuData.heap[child].time)
			break;

		set_heap_entry(cpuData, index, cpuData.heap[child]);
		index = child;
	}
	set_heap_entry(cpuData, index, entry);
}


/*!	Schedules the event for its schedule_time. The CPU's data must be locked. */
static void
add_event(per_cpu_timer_data& cpuData, timer* event)
{
	if (cpuData.heap_count < kMaxHeapTimers) {
		timer_entry entry = { (bigtime_t)event->schedule_time, event };
		move_heap_entry_up(cpuData, cpuData.heap_count++, entry);
		return;
	}

	timer** link = &cpuData.overflow_events;
	while (*link != NULL && (*link)->schedule_time < event->schedule_time)
		link = &(*link)->next;
	event->next = *link;
	*link = event;
}


/*!	The event that is due first, NULL if there is none. The CPU's data must be
	locked. */
static inline timer*
first_event(per_cpu_timer_data& cpuData)
{
	timer* overflowEvent = cpuData.overflow_events;
	if (cpuData.heap_count == 0)
		return overflowEvent;
	if (overflowEvent != NULL
		&& (bigtime_t)overflowEvent->schedule_time < cpuData.heap[0].time) {
		return overflowEvent;
	}
	return cpuData.heap[0].event;
}


/*!	Removes the event, if it is scheduled on this CPU. The CPU's data must be
	locked.
	\return \c false, if it is not.
*/
static bool
remove_event(per_cpu_timer_data& cpuData, timer* event)
{
	// Anything can be in "next", if the event is not scheduled.
	const addr_t index = (addr_t)event->next;
	if (index < (addr_t)cpuData.heap_count
		&& cpuData.heap[index].event == event) {
		// the last one takes its place
		const timer_entry last = cpuData.heap[--cpuData.heap_count];
		if (last.event != event) {
			if (index > 0 && last.time < cpuData.heap[(index - 1) / 4].time)
				move_heap_entry_up(cpuData, index, last);
			else
				move_heap_entry_down(cpuData, index, last);
		}
		event->next = NULL;
		return true;
	}

	for (timer** link = &cpuData.overflow_events; *link != NULL;
			link = &(*link)->next) {
		if (*link == event) {
			*link = event->next;
			event->next = NULL;
			return true;
		}
	}
	return false;
}


/*!	Adjusts the event's time to a changed real time clock, if it depends on it.
	\return \c false, if it does not.
*/
static bool
adjust_real_time_event(timer* event, bigtime_t timeDiff)
{
	// check whether it's an absolute real-time timer
	uint32 flags = event->flags;
	if ((flags & ~B_TIMER_FLAGS) != B_ONE_SHOT_ABSOLUTE_TIMER
		|| (flags & B_TIMER_REAL_TIME_BASE) == 0) {
		return false;
	}

	bigtime_t oldTime = event->schedule_time;
	event->schedule_time += timeDiff;

	// handle over-/underflows
	if (timeDiff >= 0) {
		if (event->schedule_time < oldTime)
			event->schedule_time = B_INFINITE_TIMEOUT;
	} else {
		if (event->schedule_time < 0)
			event->schedule_time = 0;
	}
	return true;
}


static void
per_cpu_real_time_clock_changed(void*, int cpu)
{
	per_cpu_timer_data& cpuData = sPerCPU[cpu];
	SpinLocker cpuDataLocker(cpuData.lock);

	bigtime_t realTimeOffset = rtc_boot_time();
	if (realTimeOffset == cpuData.real_time_offset)
		return;

	// The real time offset has changed. We need to update all affected
	// timers.
	bigtime_t timeDiff = cpuData.real_time_offset - realTimeOffset;
	cpuData.real_time_offset = realTimeOffset;

	bool changed = false;
	for (int32 i = 0; i < cpuData.heap_count; i++) {
		timer* event = cpuData.heap[i].event;
		if (adjust_real_time_event(event, timeDiff)) {
			cpuData.heap[i].time = event->schedule_time;
			changed = true;
		}
	}
	if (changed) {
		// make it a heap again
		for (int32 i = (cpuData.heap_count + 2) / 4 - 1; i >= 0; i--)
			move_heap_entry_down(cpuData, i, cpuData.heap[i]);
	}

	// Take the affected ones out of the list first, then add them again.
	timer* affectedTimers = NULL;
	timer** link = &cpuData.overflow_events;
	while (timer* event = *link) {
		if (!adjust_real_time_event(event, timeDiff)) {
			link = &event->next;
			continue;
		}

		*link = event->next;
		event->next = affectedTimers;
		affectedTimers = event;
	}
	while (timer* event = affectedTimers) {
		affectedTimers = event->next;
		add_event(cpuData, event);
		changed = true;
	}

	if (changed)
		set_hardware_timer(first_event(cpuData)->schedule_time);
}


// #pragma mark - debugging


static void
dump_timer(timer* event)
{
	kprintf("  [%9lld] %p: ", (long long)event->schedule_time, event);
	if ((event->flags & ~B_TIMER_FLAGS) == B_PERIODIC_TIMER)
		kprintf("periodic %9lld, ", (long long)event->period);
	else
		kprintf("one shot,           ");

	kprintf("flags: %#x, user data: %p, callback: %p  ",
		event->flags, event->user_data, event->hook);

	// look up and print the hook function symbol
	const char* symbol;
	const char* imageName;
	bool exactMatch;

	status_t error = elf_debug_lookup_symbol_address(
		(addr_t)event->hook, NULL, &symbol, &imageName, &exactMatch);
	if (error == B_OK && exactMatch) {
		if (const char* slash = strchr(imageName, '/'))
			imageName = slash + 1;

		kprintf("   %s:%s", imageName, symbol);
	}

	kprintf("\n");
}


static int
dump_timers(int argc, char** argv)
{
	int32 cpuCount = smp_get_num_cpus();
	for (int32 i = 0; i < cpuCount; i++) {
		kprintf("CPU %" B_PRId32 ":\n", i);

		per_cpu_timer_data& cpuData = sPerCPU[i];
		if (first_event(cpuData) == NULL) {
			kprintf("  no timers scheduled\n");
			continue;
		}

		// in the order of their times: each time the first one after the last
		// one printed (the index decides, if the times are the same)
		bigtime_t lastTime = INT64_MIN;
		int32 lastIndex = -1;
		for (int32 k = 0; k < cpuData.heap_count; k++) {
			int32 next = -1;
			for (int32 j = 0; j < cpuData.heap_count; j++) {
				const bigtime_t time = cpuData.heap[j].time;
				if ((time > lastTime || (time == lastTime && j > lastIndex))
					&& (next < 0 || time < cpuData.heap[next].time)) {
					next = j;
				}
			}
			if (next < 0)
				break;

			dump_timer(cpuData.heap[next].event);
			lastTime = cpuData.heap[next].time;
			lastIndex = next;
		}

		for (timer* event = cpuData.overflow_events; event != NULL;
				event = event->next) {
			dump_timer(event);
		}
	}

	kprintf("current time: %lld\n", (long long)system_time());

	return 0;
}


// #pragma mark - kernel-private


status_t
timer_init(kernel_args* args)
{
	TRACE(("timer_init: entry\n"));

	const size_t heapSize = sizeof(timer_entry) * kMaxHeapTimers;
	uint8* heaps = (uint8*)memalign(CACHE_LINE_SIZE,
		heapSize * smp_get_num_cpus());
	if (heaps == NULL)
		panic("timer_init(): no memory");
	for (int32 i = 0; i < smp_get_num_cpus(); i++)
		sPerCPU[i].heap = (timer_entry*)(heaps + i * heapSize);

	if (arch_init_timer(args) != B_OK)
		panic("arch_init_timer() failed");

	add_debugger_command_etc("timers", &dump_timers, "List all timers",
		"\n"
		"Prints a list of all scheduled timers.\n", 0);

	return B_OK;
}


void
timer_init_post_rtc(void)
{
	bigtime_t realTimeOffset = rtc_boot_time();

	int32 cpuCount = smp_get_num_cpus();
	for (int32 i = 0; i < cpuCount; i++)
		sPerCPU[i].real_time_offset = realTimeOffset;
}


void
timer_real_time_clock_changed()
{
	call_all_cpus(&per_cpu_real_time_clock_changed, NULL);
}


int32
timer_interrupt()
{
	per_cpu_timer_data& cpuData = sPerCPU[smp_get_current_cpu()];
	int32 rc = B_HANDLED_INTERRUPT;

	TRACE(("timer_interrupt: time %" B_PRIdBIGTIME ", cpu %" B_PRId32 "\n",
		system_time(), smp_get_current_cpu()));

	spinlock* spinlock = &cpuData.lock;
	acquire_spinlock(spinlock);

	timer* event = first_event(cpuData);
	while (event != NULL && (bigtime_t)event->schedule_time <= system_time()) {
		// this event needs to happen
		int mode = event->flags;

		remove_event(cpuData, event);
		cpuData.current_event = event;
		atomic_add(&cpuData.hook_count, 1);

		release_spinlock(spinlock);

		TRACE(("timer_interrupt: calling hook %p for event %p\n", event->hook,
			event));

		// call the callback
		// note: if the event is not periodic, it is ok
		// to delete the event structure inside the callback
		if (event->hook)
			rc = event->hook(event);

		atomic_add(&cpuData.hook_count, 1);

		acquire_spinlock(spinlock);

		if ((mode & ~B_TIMER_FLAGS) == B_PERIODIC_TIMER
				&& cpuData.current_event != NULL) {
			// we need to adjust it and add it back to the list
			event->schedule_time += event->period;

			// If the new schedule time is a full interval or more in the past,
			// skip ticks.
			bigtime_t now = system_time();
			if (now >= event->schedule_time + event->period) {
				// pick the closest tick in the past
				event->schedule_time = now
					- (now - event->schedule_time) % event->period;
			}

			add_event(cpuData, event);
		}

		cpuData.current_event = NULL;
		event = first_event(cpuData);
	}

	// setup the next hardware timer
	if (event != NULL)
		set_hardware_timer(event->schedule_time);

	release_spinlock(spinlock);

	return rc;
}


// #pragma mark - public API


status_t
add_timer(timer* event, timer_hook hook, bigtime_t period, int32 flags)
{
	const bigtime_t currentTime = system_time();

	if (event == NULL || hook == NULL || period < 0)
		return B_BAD_VALUE;

	TRACE(("add_timer: event %p\n", event));

	// compute the schedule time
	if ((flags & B_TIMER_USE_TIMER_STRUCT_TIMES) == 0) {
		bigtime_t scheduleTime = period;
		if ((flags & ~B_TIMER_FLAGS) != B_ONE_SHOT_ABSOLUTE_TIMER)
			scheduleTime += currentTime;
		event->schedule_time = (int64)scheduleTime;
		event->period = period;
	}

	event->hook = hook;
	event->flags = flags;

	InterruptsLocker interruptsLocker;
	const int currentCPU = smp_get_current_cpu();
	per_cpu_timer_data& cpuData = sPerCPU[currentCPU];
	SpinLocker locker(&cpuData.lock);

	// If the timer is an absolute real-time base timer, convert the schedule
	// time to system time.
	if ((flags & ~B_TIMER_FLAGS) == B_ONE_SHOT_ABSOLUTE_TIMER
			&& (flags & B_TIMER_REAL_TIME_BASE) != 0) {
		if (event->schedule_time > cpuData.real_time_offset)
			event->schedule_time -= cpuData.real_time_offset;
		else
			event->schedule_time = 0;
	}

	add_event(cpuData, event);
	event->cpu = currentCPU;

	// if it is the first one now, set the hardware timer
	if (event == first_event(cpuData))
		set_hardware_timer(event->schedule_time, currentTime);

	return B_OK;
}


bool
cancel_timer(timer* event)
{
	TRACE(("cancel_timer: event %p\n", event));

	InterruptsLocker _;

	// lock the right CPU spinlock
	int cpu = event->cpu;
	SpinLocker spinLocker;
	while (true) {
		if (cpu >= SMP_MAX_CPUS)
			return false;

		spinLocker.SetTo(sPerCPU[cpu].lock, false);
		if (cpu == event->cpu)
			break;

		// cpu field changed while we were trying to lock
		spinLocker.Unlock();
		cpu = event->cpu;
	}

	per_cpu_timer_data& cpuData = sPerCPU[cpu];

	// Remove it, if it is scheduled. It can also be while its hook is being
	// executed: some hooks add their timer again.
	const bool wasFirst = event == first_event(cpuData);
	const bool wasScheduled = remove_event(cpuData, event);

	if (wasScheduled) {
		// invalidate CPU field
		event->cpu = 0xffff;

		// If we changed the next event for the current CPU, reset the hardware timer.
		if (wasFirst && cpu == smp_get_current_cpu()) {
			timer* first = first_event(cpuData);
			if (first == NULL)
				arch_timer_clear_hardware_timer();
			else
				set_hardware_timer(first->schedule_time);
		}
	}

	if (event != cpuData.current_event) {
		// The timer hook is not being executed. If the event was not
		// scheduled, we assume this was a one-shot timer and has already fired.
		return !wasScheduled;
	}

	// The timer hook is currently being executed. We clear the current
	// event so that timer_interrupt() will not reschedule periodic timers.
	cpuData.current_event = NULL;

	// Unless this is a kernel-private timer that also requires the scheduler
	// lock to be held while calling the event hook, we'll have to wait
	// for the hook to complete. When called from the timer hook we don't
	// wait either, of course.
	if (cpu != smp_get_current_cpu()) {
		// Wait for this hook only: the CPU may go on with the next one at
		// once, and that one may need a lock the caller holds. (An even count:
		// ours has returned already, just now.)
		const int32 hookCount = atomic_get(&cpuData.hook_count);
		spinLocker.Unlock();

		if ((hookCount & 1) != 0) {
			while (atomic_get(&cpuData.hook_count) == hookCount)
				cpu_pause();
		}
	}

	return true;
}


void
spin(bigtime_t microseconds)
{
	bigtime_t target = system_time() + microseconds;
	ASSERT(target > microseconds);

	while (system_time() < target)
		cpu_pause();
}


/*!	Whether any timer is set on the current CPU. Interrupts must be
	disabled. (A CPU whose timer stops while it is idle must not sleep through
	one.)
*/
bool
timer_events_pending(void)
{
	return first_event(sPerCPU[smp_get_current_cpu()]) != NULL;
}
