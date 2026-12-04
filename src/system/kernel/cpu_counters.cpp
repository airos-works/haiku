/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The processors' performance counters, per thread and per team
	(<cpu_counters.h>, <cpu_counters_defs.h>).

	The counters run freely on every CPU while counting is on; at a context
	switch what they went up by since the last one is the leaving thread's,
	and its team's. Nothing here runs before an architecture registered a
	backend, and the context switch looks only at gCpuCountersActive until
	someone starts counting.
*/


#include <cpu_counters.h>

#include <stddef.h>
#include <string.h>

#include <AutoDeleter.h>
#include <cpu.h>
#include <generic_syscall.h>
#include <interrupts.h>
#include <kernel.h>
#include <lock.h>
#include <smp.h>
#include <team.h>
#include <thread.h>
#include <thread_types.h>
#include <user_debugger.h>
#include <util/AutoLock.h>
#include <util/ThreadAutoLock.h>


static_assert(CPU_COUNTER_COUNT == 4,
	"the counter arrays in thread_types.h have four entries");


struct cpu_counters_cpu {
	uint64				base[2];	// the counters at the last switch
	cpu_counter_values	total;		// while counting was on
	bool				valid;		// counting on this CPU
	bool				efficiency;
} CACHE_LINE_ALIGN;


bool gCpuCountersActive = false;
bool gCpuCountersUsed = false;

static const cpu_counters_backend* sBackend;
static cpu_counters_cpu sCpus[SMP_MAX_CPUS];
static mutex sLock = MUTEX_INITIALIZER("cpu counters");
static uint32 sUsers;
static int64 sOverflows;


/*!	What the counters of this CPU went up by since the last time, and the
	new start. A counter that is lower than before was reset (a core that
	was powered down, or one that wrapped, which takes days): that slice
	counts nothing. Interrupts off.
*/
static inline bool
take_delta(int32 cpu, uint64 delta[2])
{
	cpu_counters_cpu& state = sCpus[cpu];
	if (!state.valid)
		return false;
	uint64 now[2];
	sBackend->read(now);
	for (int i = 0; i < 2; i++) {
		delta[i] = now[i] >= state.base[i] ? now[i] - state.base[i] : 0;
		state.base[i] = now[i];
	}
	state.total.values[CPU_COUNTER_CYCLES] += delta[0];
	state.total.values[CPU_COUNTER_INSTRUCTIONS] += delta[1];
	return true;
}


static inline void
add_to(Thread* thread, int32 cpu, const uint64 delta[2])
{
	int extra = sCpus[cpu].efficiency ? 2 : 0;
	thread->cpu_counters[CPU_COUNTER_CYCLES] += delta[0];
	thread->cpu_counters[CPU_COUNTER_INSTRUCTIONS] += delta[1];
	if (extra != 0) {
		thread->cpu_counters[CPU_COUNTER_EFFICIENCY_CYCLES] += delta[0];
		thread->cpu_counters[CPU_COUNTER_EFFICIENCY_INSTRUCTIONS] += delta[1];
	}

	Team* team = thread->team;
	if (team == NULL)
		return;
	// several CPUs may run the team's threads at once
	atomic_add64((int64*)&team->cpu_counters[CPU_COUNTER_CYCLES], delta[0]);
	atomic_add64((int64*)&team->cpu_counters[CPU_COUNTER_INSTRUCTIONS],
		delta[1]);
	if (extra != 0) {
		atomic_add64((int64*)&team->cpu_counters[
			CPU_COUNTER_EFFICIENCY_CYCLES], delta[0]);
		atomic_add64((int64*)&team->cpu_counters[
			CPU_COUNTER_EFFICIENCY_INSTRUCTIONS], delta[1]);
	}
}


void
cpu_counters_switch(Thread* from, Thread* to)
{
	int32 cpu = smp_get_current_cpu();
	uint64 delta[2];
	if (take_delta(cpu, delta))
		add_to(from, cpu, delta);
}


void
cpu_counters_thread_exits(Thread* thread)
{
	int32 cpu = smp_get_current_cpu();
	uint64 delta[2];
	if (take_delta(cpu, delta))
		add_to(thread, cpu, delta);
}


