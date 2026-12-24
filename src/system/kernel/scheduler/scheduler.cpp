/*
 * Copyright 2013-2014, Paweł Dziepak, pdziepak@quarnos.org.
 * Copyright 2009, Rene Gollent, rene@gollent.com.
 * Copyright 2008-2011, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Copyright 2002-2010, Axel Dörfler, axeld@pinc-software.de.
 * Copyright 2002, Angelo Mottola, a.mottola@libero.it.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001-2002, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */


/*! The thread scheduler */


#include <OS.h>

#include <AutoDeleter.h>
#include <cpu.h>
#include <cpu_counters.h>
#include <debug.h>
#include <interrupts.h>
#include <kernel.h>
#include <kscheduler.h>
#include <listeners.h>
#include <load_tracking.h>
#include <scheduler_defs.h>
#include <smp.h>
#include <timer.h>
#include <util/atomic.h>
#include <util/Random.h>

#include "scheduler_common.h"
#include "scheduler_cpu.h"
#include "scheduler_locking.h"
#include "scheduler_modes.h"
#include "scheduler_profiler.h"
#include "scheduler_thread.h"
#include "scheduler_tracing.h"


namespace Scheduler {


class ThreadEnqueuer : public ThreadProcessing {
public:
	void		operator()(ThreadData* thread);
};

scheduler_mode gCurrentModeID;
scheduler_mode_operations* gCurrentMode;

bool gSingleCore;
bool gTrackCoreLoad;
bool gTrackCPULoad;

}	// namespace Scheduler

using namespace Scheduler;


static bool sSchedulerEnabled;

SchedulerListenerList gSchedulerListeners;
spinlock gSchedulerListenersLock = B_SPINLOCK_INITIALIZER;

static scheduler_mode_operations* sSchedulerModes[] = {
	&gSchedulerLowLatencyMode,
	&gSchedulerPowerSavingMode,
};

// Since CPU IDs used internally by the kernel bear no relation to the actual
// CPU topology the following arrays are used to efficiently get the core
// and the package that CPU in question belongs to.
static int32* sCPUToCore;
static int32* sCPUToPackage;


static void enqueue(Thread* thread, bool newOne,
	bool rescheduleHere = true);


void
ThreadEnqueuer::operator()(ThreadData* thread)
{
	enqueue(thread->GetThread(), false);
}


void
scheduler_dump_thread_data(Thread* thread)
{
	thread->scheduler_data->Dump();
}


/*!	\a rescheduleHere false: the caller is reschedule(), which has chosen the
	thread this CPU runs next already, among them \a thread. A reschedule
	requested of this CPU now would only be acted on at its next interrupt,
	and until then other CPUs that enqueue a thread for it send no ICI (they
	see invoke_scheduler set): a thread woken up for it then waited for the
	end of the quantum of whatever ran there (#135).
*/
static void
enqueue(Thread* thread, bool newOne, bool rescheduleHere)
{
	SCHEDULER_ENTER_FUNCTION();

	ThreadData* threadData = thread->scheduler_data;

	int32 threadPriority = threadData->GetEffectivePriority();
	T(EnqueueThread(thread, threadPriority));

	CPUEntry* targetCPU = NULL;
	CoreEntry* targetCore = NULL;
	if (thread->pinned_to_cpu > 0) {
		ASSERT(thread->previous_cpu != NULL);
		ASSERT(threadData->Core() != NULL);
		targetCPU = &gCPUEntries[thread->previous_cpu->cpu_num];
	} else if (gSingleCore) {
		targetCore = &gCoreEntries[0];
	} else if (threadData->Core() != NULL
		&& (!newOne || !threadData->HasCacheExpired())) {
		targetCore = threadData->Rebalance();
	}

	const bool rescheduleNeeded = threadData->ChooseCoreAndCPU(targetCore, targetCPU);

	TRACE("enqueueing thread %" B_PRId32 " with priority %" B_PRId32 " on CPU %" B_PRId32 " (core %" B_PRId32 ")\n",
		thread->id, threadPriority, targetCPU->ID(), targetCore->ID());

	bool wasRunQueueEmpty = false;
	threadData->Enqueue(wasRunQueueEmpty);

	// notify listeners
	NotifySchedulerListeners(&SchedulerListener::ThreadEnqueuedInRunQueue,
		thread);

	int32 heapPriority = CPUPriorityHeap::GetKey(targetCPU);
	if (threadPriority > heapPriority
		|| (threadPriority == heapPriority && rescheduleNeeded)
		|| wasRunQueueEmpty) {

		if (targetCPU->ID() == smp_get_current_cpu()) {
			if (rescheduleHere)
				gCPU[targetCPU->ID()].invoke_scheduler = true;
		} else if (atomic_get_and_set(&gCPU[targetCPU->ID()].invoke_scheduler, true) != true) {
			smp_send_ici(targetCPU->ID(), SMP_MSG_RESCHEDULE, 0, 0, 0,
				NULL, SMP_MSG_FLAG_ASYNC);
		}
	}
}


