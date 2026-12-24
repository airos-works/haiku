/*
 * Copyright 2013, Paweł Dziepak, pdziepak@quarnos.org.
 * Distributed under the terms of the MIT License.
 */


#include <util/atomic.h>
#include <util/AutoLock.h>

#include "scheduler_common.h"
#include "scheduler_cpu.h"
#include "scheduler_modes.h"
#include "scheduler_profiler.h"
#include "scheduler_thread.h"


using namespace Scheduler;


const bigtime_t kCacheExpire = 100000;
// how long a thread that did not fit a slower core stays on faster ones
const bigtime_t kKeepFaster = 5000000;

static CoreEntry* sSmallTaskCore;


static void
switch_to_mode()
{
	sSmallTaskCore = NULL;
}


static void
set_cpu_enabled(int32 cpu, bool enabled)
{
	if (!enabled)
		sSmallTaskCore = NULL;
}


static bool
has_cache_expired(const ThreadData* threadData)
{
	SCHEDULER_ENTER_FUNCTION();
	if (threadData->WentSleep() == 0)
		return false;
	return system_time() - threadData->WentSleep() > kCacheExpire;
}


/*!	Cores of several speeds: the busiest of the slowest cores that still
	has room, where small tasks cost the least energy. NULL when there is
	none.
*/
static CoreEntry*
slow_core_with_room()
{
	CoreEntry* chosen = NULL;
	for (int32 i = 0; i < gCoreCount; i++) {
		CoreEntry* core = &gCoreEntries[i];
		if (core->CPUCount() == 0 || core->GetLoad() >= kHighLoad)
			continue;
		if (chosen == NULL || core->Capacity() < chosen->Capacity()
			|| (core->Capacity() == chosen->Capacity()
				&& core->GetLoad() > chosen->GetLoad())) {
			chosen = core;
		}
	}
	return chosen;
}


static CoreEntry*
choose_small_task_core()
{
	SCHEDULER_ENTER_FUNCTION();

	ReadSpinLocker coreLocker(gCoreHeapsLock);
	CoreEntry* core = gHeterogeneousCores
		? slow_core_with_room() : gCoreLoadHeap.PeekMaximum();
	if (core == NULL)
		return sSmallTaskCore;

	CoreEntry* smallTaskCore
		= atomic_pointer_test_and_set(&sSmallTaskCore, core, (CoreEntry*)NULL);
	if (smallTaskCore == NULL)
		return core;
	return smallTaskCore;
}


static CoreEntry*
choose_idle_core()
{
	SCHEDULER_ENTER_FUNCTION();

	PackageEntry* package = PackageEntry::GetLeastIdlePackage();

	if (package == NULL)
		package = gIdlePackageList.Last();

	if (package != NULL)
		return package->GetIdleCore();
	return NULL;
}


static CoreEntry*
choose_core(const ThreadData* threadData)
{
	SCHEDULER_ENTER_FUNCTION();

	CoreEntry* core = NULL;

	CPUSet mask = threadData->GetCPUMask();
	const bool useMask = !mask.IsEmpty();

	// a thread that did not fit a slower core lately: the fastest idle one
	if (gHeterogeneousCores && threadData->ShouldKeepOnFasterCores()) {
		core = FastestIdleCore(threadData, gMaxCoreCapacity);
		if (core != NULL)
			return core;
	}

	// try to pack all threads on one core
	core = choose_small_task_core();
	if (core != NULL && (useMask && !core->CPUMask().Matches(mask)))
		core = NULL;

	if (core == NULL || core->GetLoad() + threadData->GetLoad() >= kHighLoad) {
		ReadSpinLocker coreLocker(gCoreHeapsLock);

		// run immediately on already woken core
		int32 index = 0;
		do {
			core = gCoreLoadHeap.PeekMinimum(index++);
		} while (useMask && core != NULL && !core->CPUMask().Matches(mask));
		if (core == NULL) {
			// Keep the read lock across both heaps. The only core the
			// thread can use might otherwise move from the high load heap
			// to the one we have just searched.
			// (NULL when no core has all of its CPUs idle)
			core = choose_idle_core();
			if (core != NULL && useMask && !core->CPUMask().Matches(mask))
				core = NULL;

			if (core == NULL) {
				index = 0;
				do {
					core = gCoreHighLoadHeap.PeekMinimum(index++);
				} while (useMask && core != NULL && !core->CPUMask().Matches(mask));
			}
		}
	}

	ASSERT(core != NULL);
	return core;
}


