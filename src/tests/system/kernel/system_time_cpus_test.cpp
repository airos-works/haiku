/*
 * Copyright 2026, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */


/*!	Checks that system_time() is the same on all CPUs. A thread on another CPU
	is asked for the time, and that must be between the times before asking and
	after getting the answer. The quicker the answers, the smaller the difference
	that shows: it is printed how much could have been missed.

	Usage: system_time_cpus_test [max difference in us]
*/


#include <stdio.h>
#include <stdlib.h>

#include <algorithm>

#include <OS.h>


extern "C" status_t _kern_set_thread_affinity(thread_id thread,
	const void* mask, size_t size);


static const int32 kGoodAnswers = 200;
static const bigtime_t kTimePerCPU = 200000;

static int32 sRequest __attribute__((aligned(128)));
static int32 sAnswer __attribute__((aligned(128)));
static bigtime_t sTime;


static bool
pin_to_cpu(uint32 cpu)
{
	uint32 mask[32] = {};
	mask[cpu / 32] = 1u << (cpu % 32);
	return _kern_set_thread_affinity(find_thread(NULL), mask, sizeof(mask))
		== B_OK;
}


static status_t
answer(void* cpu)
{
	if (!pin_to_cpu((uint32)(addr_t)cpu))
		return B_ERROR;

	int32 last = 0;
	while (last >= 0) {
		int32 request = __atomic_load_n(&sRequest, __ATOMIC_ACQUIRE);
		if (request == last)
			continue;
		last = request;
		sTime = system_time();
		__atomic_store_n(&sAnswer, request, __ATOMIC_RELEASE);
	}
	return B_OK;
}


int
main(int argc, char** argv)
{
	const bigtime_t allowed = argc > 1 ? atoi(argv[1]) : 1;

	system_info info;
	get_system_info(&info);
	if (info.cpu_count < 2) {
		printf("SKIPPED: there is only one CPU\n");
		return 0;
	}
	if (!pin_to_cpu(0)) {
		printf("SKIPPED: could not stay on a CPU\n");
		return 0;
	}

	bigtime_t largest = 0;
	bigtime_t leastExact = 0;
	int32 compared = 0;
	for (uint32 cpu = 1; cpu < info.cpu_count; cpu++) {
		sRequest = sAnswer = 0;
		thread_id thread = spawn_thread(&answer, "answer", B_NORMAL_PRIORITY,
			(void*)(addr_t)cpu);
		if (thread < 0 || resume_thread(thread) != B_OK) {
			printf("FAILED: no thread\n");
			return 1;
		}

		// The difference is between these two.
		bigtime_t low = -B_INFINITE_TIMEOUT;
		bigtime_t high = B_INFINITE_TIMEOUT;
		const bigtime_t end = system_time() + kTimePerCPU;
		int32 answers = 0;
		while (answers < kGoodAnswers && system_time() < end) {
			const bigtime_t before = system_time();
			__atomic_store_n(&sRequest, answers + 1, __ATOMIC_RELEASE);
			bool answered = false;
			while (!answered && system_time() < end) {
				answered = __atomic_load_n(&sAnswer, __ATOMIC_ACQUIRE)
					== answers + 1;
			}
			const bigtime_t after = system_time();
			if (!answered)
				break;
			low = std::max(low, sTime - after);
			high = std::min(high, sTime - before);
			answers++;
		}

		__atomic_store_n(&sRequest, -1, __ATOMIC_RELEASE);
		status_t status;
		wait_for_thread(thread, &status);

		if (status != B_OK || answers == 0) {
			printf("CPU %" B_PRIu32 ": not compared\n", cpu);
			continue;
		}

		compared++;
		const bigtime_t difference = std::max((bigtime_t)0,
			std::max(low, -high));
		largest = std::max(largest, difference);
		leastExact = std::max(leastExact, high - low);
		if (difference > allowed) {
			printf("CPU %" B_PRIu32 ": differs from CPU 0 by %" B_PRIdBIGTIME
				" to %" B_PRIdBIGTIME " us\n", cpu, low, high);
		}
	}

	printf("%" B_PRId32 " CPUs compared with CPU 0: they differ by at least %"
		B_PRIdBIGTIME " us, %" B_PRIdBIGTIME " us could have been missed\n",
		compared, largest, leastExact);
	if (largest > allowed) {
		printf("FAILED\n");
		return 1;
	}
	printf("PASSED\n");
	return 0;
}
