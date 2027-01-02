/*
 * Distributed under the terms of the MIT License.
 */

#include <InterruptAndWait.h>
#include <stdio.h>


static sem_id sReady;
static sem_id sWait;
static int32 sStop;
static int32 sTimeouts;


static int32
worker(void* data)
{
	bigtime_t delay = *(bigtime_t*)data;
	while (!atomic_get(&sStop)) {
		release_sem(sReady);
		// Widen the window between checking the flag and blocking.
		bigtime_t end = system_time() + delay;
		while (system_time() < end) {
		}

		if (acquire_sem_etc(sWait, 1, B_RELATIVE_TIMEOUT, 500000)
				== B_TIMED_OUT) {
			atomic_add(&sTimeouts, 1);
			break;
		}
	}
	return B_OK;
}


int
main()
{
	sReady = create_sem(0, "worker ready");
	sWait = create_sem(0, "worker wait");
	if (sReady < 0 || sWait < 0)
		return 1;

	for (int round = 0; round < 100; round++) {
		atomic_set(&sStop, 0);
		bigtime_t delay = round % 2 == 0 ? 10000 : 0;
		thread_id thread = spawn_thread(worker, "worker", B_NORMAL_PRIORITY,
			&delay);
		if (thread < 0 || resume_thread(thread) != B_OK
			|| acquire_sem(sReady) != B_OK) {
			return 1;
		}

		if (delay == 0)
			snooze(1000);
		atomic_set(&sStop, 1);
		if (BPrivate::InterruptAndWaitForThread(thread) != B_OK)
			return 1;
		if (atomic_get(&sTimeouts) != 0) {
			fprintf(stderr, "Worker timed out in round %d\n", round);
			return 1;
		}
	}

	delete_sem(sReady);
	delete_sem(sWait);
	puts("100 workers stopped without timing out");
	return 0;
}