/*!	Enqueues the thread into the run queue.
	Note: thread lock must be held when entering this function
*/
void
scheduler_enqueue_in_run_queue(Thread *thread)
{
	ASSERT(!are_interrupts_enabled());
	SCHEDULER_ENTER_FUNCTION();

	SchedulerModeLocker _;

	TRACE("enqueueing new thread %" B_PRId32 " with static priority %" B_PRId32 "\n", thread->id,
		thread->priority);

	ThreadData* threadData = thread->scheduler_data;

	if (threadData->ShouldCancelPenalty())
		threadData->CancelPenalty();
	else
		threadData->CancelAdditionalPenalty();

	enqueue(thread, true);
}


/*!	Sets the priority of a thread.
*/
int32
scheduler_set_thread_priority(Thread *thread, int32 priority)
{
	ASSERT(are_interrupts_enabled());

	InterruptsSpinLocker _(thread->scheduler_lock);
	SchedulerModeLocker modeLocker;

	SCHEDULER_ENTER_FUNCTION();

	ThreadData* threadData = thread->scheduler_data;
	int32 oldPriority = thread->priority;

	TRACE("changing thread %" B_PRId32 " priority to %" B_PRId32 " (old: %" B_PRId32 ", effective: %" B_PRId32 ")\n",
		thread->id, priority, oldPriority, threadData->GetEffectivePriority());

	thread->priority = priority;
	threadData->CancelPenalty();

	if (priority == oldPriority)
		return oldPriority;

	if (thread->state != B_THREAD_READY) {
		if (thread->state == B_THREAD_RUNNING) {
			ASSERT(thread->cpu != NULL);
			CPUEntry* cpu = &gCPUEntries[thread->cpu->cpu_num];

			// The CPU may have been disabled and not have switched to its idle
			// thread yet: then it is not in the heap anymore, and the thread
			// may have no core. (That does not change while we hold the scheduler
			// mode lock.)
			if (!thread->cpu->disabled) {
				CoreCPUHeapLocker _(cpu->Core());
				cpu->UpdatePriority(priority);
			}
		}

		return oldPriority;
	}

	// The thread is in the run queue. We need to remove it and re-insert it at
	// a new position.

	T(RemoveThread(thread));

	// notify listeners
	NotifySchedulerListeners(&SchedulerListener::ThreadRemovedFromRunQueue,
		thread);

	if (threadData->Dequeue())
		enqueue(thread, true);

	return oldPriority;
}


void
scheduler_reschedule_ici()
{
	// This function is called as a result of an incoming ICI.
	// Since invoke_scheduler will have been set by whatever sent the ICI, we
	// shouldn't set it here (as the scheduler may have already cleared it.)
}


/*!	The timers on CPU time (timer_create(), setitimer(ITIMER_PROF)) run only
	while their thread, or any thread of their team, does. Hardly a program has
	any, so look whether there are some before taking the locks: the team's
	time_lock is shared by all processors its threads run on, and the kernel
	team's by all that go idle. At 16 processors its threads switched a fifth
	as often as those of separate teams.

	A timer that another processor sets right now can be missed here. It then
	expires too early, which its HandleTimer() finds out.

	Must be called before the thread is in a run queue again. A processor that
	chooses it there waits for its scheduler_lock with that of the thread it
	ran before locked. We would wait here for time_lock, and who has that may
	be waking up just that other thread: the one that delivers the signals of
	timers.

	Returns whether continue_cpu_timers() has to be called if the thread
	continues to run.
*/
static inline bool
stop_cpu_timers(Thread* fromThread)
{
	Team* team = fromThread->team;
	if (!fromThread->HasActiveCPUTimeUserTimers()
		&& !team->HasActiveCPUTimeUserTimers()) {
		return false;
	}

	SpinLocker teamLocker(&team->time_lock);
	SpinLocker threadLocker(&fromThread->time_lock);

	if (fromThread->HasActiveCPUTimeUserTimers()
		|| team->HasActiveCPUTimeUserTimers()) {
		user_timer_stop_cpu_timers(fromThread, NULL);
	}
	return true;
}