void
cpu_counters_team_removed(Team* team, Team* parent)
{
	for (int i = 0; i < CPU_COUNTER_COUNT; i++) {
		parent->dead_children.cpu_counters[i]
			+= (uint64)atomic_get64((int64*)&team->cpu_counters[i])
				+ team->dead_children.cpu_counters[i];
	}
}


//	#pragma mark - sampling


bool
cpu_counters_can_sample(void)
{
	return sBackend != NULL && sBackend->sample_arm != NULL
		&& sBackend->sample_disarm != NULL;
}


void
cpu_counters_sample_arm(int counter, uint64 count)
{
	if (cpu_counters_can_sample())
		sBackend->sample_arm(counter, count);
}


uint64
cpu_counters_sample_disarm(void)
{
	if (!cpu_counters_can_sample())
		return 0;
	return sBackend->sample_disarm();
}


void
cpu_counters_overflow(bool userCode)
{
	atomic_add64(&sOverflows, 1);
	user_debug_counter_overflow(userCode);
}


//	#pragma mark - starting and stopping


static void
start_cpu(void* /*cookie*/, int cpu)
{
	cpu_counters_cpu& state = sCpus[cpu];
	sBackend->start();
	sBackend->read(state.base);
	state.efficiency = sBackend->is_efficiency_cpu();
	state.valid = true;
}


static void
stop_cpu(void* /*cookie*/, int cpu)
{
	// what the running thread counted since its slice began is not taken
	sCpus[cpu].valid = false;
	sBackend->stop();
}


static status_t
start_counting()
{
	MutexLocker locker(sLock);
	if (sUsers++ == 0) {
		call_all_cpus_sync(&start_cpu, NULL);
		gCpuCountersUsed = true;
		gCpuCountersActive = true;
	}
	return B_OK;
}


static status_t
stop_counting()
{
	MutexLocker locker(sLock);
	if (sUsers == 0)
		return B_NOT_ALLOWED;
	if (--sUsers == 0) {
		gCpuCountersActive = false;
		call_all_cpus_sync(&stop_cpu, NULL);
	}
	return B_OK;
}


//	#pragma mark - the syscalls


/*!	The running threads' slices so far, counted: on every CPU, what the
	counters went up by since its last switch goes to the thread it runs
	(for figures that are up to date, a running thread's too). */
static void
count_running_thread(void* /*cookie*/, int cpu)
{
	uint64 delta[2];
	if (take_delta(cpu, delta))
		add_to(thread_get_current_thread(), cpu, delta);
}


static void
count_running_threads()
{
	if (gCpuCountersActive)
		call_all_cpus_sync(&count_running_thread, NULL);
}


static void
read_values(const uint64* source, cpu_counter_values& values)
{
	for (int i = 0; i < CPU_COUNTER_COUNT; i++)
		values.values[i] = (uint64)atomic_get64((int64*)&source[i]);
}


static status_t
get_thread_counts(cpu_counters_request& request)
{
	count_running_threads();
	Thread* current = thread_get_current_thread();
	if (request.id < 0 || request.id == current->id) {
		read_values(current->cpu_counters, request.counts);
		return B_OK;
	}
	Thread* thread = Thread::Get(request.id);
	if (thread == NULL)
		return B_BAD_THREAD_ID;
	BReference<Thread> reference(thread, true);
	read_values(thread->cpu_counters, request.counts);
	return B_OK;
}


static status_t
get_team_counts(cpu_counters_request& request, bool children)
{
	Team* current = thread_get_current_thread()->team;
	team_id id = request.id < 0 ? current->id : request.id;
	if (!children)
		count_running_threads();
	Team* team = Team::Get(id);
	if (team == NULL)
		return B_BAD_TEAM_ID;
	BReference<Team> reference(team, true);
	if (children) {
		TeamLocker locker(team);
		memcpy(request.counts.values, team->dead_children.cpu_counters,
			sizeof(request.counts.values));
	} else
		read_values(team->cpu_counters, request.counts);
	return B_OK;
}


