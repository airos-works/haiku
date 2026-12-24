/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	resume_thread(), wait_for_thread() and pthread_join() must not interrupt a
	thread that is not suspended, no matter whether it blocks at that moment.
	suspend_thread() followed by resume_thread() has to interrupt it.
*/


#include <stdio.h>
#include <unistd.h>

#include <OS.h>


static sem_id sSemaphore;
static volatile bool sQuit;
static int32 sWaits;
static int32 sInterrupted;


static status_t
wait_often(void*)
{
	while (!sQuit) {
		if (acquire_sem_etc(sSemaphore, 1, B_RELATIVE_TIMEOUT, 20)
				== B_INTERRUPTED)
			atomic_add(&sInterrupted, 1);
		atomic_add(&sWaits, 1);
	}
	return B_OK;
}


static status_t
wait_once(void*)
{
	return acquire_sem_etc(sSemaphore, 1, B_RELATIVE_TIMEOUT, 10000000);
}


int
main()
{
	alarm(60);
	sSemaphore = create_sem(0, "never released");
	bool failed = false;

	thread_id thread = spawn_thread(&wait_often, "waits often",
		B_NORMAL_PRIORITY, NULL);
	resume_thread(thread);
	const bigtime_t end = system_time() + 2000000;
	int32 resumed = 0;
	while (system_time() < end) {
		resume_thread(thread);
		resumed++;
	}
	sQuit = true;
	status_t result;
	wait_for_thread(thread, &result);
	printf("%s: resumed %d times during %d waits, %d interrupted\n",
		sInterrupted == 0 ? "ok" : "FAILED", (int)resumed, (int)sWaits,
		(int)sInterrupted);
	failed |= sInterrupted != 0;

	thread = spawn_thread(&wait_once, "waits once", B_NORMAL_PRIORITY, NULL);
	resume_thread(thread);
	snooze(100000);
	suspend_thread(thread);
	snooze(10000);
	resume_thread(thread);
	wait_for_thread(thread, &result);
	printf("%s: suspended and resumed while waiting: %s\n",
		result == B_INTERRUPTED ? "ok" : "FAILED",
		result == B_INTERRUPTED ? "interrupted" : "not interrupted");
	failed |= result != B_INTERRUPTED;

	delete_sem(sSemaphore);
	return failed ? 1 : 0;
}