static inline void
continue_cpu_timers(Thread* thread)
{
	// Unlike above, a timer missed here would not expire at all. Who sets one
	// puts it into the list first and looks who is running then
	// (TeamTimeUserTimer::_SetActive()), and switch_thread() has set the
	// running thread: one of the two sees the other.
	__atomic_thread_fence(__ATOMIC_SEQ_CST);

	Team* team = thread->team;
	if (!thread->HasActiveCPUTimeUserTimers()
		&& !team->HasActiveCPUTimeUserTimers()) {
		return;
	}

	SpinLocker teamLocker(&team->time_lock);
	SpinLocker threadLocker(&thread->time_lock);

	if (thread->HasActiveCPUTimeUserTimers()
		|| team->HasActiveCPUTimeUserTimers()) {
		// (NULL: the timers were stopped before it was known whether the next
		// thread is one of the same team.)
		user_timer_continue_cpu_timers(thread, NULL);
	}
}


static void
thread_resumes(Thread* thread)
{
	cpu_ent* cpu = thread->cpu;

	release_spinlock(&cpu->previous_thread->scheduler_lock);

	// continue CPU time based user timers
	continue_cpu_timers(thread);

	// notify the user debugger code
	if ((thread->flags & THREAD_FLAGS_DEBUGGER_INSTALLED) != 0)
		user_debug_thread_scheduled(thread);
}


void
scheduler_new_thread_entry(Thread* thread)
{
	thread_resumes(thread);

	SpinLocker locker(thread->time_lock);
	thread->last_time = system_time();
}


/*!	Switches the currently running thread.
	This is a service function for scheduler implementations.

	\param fromThread The currently running thread.
	\param toThread The thread to switch to. Must be different from
		\a fromThread.
*/
static inline void
switch_thread(Thread* fromThread, Thread* toThread)
{
	// notify the user debugger code. A profiling timer (or counter) the
	// thread still has armed on this CPU must go with it even when the
	// debugger has left meanwhile, or it fires in the context of the next
	// thread here.
	if ((fromThread->flags & THREAD_FLAGS_DEBUGGER_INSTALLED) != 0
		|| fromThread->debug_info.profile.installed_timer != NULL
		|| fromThread->debug_info.profile.counter_armed) {
		user_debug_thread_unscheduled(fromThread);
	}

	// the performance counters' share of each (where there are any)
	if (gCpuCountersActive)
		cpu_counters_switch(fromThread, toThread);

	// update CPU and Thread structures and perform the context switch
	cpu_ent* cpu = fromThread->cpu;
	toThread->previous_cpu = toThread->cpu = cpu;
	fromThread->cpu = NULL;
	cpu->running_thread = toThread;
	cpu->running_thread_id = toThread->id;
	cpu->previous_thread = fromThread;

	arch_thread_set_current_thread(toThread);
	arch_thread_context_switch(fromThread, toThread);

	// The use of fromThread below looks weird, but is correct. fromThread had
	// been unscheduled earlier, but is back now. For a thread scheduled the
	// first time the same is done in thread.cpp:common_thread_entry().
	thread_resumes(fromThread);
}