static status_t
cpu_counters_syscall(const char* /*subsystem*/, uint32 function,
	void* buffer, size_t bufferSize)
{
	switch (function) {
		case B_SYSCALL_INFO:
		{
			uint32 version = CPU_COUNTERS_VERSION;
			if (bufferSize != sizeof(uint32) || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(buffer, &version, sizeof(version)) != B_OK) {
				return B_BAD_ADDRESS;
			}
			return B_OK;
		}

		case CPU_COUNTERS_GET_INFO:
		{
			cpu_counters_info info;
			memset(&info, 0, sizeof(info));
			strlcpy(info.name, sBackend->name, sizeof(info.name));
			info.counters = CPU_COUNTER_COUNT;
			info.users = sUsers;
			info.cpu_count = smp_get_num_cpus();
			if (gCpuCountersUsed) {
				for (uint32 i = 0; i < info.cpu_count && i < 32; i++) {
					if (sCpus[i].efficiency)
						info.efficiency_cpus |= 1u << i;
				}
			}
			info.sampling = cpu_counters_can_sample();
			info.overflows = atomic_get64(&sOverflows);
			// (a caller of before sampling has a smaller structure)
			size_t size = min_c(bufferSize, sizeof(info));
			if (size < offsetof(cpu_counters_info, sampling)
				|| !IS_USER_ADDRESS(buffer)
				|| user_memcpy(buffer, &info, size) != B_OK) {
				return B_BAD_ADDRESS;
			}
			return B_OK;
		}

		case CPU_COUNTERS_TEST_SAMPLING:
		{
			if (sBackend->sample_test == NULL)
				return B_NOT_SUPPORTED;
			cpu_counters_sampling_test test;
			if (bufferSize < sizeof(test) || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&test, buffer, sizeof(test)) != B_OK) {
				return B_BAD_ADDRESS;
			}
			thread_pin_to_current_cpu(thread_get_current_thread());
			status_t status = sBackend->sample_test(&test);
			thread_unpin_from_current_cpu(thread_get_current_thread());
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &test, sizeof(test));
		}

		case CPU_COUNTERS_START:
			return start_counting();

		case CPU_COUNTERS_STOP:
			return stop_counting();

		case CPU_COUNTERS_GET_THREAD:
		case CPU_COUNTERS_GET_TEAM:
		case CPU_COUNTERS_GET_CHILDREN:
		{
			cpu_counters_request request;
			if (bufferSize != sizeof(request) || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&request, buffer, sizeof(request)) != B_OK) {
				return B_BAD_ADDRESS;
			}
			status_t status = function == CPU_COUNTERS_GET_THREAD
				? get_thread_counts(request)
				: get_team_counts(request,
					function == CPU_COUNTERS_GET_CHILDREN);
			if (status != B_OK)
				return status;
			if (user_memcpy(buffer, &request, sizeof(request)) != B_OK)
				return B_BAD_ADDRESS;
			return B_OK;
		}

		case CPU_COUNTERS_GET_CPUS:
		{
			cpu_counters_cpus request;
			if (bufferSize != sizeof(request) || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&request, buffer, sizeof(request)) != B_OK) {
				return B_BAD_ADDRESS;
			}
			count_running_threads();
			uint32 count = smp_get_num_cpus();
			uint32 copy = min_c(count, request.count);
			if (copy > 0 && !IS_USER_ADDRESS(request.cpus))
				return B_BAD_ADDRESS;
			for (uint32 i = 0; i < copy; i++) {
				cpu_counter_values values;
				values = sCpus[i].total;
				if (user_memcpy(&request.cpus[i], &values, sizeof(values))
						!= B_OK) {
					return B_BAD_ADDRESS;
				}
			}
			request.count = count;
			if (user_memcpy(buffer, &request, sizeof(request)) != B_OK)
				return B_BAD_ADDRESS;
			return B_OK;
		}
	}
	return B_BAD_VALUE;
}


status_t
cpu_counters_register_backend(const cpu_counters_backend* backend)
{
	if (backend == NULL || sBackend != NULL)
		return B_BAD_VALUE;
	sBackend = backend;
	status_t status = register_generic_syscall(CPU_COUNTERS_SYSCALLS,
		&cpu_counters_syscall, CPU_COUNTERS_VERSION, 0);
	if (status != B_OK) {
		sBackend = NULL;
		return status;
	}
	dprintf("cpu counters: %s\n", backend->name);
	return B_OK;
}
