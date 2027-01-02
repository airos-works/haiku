/*
 * Copyright 2027, air/OS.
 * Distributed under the terms of the MIT License.
 */

// scheduler_share_test [threads [seconds [KiB per thread]]]
// Compare both the spread and the sum of the work. On a quiet machine try
// one, one and a half and two busy threads per processor.

#include <OS.h>

#include <stdio.h>
#include <stdlib.h>


struct Worker {
	thread_id thread;
	volatile uint32* memory;
	uint64 work;
};


static sem_id sStart;
static bigtime_t sBegin;
static bigtime_t sEnd;
static uint32 sMask;


static int32
run(void* cookie)
{
	Worker& worker = *(Worker*)cookie;
	if (acquire_sem(sStart) != B_OK)
		return 1;

	uint32 index = 0;
	uint64 work = 0;
	while (system_time() < sEnd) {
		// One cache line per access. Include warm-up time before measuring.
		for (int i = 0; i < 4096; i++) {
			worker.memory[index]++;
			index = (index + 16) & sMask;
		}
		if (system_time() >= sBegin)
			work++;
	}
	worker.work = work;
	return 0;
}


int
main(int argc, char** argv)
{
	system_info info;
	if (get_system_info(&info) != B_OK)
		return 1;
	int count = argc > 1 ? atoi(argv[1]) : info.cpu_count * 3 / 2;
	int seconds = argc > 2 ? atoi(argv[2]) : 5;
	int size = argc > 3 ? atoi(argv[3]) : 32;
	if (count < 1 || count > 1024 || seconds < 1 || seconds > 600
		|| size < 1 || size > 16384 || (size & (size - 1)) != 0) {
		fprintf(stderr, "usage: %s [threads [seconds [power-of-two KiB]]]\n",
			argv[0]);
		return 1;
	}

	sMask = size * 1024 / sizeof(uint32) - 1;
	Worker* workers = (Worker*)calloc(count, sizeof(Worker));
	sStart = create_sem(0, "start workers");
	if (workers == NULL || sStart < 0)
		return 1;

	for (int i = 0; i < count; i++) {
		Worker& worker = workers[i];
		worker.memory = (uint32*)calloc(size, 1024);
		if (worker.memory == NULL)
			return 1;
		worker.thread = spawn_thread(run, "worker", B_NORMAL_PRIORITY, &worker);
		if (worker.thread < 0 || resume_thread(worker.thread) != B_OK)
			return 1;
	}

	sBegin = system_time() + 500000;
	sEnd = sBegin + (bigtime_t)seconds * 1000000;
	if (release_sem_etc(sStart, count, 0) != B_OK)
		return 1;

	uint64 total = 0;
	uint64 least = UINT64_MAX;
	uint64 most = 0;
	for (int i = 0; i < count; i++) {
		Worker& worker = workers[i];
		status_t result;
		if (wait_for_thread(worker.thread, &result) != B_OK || result != 0)
			return 1;
		least = min_c(least, worker.work);
		most = max_c(most, worker.work);
		total += worker.work;
		free((void*)worker.memory);
	}
	delete_sem(sStart);
	free(workers);
	if (least == 0)
		return 1;
	printf("%d threads %d KiB: max/min %.3f, %.0f batches/s\n",
		count, size, (double)most / least, (double)total / seconds);
	return 0;
}