static void
reschedule(int32 nextState)
{
	ASSERT(!are_interrupts_enabled());
	SCHEDULER_ENTER_FUNCTION();

	int32 thisCPU = smp_get_current_cpu();
	atomic_set(&gCPU[thisCPU].invoke_scheduler, false);

	CPUEntry* cpu = CPUEntry::GetCPU(thisCPU);
	CoreEntry* core = CoreEntry::GetCore(thisCPU);

	Thread* oldThread = thread_get_current_thread();
	ThreadData* oldThreadData = oldThread->scheduler_data;

	CPUSet oldThreadMask;
	bool useOldThreadMask = false;

	oldThreadData->StopCPUTime();

	// stop CPU time based user timers
	const bool stoppedCPUTimers = stop_cpu_timers(oldThread);

	SchedulerModeLocker modeLocker;

	TRACE("reschedule(): cpu %" B_PRId32 ", current thread = %" B_PRId32 "\n", thisCPU,
		oldThread->id);

	oldThread->state = nextState;

	// return time spent in interrupts
	oldThreadData->SetStolenInterruptTime(gCPU[thisCPU].interrupt_time);

	bool enqueueOldThread = false;
	bool putOldThreadAtBack = false;
	switch (nextState) {
		case B_THREAD_RUNNING:
		case B_THREAD_READY:
			enqueueOldThread = true;

			oldThreadMask = oldThreadData->GetCPUMask();
			useOldThreadMask = !oldThreadMask.IsEmpty();

			if (!oldThreadData->IsIdle() && (!useOldThreadMask || oldThreadMask.GetBit(thisCPU))) {
				oldThreadData->Continues();
				if (oldThreadData->HasQuantumEnded(oldThread->cpu->preempted,
						oldThread->has_yielded)) {
					TRACE("enqueueing thread %ld into run queue priority ="
						" %ld\n", oldThread->id,
						oldThreadData->GetEffectivePriority());
					putOldThreadAtBack = true;
				} else {
					TRACE("putting thread %ld back in run queue priority ="
						" %ld\n", oldThread->id,
						oldThreadData->GetEffectivePriority());
					putOldThreadAtBack = false;
				}
			}

			break;
		case THREAD_STATE_FREE_ON_RESCHED:
			oldThreadData->Dies();
			break;
		default:
			oldThreadData->GoesAway();
			TRACE("not enqueueing thread %ld into run queue next_state = %ld\n",
				oldThread->id, nextState);
			break;
	}

	oldThread->has_yielded = false;

	// select thread with the biggest priority and enqueue back the old thread
	ThreadData* nextThreadData;
	bool nextThreadOverdue = false;
	if (gCPU[thisCPU].disabled) {
		if (!oldThreadData->IsIdle()) {
			if (oldThread->pinned_to_cpu == 0) {
				putOldThreadAtBack = true;
				oldThreadData->UnassignCore(true);
			} else {
				putOldThreadAtBack = false;
			}

			CPURunQueueLocker cpuLocker(cpu);
			nextThreadData = cpu->PeekIdleThread();
			cpu->Remove(nextThreadData);
		} else
			nextThreadData = oldThreadData;
	} else {
		// A thread that runs outside its CPU mask moves to a CPU of the mask,
		// if it stays ready. One that is going to wait (or die) must not be
		// put into a run queue: it would be run again before anything woke
		// it up, and return from thread_block() with its wait still pending
		// (#137). It is placed according to its mask when it wakes up.
		// (A core's threads run on any of its CPUs, so with SMT a thread
		// that may only use one of them runs on the others, too.)
		bool oldThreadShouldMigrate = enqueueOldThread && useOldThreadMask
			&& !oldThreadMask.GetBit(thisCPU);
		// Low latency: a thread that never waits is placed only when it wakes
		// up, so it would stay wherever it started. It moves to a core that
		// has nothing to do
		// - when it used up its quantum on a slower core (cores of several
		//   speeds), or on a core whose other processors are busy too (two
		//   busy threads on the two halves of one core, with whole cores
		//   idle, did a third less work), and
		// - when a thread of higher priority took its processor (below): it
		//   would wait for that one otherwise.
		// Saving power keeps threads packed instead.
		if (!oldThreadShouldMigrate && enqueueOldThread
			&& gCurrentMode == &gSchedulerLowLatencyMode
			&& oldThread->pinned_to_cpu == 0 && !oldThreadData->IsIdle()) {
			uint32 minCapacity = UINT32_MAX;
			if (putOldThreadAtBack) {
				// sharing a core leaves each thread about half of it: an
				// idle core three fifths as fast is better (a Zen 5c core
				// against half a Zen 5)
				if (core->ThreadCount() > 1)
					minCapacity = (uint32)((uint64)core->Capacity() * 3 / 5);
				else if (gHeterogeneousCores
					&& core->Capacity() < gMaxCoreCapacity)
					minCapacity = core->Capacity() + 1;
			}
			if (minCapacity != UINT32_MAX
				&& FastestIdleCore(oldThreadData, minCapacity) != NULL) {
				oldThreadShouldMigrate = true;
			}
		}
		// Saving power, cores of several speeds: a thread that keeps a
		// slower core nearly busy does not fit there (see power_saving.cpp).
		if (!oldThreadShouldMigrate && enqueueOldThread && putOldThreadAtBack
			&& gHeterogeneousCores
			&& gCurrentMode == &gSchedulerPowerSavingMode
			&& oldThread->pinned_to_cpu == 0 && !oldThreadData->IsIdle()
			&& core->Capacity() < gMaxCoreCapacity
			&& oldThreadData->GetLoad() >= kVeryHighLoad
			&& FastestIdleCore(oldThreadData, core->Capacity() + 1) != NULL) {
			oldThreadShouldMigrate = true;
			oldThreadData->KeepOnFasterCores(system_time() + 5000000);
		}
		if (oldThreadShouldMigrate)
			enqueueOldThread = false;

		nextThreadData
			= cpu->ChooseNextThread(enqueueOldThread ? oldThreadData : NULL,
				putOldThreadAtBack, nextThreadOverdue);

		if (oldThreadShouldMigrate) {
			enqueue(oldThread, true);
			// replace with the idle thread, if no other thread could be found
			if (oldThreadData == nextThreadData)
				nextThreadData = cpu->PeekIdleThread();
		}

		// update CPU heap
		CoreCPUHeapLocker cpuLocker(core);
		cpu->UpdatePriority(nextThreadData->GetEffectivePriority());
	}

	Thread* nextThread = nextThreadData->GetThread();
	ASSERT(!gCPU[thisCPU].disabled || nextThreadData->IsIdle());

	if (nextThread != oldThread) {
		if (enqueueOldThread) {
			if (putOldThreadAtBack)
				enqueue(oldThread, false, false);
			else if (gCurrentMode == &gSchedulerLowLatencyMode
				&& oldThread->pinned_to_cpu == 0
				&& FastestIdleCore(oldThreadData, core->Capacity()) != NULL) {
				// Displaced by a thread of higher priority, with a core as
				// fast idle. (Not a slower one: a busy thread that a short
				// wake-up sent to a little core ran there at a third of the
				// speed until its quantum ended.)
				enqueue(oldThread, true, false);
			} else
				oldThreadData->PutBack();
		}

		acquire_spinlock(&nextThread->scheduler_lock);

		if (nextThreadOverdue) {
			// The wait has made up for the time it used. (Not before we have
			// its lock: scheduler_set_thread_priority() may be at it, and the
			// thread would keep the effective priority of before.)
			nextThreadData->CancelPenalty();

			CoreCPUHeapLocker cpuLocker(core);
			cpu->UpdatePriority(nextThreadData->GetEffectivePriority());
		}
	}

	TRACE("reschedule(): cpu %" B_PRId32 ", next thread = %" B_PRId32 "\n", thisCPU,
		nextThread->id);

	T(ScheduleThread(nextThread, oldThread));

	// notify listeners
	NotifySchedulerListeners(&SchedulerListener::ThreadScheduled,
		oldThread, nextThread);

	ASSERT(nextThreadData->Core() == core);
	nextThread->state = B_THREAD_RUNNING;
	nextThreadData->StartCPUTime();

	// track CPU activity
	cpu->TrackActivity(oldThreadData, nextThreadData);

	if (nextThread != oldThread || oldThread->cpu->preempted) {
		cpu->StartQuantumTimer(nextThreadData, oldThread->cpu->preempted);

		oldThread->cpu->preempted = false;
		if (!nextThreadData->IsIdle())
			nextThreadData->Continues();
		else
			gCurrentMode->rebalance_irqs(true);
		nextThreadData->StartQuantum();

		modeLocker.Unlock();

		SCHEDULER_EXIT_FUNCTION();

		if (nextThread != oldThread)
			switch_thread(oldThread, nextThread);
	}

	// (After switch_thread() that is up to thread_resumes(): this is long after
	// then, "nextThread" was the one that took over from us.)
	if (nextThread == oldThread && stoppedCPUTimers) {
		modeLocker.Unlock();
		continue_cpu_timers(oldThread);
	}
}