static CoreEntry*
rebalance(const ThreadData* threadData)
{
	SCHEDULER_ENTER_FUNCTION();

	ASSERT(!gSingleCore);

	CPUSet mask = threadData->GetCPUMask();
	const bool useMask = !mask.IsEmpty();

	CoreEntry* core = threadData->Core();

	// What the core's threads ask for, not what it can give them: the load
	// of a core stops at "all of it", so with six busy threads packed onto
	// one core each of them wanted more than a third of that, none ever
	// left, and six threads got the work of one done (Ryzen AI 5 340 on
	// battery, eleven other processors idle).
	int32 coreLoad = core->GetRequestedLoad();
	int32 threadLoad = threadData->GetLoad()
		/ std::max(core->CPUCount(), (int32)1);
		// (0 while its last CPU is being disabled)
	// More than the core can run: then even a thread that is much of its
	// load leaves it (two busy threads on one core, each half of it, both
	// stayed while other cores were idle).
	const bool overloaded = coreLoad > kMaxLoad;

	// Cores of several speeds. A thread that keeps a slower core nearly
	// busy does not fit there: it goes to a faster idle core, as Linux's
	// energy aware scheduling moves a "misfit" task. A 3 ms job every frame
	// took 14.5 ms on a ROCK 5's Cortex-A55 (87 % of it) and never moved.
	// One that is not a busy thread itself (it waits between bursts) may
	// also take a faster core from a thread of lower priority: with every
	// core busy it otherwise missed 52 of 120 frames on a little core.
	if (gHeterogeneousCores && core->Capacity() < gMaxCoreCapacity
		&& threadData->GetLoad() >= kVeryHighLoad) {
		CoreEntry* faster = FastestIdleCore(threadData, core->Capacity() + 1);
		if (faster == NULL && !threadData->IsPenalized()) {
			faster = FastestPreemptibleCore(threadData, core->Capacity() + 1,
				threadData->GetEffectivePriority());
		}
		if (faster != NULL) {
			threadData->KeepOnFasterCores(system_time() + kKeepFaster);
			return faster;
		}
	}

	if (coreLoad > kHighLoad) {
		// A thread that is not busy itself (it took this faster core from a
		// busy one, see above) is not pushed to a slower core for the load
		// the busy one leaves: it came straight back as a misfit, and a 3 ms
		// job every frame ran on a ROCK 5's little core every sixth time.
		const bool keepFaster = gHeterogeneousCores
			&& !threadData->IsPenalized();

		if (sSmallTaskCore == core) {
			sSmallTaskCore = NULL;
			CoreEntry* smallTaskCore = choose_small_task_core();

			if ((threadLoad > coreLoad / 3 && !overloaded)
				|| smallTaskCore == NULL || smallTaskCore == core
				|| (useMask && !smallTaskCore->CPUMask().Matches(mask))
				|| (keepFaster
					&& smallTaskCore->Capacity() < core->Capacity())) {
				return core;
			}
			return coreLoad > kVeryHighLoad ? smallTaskCore : core;
		}

		if (threadLoad >= coreLoad / 2 && !overloaded)
			return core;

		ReadSpinLocker coreLocker(gCoreHeapsLock);
		CoreEntry* other;
		int32 index = 0;
		do {
			other = gCoreLoadHeap.PeekMaximum(index++);
		} while (useMask && other != NULL && !other->CPUMask().Matches(mask));
		if (other == NULL) {
			index = 0;
			do {
				other = gCoreHighLoadHeap.PeekMinimum(index++);
			} while (useMask && other != NULL && !other->CPUMask().Matches(mask));
		}
		coreLocker.Unlock();
		ASSERT(other != NULL);

		if (keepFaster && other->Capacity() < core->Capacity())
			return core;

		int32 coreNewLoad = coreLoad - threadLoad;
		int32 otherNewLoad = other->GetLoad() + threadLoad;
		if (overloaded) {
			// moving it makes the two closer
			return coreNewLoad - other->GetRequestedLoad()
					>= kLoadDifference / 2
				? other : core;
		}
		return coreNewLoad - otherNewLoad >= kLoadDifference / 2 ? other : core;
	}

	if (coreLoad >= kMediumLoad)
		return core;

	CoreEntry* smallTaskCore = choose_small_task_core();
	if (smallTaskCore == NULL || (useMask && !smallTaskCore->CPUMask().Matches(mask)))
		return core;
	if (smallTaskCore->Capacity() < core->Capacity()) {
		if (threadData->ShouldKeepOnFasterCores()) {
			// still doing real work up here: for a while longer
			if (threadLoad >= kLowLoad / 2) {
				threadData->KeepOnFasterCores(system_time() + kKeepFaster);
			}
			return core;
		}
		// To a slower core: what the thread would need there, with much room
		// to spare (it moved up at 85 %), or it comes back as a misfit. The
		// capacities understate the difference for much code (a job taking
		// 2.8 ms on a Cortex-A76 took 14.5 on an A55, not 7.4), and at 40 %
		// that job went down and up again every few frames.
		int32 loadThere = (int32)((int64)threadLoad * core->Capacity()
			/ std::max(smallTaskCore->Capacity(), (uint32)1));
		return smallTaskCore->GetLoad() + loadThere < kLowLoad
			? smallTaskCore : core;
	}
	return smallTaskCore->GetLoad() + threadLoad < kHighLoad
		? smallTaskCore : core;
}


