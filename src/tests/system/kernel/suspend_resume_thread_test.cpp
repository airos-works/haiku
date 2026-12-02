/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	suspend_resume_thread_test [seconds] [pairs]: suspend_thread() followed
	at once by resume_thread(), as Terminal's TermView::_StopReader() does and
	as the BeOS idiom for interrupting a thread that waits on a semaphore.

	Each pair has a worker that waits on a semaphore and a controller that
	suspends and resumes it, after a delay that varies from 0 to about 20 us,
	and then hands it a token through the semaphore. A worker that has not
	returned the token after 3 s, and returns it once resumed again, stayed
	suspended: the resume was lost (haiku#264, the window in handle_signals()
	between the check for a pending continue signal and the suspension). One
	that returns it after more than 1 s without another resume only ran late
	(a busy host stalls virtual CPUs) and is counted as slow. Exits with 1 if
	a resume was lost.
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <OS.h>


static const int kMaxPairs = 16;

struct Pair {
	thread_id	worker;
	thread_id	controller;
	sem_id		work;
	sem_id		done;
	int32		index;
	int64		rounds;
	int64		lost;
	int64		slow;
};

static Pair sPairs[kMaxPairs];
static volatile bool sQuit;
static volatile bool sStopWorkers;


static void
spin(int32 loops)
{
	for (volatile int32 i = 0; i < loops; i++)
		;
}


static status_t
worker_thread(void* data)
{
	Pair& pair = *(Pair*)data;
	while (true) {
		status_t status = acquire_sem(pair.work);
		if (status == B_INTERRUPTED)
			continue;
		// stop only once the controller has: it waits for the token
		if (status != B_OK || sStopWorkers)
			break;
		release_sem(pair.done);
	}
	return B_OK;
}


static status_t
controller_thread(void* data)
{
	Pair& pair = *(Pair*)data;
	uint32 random = pair.index * 7919 + 1;
	while (!sQuit) {
		random = random * 1103515245 + 12345;
		int32 delay = (random >> 16) % 2048;

		suspend_thread(pair.worker);
		spin(delay);
		resume_thread(pair.worker);

		release_sem(pair.work);
		status_t status = acquire_sem_etc(pair.done, 1, B_RELATIVE_TIMEOUT,
			1000000);
		if (status == B_TIMED_OUT) {
			// Slow (a busy host can stall a virtual CPU) or lost: give it
			// more time without resuming it again.
			thread_info info;
			status_t infoStatus = get_thread_info(pair.worker, &info);
			status = acquire_sem_etc(pair.done, 1, B_RELATIVE_TIMEOUT,
				2000000);
			if (status == B_OK) {
				pair.slow++;
				printf("pair %" B_PRId32 ", round %" B_PRId64 ": the worker "
					"took more than 1 s, but ran without another resume "
					"(state %d, %s)\n", pair.index, pair.rounds,
					infoStatus == B_OK ? (int)info.state : -1,
					strerror(infoStatus));
			} else {
				infoStatus = get_thread_info(pair.worker, &info);
				printf("pair %" B_PRId32 ", round %" B_PRId64 ": the worker "
					"did not run for 3 s after resume_thread() (state %d%s, "
					"%s, delay %" B_PRId32 ")\n", pair.index, pair.rounds,
					infoStatus == B_OK ? (int)info.state : -1,
					infoStatus == B_OK && info.state == B_THREAD_SUSPENDED
						? ", suspended" : "", strerror(infoStatus), delay);
				pair.lost++;
				resume_thread(pair.worker);
				acquire_sem_etc(pair.done, 1, B_RELATIVE_TIMEOUT, 5000000);
			}
		}
		pair.rounds++;
	}
	return B_OK;
}


int
main(int argc, char** argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 30;
	int pairCount = argc > 2 ? atoi(argv[2]) : 4;
	if (pairCount < 1 || pairCount > kMaxPairs || seconds < 1) {
		fprintf(stderr, "usage: %s [seconds] [pairs (1-%d)]\n", argv[0],
			kMaxPairs);
		return 2;
	}

	for (int i = 0; i < pairCount; i++) {
		Pair& pair = sPairs[i];
		pair.index = i;
		pair.work = create_sem(0, "work");
		pair.done = create_sem(0, "done");
		pair.worker = spawn_thread(worker_thread, "worker", B_NORMAL_PRIORITY,
			&pair);
		pair.controller = spawn_thread(controller_thread, "controller",
			B_NORMAL_PRIORITY, &pair);
		resume_thread(pair.worker);
		resume_thread(pair.controller);
	}

	snooze((bigtime_t)seconds * 1000000);
	sQuit = true;

	int64 rounds = 0;
	int64 lost = 0;
	int64 slow = 0;
	for (int i = 0; i < pairCount; i++) {
		Pair& pair = sPairs[i];
		status_t result;
		wait_for_thread(pair.controller, &result);
	}
	sStopWorkers = true;
	for (int i = 0; i < pairCount; i++) {
		Pair& pair = sPairs[i];
		status_t result;
		resume_thread(pair.worker);
		release_sem(pair.work);
		wait_for_thread(pair.worker, &result);
		rounds += pair.rounds;
		lost += pair.lost;
		slow += pair.slow;
	}

	printf("%" B_PRId64 " suspend/resume rounds in %d s on %d pairs, %"
		B_PRId64 " resumes lost, %" B_PRId64 " slow\n", rounds, seconds,
		pairCount, lost, slow);
	return lost > 0 ? 1 : 0;
}