/*!	Runs the scheduler.
	Note: expects thread spinlock to be held
*/
void
scheduler_reschedule(int32 nextState)
{
	ASSERT(!are_interrupts_enabled());
	SCHEDULER_ENTER_FUNCTION();

	if (!sSchedulerEnabled) {
		Thread* thread = thread_get_current_thread();
		if (thread != NULL && nextState != B_THREAD_READY)
			panic("scheduler_reschedule_no_op() called in non-ready thread");
		return;
	}

	// A thread that has preemption disabled is not preempted, but it is
	// still switched out when it blocks or exits: before, this returned for
	// those too (the ASSERT is compiled out of release builds), so the thread
	// went on as if it had been woken up (#148). The count used to be per
	// CPU, and a CPU it was left on by mistake stopped switching for good.
	Thread* thread = thread_get_current_thread();
	if (thread->preemption_disabled > 0) {
		if (nextState == B_THREAD_READY)
			return;

		static int32 sReported = 0;
		if (atomic_add(&sReported, 1) < 8) {
			dprintf("scheduler: thread %" B_PRId32 " (%s) leaves its CPU (state "
				"%" B_PRId32 ") with preemption disabled\n", thread->id,
				thread->name, nextState);
		}
	}

	reschedule(nextState);
}


status_t
scheduler_on_thread_create(Thread* thread, bool idleThread)
{
	ThreadData* threadData = new(std::nothrow) ThreadData(thread);
	if (threadData == NULL)
		return B_NO_MEMORY;

	// The thread is in the thread table already.
	atomic_pointer_set(&thread->scheduler_data, threadData);
	return B_OK;
}