static inline void
pack_irqs()
{
	SCHEDULER_ENTER_FUNCTION();

	CoreEntry* smallTaskCore = atomic_pointer_get(&sSmallTaskCore);
	if (smallTaskCore == NULL)
		return;

	cpu_ent* cpu = get_cpu_struct();
	CoreEntry* thisCore = CoreEntry::GetCore(cpu->cpu_num);
	if (smallTaskCore == thisCore)
		return;

	// Avoid packing IRQs if it's not really going to change much.
	if (thisCore->GetLoad() >= smallTaskCore->GetLoad()
			|| (smallTaskCore->GetLoad() - thisCore->GetLoad()) < kLoadDifference) {
		return;
	}

	SpinLocker locker(cpu->irqs_lock);
	irq_assignment* irq = cpu->irqs.First();
	while (irq != NULL) {
		locker.Unlock();

		int32 newCPU = smallTaskCore->CPUHeap()->PeekRoot()->ID();
		if (newCPU == cpu->cpu_num)
			return;

		assign_io_interrupt_to_cpu(irq->irq, newCPU);

		locker.Lock();
		// An interrupt that cannot be routed elsewhere (the RK3588 ITS's
		// LPIs without "lpi_routing", any on an interrupt controller that
		// cannot route) stays on this processor's list: asking again would
		// never end. That spun this processor with interrupts disabled as
		// soon as it went idle in power saving mode, and froze the machine
		// (ROCK 5, Cubie, before arm64 routed interrupts).
		if (irq->cpu == cpu->cpu_num)
			return;
		irq = cpu->irqs.First();
	}
}


static void
rebalance_irqs(bool idle)
{
	SCHEDULER_ENTER_FUNCTION();

	if (idle && sSmallTaskCore != NULL) {
		pack_irqs();
		return;
	}

	if (idle || sSmallTaskCore != NULL)
		return;

	cpu_ent* cpu = get_cpu_struct();
	SpinLocker locker(cpu->irqs_lock);

	irq_assignment* chosen = NULL;
	irq_assignment* irq = cpu->irqs.First();

	while (irq != NULL) {
		if (chosen == NULL || chosen->load < irq->load)
			chosen = irq;
		irq = cpu->irqs.GetNext(irq);
	}

	locker.Unlock();

	if (chosen == NULL || chosen->load < kLowLoad)
		return;

	ReadSpinLocker coreLocker(gCoreHeapsLock);
	CoreEntry* other = gCoreLoadHeap.PeekMinimum();
	coreLocker.Unlock();
	if (other == NULL)
		return;
	int32 newCPU = other->CPUHeap()->PeekRoot()->ID();

	CoreEntry* core = CoreEntry::GetCore(smp_get_current_cpu());
	if (other == core)
		return;
	if (other->GetLoad() + kLoadDifference >= core->GetLoad())
		return;

	assign_io_interrupt_to_cpu(chosen->irq, newCPU);
}


scheduler_mode_operations gSchedulerPowerSavingMode = {
	"power saving",

	2000,
	500,
	{ 3, 10 },

	20000,

	switch_to_mode,
	set_cpu_enabled,
	has_cache_expired,
	choose_core,
	rebalance,
	rebalance_irqs,
};

