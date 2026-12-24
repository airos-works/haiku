/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	scheduler_answering_pair_test [cpu]: two threads that answer each other
	don't keep a processor from others

	Each of the two waits while the other runs, so none uses up its time slice
	and gets a penalty for it, though together they use all of the processor. A
	thread that computes there did get one, and ranked behind them for good: it
	did not run at all next to a pair of half its priority, and for hundreds of
	milliseconds next to one of the same priority.

	Exit code 0: passed, 1: failed.
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <OS.h>


extern "C" status_t _kern_set_thread_affinity(thread_id id, const void* mask,
	size_t size);


static const bigtime_t kWork = 30;
static const bigtime_t kDuration = 2000000;
static const bigtime_t kMaxWait = 250000;
	// about 25 ms by design; virtual machines get stuck, too

static int sCPU;
static volatile bool sStop;
static sem_id sSems[2];
static volatile bigtime_t sLastRun;
static volatile bigtime_t sLongestWait;


static void
pin()
{
	uint32 mask[32];
	memset(mask, 0, sizeof(mask));
	mask[sCPU / 32] = 1u << (sCPU % 32);
	if (_kern_set_thread_affinity(find_thread(NULL), mask, sizeof(mask))
			!= B_OK) {
		printf("FAIL: can't use CPU %d\n", sCPU);
		exit(1);
	}
}


static status_t
answering_thread(void* data)
{
	const int index = (int)(addr_t)data;
	pin();
	while (!sStop && acquire_sem(sSems[index]) == B_OK) {
		const bigtime_t end = system_time() + kWork;
		while (system_time() < end)
			;
		release_sem(sSems[1 - index]);
	}
	return B_OK;
}


static status_t
computing_thread(void*)
{
	pin();
	while (!sStop) {
		const bigtime_t now = system_time();
		if (now - sLastRun > sLongestWait)
			sLongestWait = now - sLastRun;
		sLastRun = now;
	}
	return B_OK;
}


static bool
test(int32 pairPriority, int32 priority)
{
	sStop = false;
	sSems[0] = create_sem(0, "ask");
	sSems[1] = create_sem(0, "answer");

	thread_id pair[2];
	for (int i = 0; i < 2; i++) {
		pair[i] = spawn_thread(&answering_thread, "answering", pairPriority,
			(void*)(addr_t)i);
		resume_thread(pair[i]);
	}
	sLastRun = system_time();
	thread_id thread = spawn_thread(&computing_thread, "computing", priority,
		NULL);
	resume_thread(thread);

	// let it use up some time slices first
	snooze(300000);
	release_sem(sSems[0]);
	snooze(100000);

	thread_info info;
	get_thread_info(thread, &info);
	bigtime_t used = info.user_time + info.kernel_time;
	bigtime_t start = system_time();
	sLongestWait = 0;
	snooze(kDuration);
	get_thread_info(thread, &info);
	used = info.user_time + info.kernel_time - used;
	const bigtime_t now = system_time();

	// (it may be waiting still)
	bigtime_t longest = sLongestWait;
	if (now - sLastRun > longest)
		longest = now - sLastRun;

	sStop = true;
	delete_sem(sSems[0]);
	delete_sem(sSems[1]);
	status_t status;
	wait_for_thread(pair[0], &status);
	wait_for_thread(pair[1], &status);
	wait_for_thread(thread, &status);

	const bool ok = longest < kMaxWait;
	printf("%s: priority %d next to a pair of priority %d: %d %% of the time, "
		"longest wait %d ms\n", ok ? "ok  " : "FAIL", (int)priority,
		(int)pairPriority, (int)(used * 100 / (now - start)),
		(int)(longest / 1000));
	return ok;
}


int
main(int argc, char** argv)
{
	sCPU = argc > 1 ? atoi(argv[1]) : 0;

	// above the threads that are tested, to get to stop them
	set_thread_priority(find_thread(NULL), B_REAL_TIME_DISPLAY_PRIORITY);

	bool ok = test(B_LOW_PRIORITY, B_NORMAL_PRIORITY);
	ok &= test(B_NORMAL_PRIORITY, B_NORMAL_PRIORITY);

	printf("%s\n", ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}