void
scheduler_on_thread_init(Thread* thread)
{
	ASSERT(thread->scheduler_data != NULL);

	if (thread_is_idle_thread(thread)) {
		static int32 sIdleThreadsID;
		int32 cpuID = atomic_add(&sIdleThreadsID, 1);

		thread->previous_cpu = &gCPU[cpuID];
		thread->pinned_to_cpu = 1;

		thread->scheduler_data->Init(CoreEntry::GetCore(cpuID));
	} else
		thread->scheduler_data->Init();
}


void
scheduler_on_thread_destroy(Thread* thread)
{
	delete thread->scheduler_data;
}


/*!	This starts the scheduler. Must be run in the context of the initial idle
	thread. Interrupts must be disabled and will be disabled when returning.
*/
void
scheduler_start()
{
	InterruptsSpinLocker _(thread_get_current_thread()->scheduler_lock);
	SCHEDULER_ENTER_FUNCTION();

	reschedule(B_THREAD_READY);
}


status_t
scheduler_set_operation_mode(scheduler_mode mode)
{
	if (mode != SCHEDULER_MODE_LOW_LATENCY
		&& mode != SCHEDULER_MODE_POWER_SAVING) {
		return B_BAD_VALUE;
	}

	dprintf("scheduler: switching to %s mode\n", sSchedulerModes[mode]->name);

	InterruptsBigSchedulerLocker _;

	gCurrentModeID = mode;
	gCurrentMode = sSchedulerModes[mode];
	gCurrentMode->switch_to_mode();

	ThreadData::ComputeQuantumLengths();

	return B_OK;
}


void
scheduler_set_cpu_enabled(int32 cpuID, bool enabled)
{
#if KDEBUG
	if (are_interrupts_enabled())
		panic("scheduler_set_cpu_enabled: called with interrupts enabled");
#endif

	dprintf("scheduler: %s CPU %" B_PRId32 "\n",
		enabled ? "enabling" : "disabling", cpuID);

	InterruptsBigSchedulerLocker _;

	gCurrentMode->set_cpu_enabled(cpuID, enabled);

	CPUEntry* cpu = &gCPUEntries[cpuID];
	CoreEntry* core = cpu->Core();

	ASSERT(core->CPUCount() >= 0);
	if (enabled)
		cpu->Start();
	else {
		cpu->UpdatePriority(B_IDLE_PRIORITY);

		// Before its core goes: RemoveCPU() enqueues the threads waiting
		// there at once, and one whose affinity mask still had this CPU
		// found no core for it ("core != NULL" failed in choose_core(), as
		// a laptop went to sleep while a thread was pinned to a CPU).
		gCPUEnabled.ClearBitAtomic(cpuID);

		ThreadEnqueuer enqueuer;
		core->RemoveCPU(cpu, enqueuer);
	}

	gCPU[cpuID].disabled = !enabled;
	if (enabled) {
		gCPUEnabled.SetBitAtomic(cpuID);

		// A thread pinned to the CPU can have become ready while it
		// was disabled. Its reschedule request left the idle thread
		// running then. Ask again now that the CPU can run it.
		ThreadData* thread = cpu->PeekThread();
		if (thread == NULL || thread->IsIdle())
			return;
	} else
		cpu->Stop();

	// The interrupt handler looks at invoke_scheduler. The reschedule
	// message alone need not cause a switch.
	atomic_set(&gCPU[cpuID].invoke_scheduler, true);
	if (smp_get_current_cpu() != cpuID) {
		smp_send_ici(cpuID, SMP_MSG_RESCHEDULE, 0, 0, 0, NULL,
			SMP_MSG_FLAG_ASYNC);
	}
}


static void
traverse_topology_tree(const cpu_topology_node* node, int packageID, int coreID)
{
	switch (node->level) {
		case CPU_TOPOLOGY_SMT:
			sCPUToCore[node->id] = coreID;
			sCPUToPackage[node->id] = packageID;
			return;

		case CPU_TOPOLOGY_CORE:
			coreID = node->id;
			break;

		case CPU_TOPOLOGY_PACKAGE:
			packageID = node->id;
			break;

		default:
			break;
	}

	for (int32 i = 0; i < node->children_count; i++)
		traverse_topology_tree(node->children[i], packageID, coreID);
}


static status_t
build_topology_mappings(int32& cpuCount, int32& coreCount, int32& packageCount)
{
	cpuCount = smp_get_num_cpus();

	sCPUToCore = new(std::nothrow) int32[cpuCount];
	if (sCPUToCore == NULL)
		return B_NO_MEMORY;
	ArrayDeleter<int32> cpuToCoreDeleter(sCPUToCore);

	sCPUToPackage = new(std::nothrow) int32[cpuCount];
	if (sCPUToPackage == NULL)
		return B_NO_MEMORY;
	ArrayDeleter<int32> cpuToPackageDeleter(sCPUToPackage);

	coreCount = 0;
	for (int32 i = 0; i < cpuCount; i++) {
		if (gCPU[i].topology_id[CPU_TOPOLOGY_SMT] == 0)
			coreCount++;
	}

	packageCount = 0;
	for (int32 i = 0; i < cpuCount; i++) {
		if (gCPU[i].topology_id[CPU_TOPOLOGY_SMT] == 0
			&& gCPU[i].topology_id[CPU_TOPOLOGY_CORE] == 0) {
			packageCount++;
		}
	}

	const cpu_topology_node* root = get_cpu_topology();
	traverse_topology_tree(root, 0, 0);

	cpuToCoreDeleter.Detach();
	cpuToPackageDeleter.Detach();
	return B_OK;
}


static status_t
init()
{
	// create logical processor to core and package mappings
	int32 cpuCount, coreCount, packageCount;
	status_t result = build_topology_mappings(cpuCount, coreCount,
		packageCount);
	if (result != B_OK)
		return result;

	// disable parts of the scheduler logic that are not needed
	gSingleCore = coreCount == 1;
	scheduler_update_policy();

	gCoreCount = coreCount;
	gPackageCount = packageCount;

	gCPUEntries = new(std::nothrow) CPUEntry[cpuCount];
	if (gCPUEntries == NULL)
		return B_NO_MEMORY;
	ArrayDeleter<CPUEntry> cpuEntriesDeleter(gCPUEntries);

	gCoreEntries = new(std::nothrow) CoreEntry[coreCount];
	if (gCoreEntries == NULL)
		return B_NO_MEMORY;
	ArrayDeleter<CoreEntry> coreEntriesDeleter(gCoreEntries);

	gPackageEntries = new(std::nothrow) PackageEntry[packageCount];
	if (gPackageEntries == NULL)
		return B_NO_MEMORY;
	ArrayDeleter<PackageEntry> packageEntriesDeleter(gPackageEntries);

	new(&gCoreLoadHeap) CoreLoadHeap(coreCount);
	new(&gCoreHighLoadHeap) CoreLoadHeap(coreCount);

	new(&gIdlePackageList) IdlePackageList;

	for (int32 i = 0; i < cpuCount; i++) {
		CoreEntry* core = &gCoreEntries[sCPUToCore[i]];
		PackageEntry* package = &gPackageEntries[sCPUToPackage[i]];

		package->Init(sCPUToPackage[i]);
		core->Init(sCPUToCore[i], package);
		gCPUEntries[i].Init(i, core);

		core->AddCPU(&gCPUEntries[i]);
		core->SetCapacity(std::max(core->Capacity(), gCPU[i].capacity));
	}

	// The cores' speeds, the fastest at gMaxCoreCapacity; a core whose
	// speed the architecture does not know counts as one of the fastest.
	gMaxCoreCapacity = 0;
	for (int32 i = 0; i < coreCount; i++)
		gMaxCoreCapacity = std::max(gMaxCoreCapacity, gCoreEntries[i].Capacity());
	gHeterogeneousCores = false;
	for (int32 i = 0; i < coreCount; i++) {
		CoreEntry* core = &gCoreEntries[i];
		if (core->Capacity() == 0)
			core->SetCapacity(gMaxCoreCapacity);
		if (core->Capacity() != gMaxCoreCapacity)
			gHeterogeneousCores = true;
	}
	if (gHeterogeneousCores) {
		dprintf("scheduler_init: cores of several speeds:");
		for (int32 i = 0; i < coreCount; i++) {
			dprintf(" %" B_PRIu32,
				(uint32)((uint64)gCoreEntries[i].Capacity() * 100
					/ gMaxCoreCapacity));
		}
		dprintf(" %% of the fastest\n");
	}

	packageEntriesDeleter.Detach();
	coreEntriesDeleter.Detach();
	cpuEntriesDeleter.Detach();

	return B_OK;
}


void
scheduler_init()
{
	int32 cpuCount = smp_get_num_cpus();
	dprintf("scheduler_init: found %" B_PRId32 " logical cpu%s and %" B_PRId32
		" cache level%s\n", cpuCount, cpuCount != 1 ? "s" : "",
		gCPUCacheLevelCount, gCPUCacheLevelCount != 1 ? "s" : "");

#ifdef SCHEDULER_PROFILING
	Profiling::Profiler::Initialize();
#endif

	status_t result = init();
	if (result != B_OK)
		panic("scheduler_init: failed to initialize scheduler\n");

	scheduler_set_operation_mode(SCHEDULER_MODE_LOW_LATENCY);

	init_debug_commands();

#if SCHEDULER_TRACING
	add_debugger_command_etc("scheduler", &cmd_scheduler,
		"Analyze scheduler tracing information",
		"<thread>\n"
		"Analyzes scheduler tracing information for a given thread.\n"
		"  <thread>  - ID of the thread.\n", 0);
#endif
}


void
scheduler_enable_scheduling()
{
	sSchedulerEnabled = true;
}


void
scheduler_update_policy()
{
	gTrackCPULoad = increase_cpu_performance(0) == B_OK;
	gTrackCoreLoad = !gSingleCore || gTrackCPULoad;
	dprintf("scheduler switches: single core: %s, cpu load tracking: %s,"
		" core load tracking: %s\n", gSingleCore ? "true" : "false",
		gTrackCPULoad ? "true" : "false",
		gTrackCoreLoad ? "true" : "false");
}


// #pragma mark - SchedulerListener


SchedulerListener::~SchedulerListener()
{
}


// #pragma mark - kernel private


/*!	Add the given scheduler listener. Thread lock must be held.
*/
void
scheduler_add_listener(struct SchedulerListener* listener)
{
	InterruptsSpinLocker _(gSchedulerListenersLock);
	gSchedulerListeners.Add(listener);
}


/*!	Remove the given scheduler listener. Thread lock must be held.
*/
void
scheduler_remove_listener(struct SchedulerListener* listener)
{
	InterruptsSpinLocker _(gSchedulerListenersLock);
	gSchedulerListeners.Remove(listener);
}


// #pragma mark - Syscalls


bigtime_t
_user_estimate_max_scheduling_latency(thread_id id)
{
	syscall_64_bit_return_value();

	// get the thread
	Thread* thread;
	if (id < 0) {
		thread = thread_get_current_thread();
		thread->AcquireReference();
	} else {
		thread = Thread::Get(id);
		if (thread == NULL)
			return 0;
	}
	BReference<Thread> threadReference(thread, true);

#ifdef SCHEDULER_PROFILING
	InterruptsLocker _;
#endif

	ThreadData* threadData = thread->scheduler_data;
	CoreEntry* core = threadData->Core();
	if (core == NULL)
		core = &gCoreEntries[get_random<int32>() % gCoreCount];

	int32 threadCount = core->ThreadCount();
	if (core->CPUCount() > 0)
		threadCount /= core->CPUCount();

	if (threadData->GetEffectivePriority() > 0) {
		threadCount -= threadCount * THREAD_MAX_SET_PRIORITY
				/ threadData->GetEffectivePriority();
	}

	return std::min(std::max(threadCount * gCurrentMode->base_quantum,
			gCurrentMode->minimal_quantum),
		gCurrentMode->maximum_latency);
}


status_t
_user_set_scheduler_mode(int32 mode)
{
	scheduler_mode schedulerMode = static_cast<scheduler_mode>(mode);
	status_t error = scheduler_set_operation_mode(schedulerMode);
	if (error == B_OK)
		cpu_set_scheduler_mode(schedulerMode);
	return error;
}


int32
_user_get_scheduler_mode()
{
	return gCurrentModeID;
}

