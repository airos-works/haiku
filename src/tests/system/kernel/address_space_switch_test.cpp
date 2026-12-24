/*
 * Copyright 2026, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */


/*!	Many processes have different contents at the same address, and look whether
	they always see their own: after a thread switch, the TLB must not have
	entries of another process, however many there are (more than a CPU can tell
	apart by PCID or ASID).

	In each process a second thread replaces the pages by new ones while the
	first one waits, and wakes it up then. The CPU that thread ran on is idle or
	runs a kernel thread meanwhile, and may keep the address space loaded. When
	the thread goes on, it must see the new pages.

	Now and then a process ends, while its threads wait, and another one takes
	its place, so that page tables are freed that CPUs have just used.

	Usage: address_space_switch_test [seconds [processes]]
*/


#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const int kPages = 8;
static const int kRoundsPerProcess = 300;

struct Results {
	int32	finished;
	int32	failed;
};

static Results* sResults;
	// Shared by all processes: the kernel only remembers the last 32 dead
	// children, so their exit status can be lost.

static uint8* sPages;
static sem_id sRequest;
static sem_id sDone;
static volatile uint32 sGeneration;


static uint32
value_for(int page, uint32 generation)
{
	return (uint32)getpid() * 1000003u + generation * 101u + page;
}


static void
fill(uint8* pages, uint32 generation)
{
	for (int i = 0; i < kPages; i++)
		*(volatile uint32*)(pages + i * B_PAGE_SIZE) = value_for(i, generation);
}


static void
exit_process(bool failed)
{
	fflush(stdout);
	if (failed)
		atomic_add(&sResults->failed, 1);
	atomic_add(&sResults->finished, 1);
	_exit(failed ? 1 : 0);
}


/*!	Exits the process if a page does not have the right contents. */
static void
check(uint32 generation, const char* when)
{
	for (int i = 0; i < kPages; i++) {
		uint32 value = *(volatile uint32*)(sPages + i * B_PAGE_SIZE);
		if (value != value_for(i, generation)) {
			printf("process %d, round %u, page %d, %s: %#x instead of %#x\n",
				(int)getpid(), (unsigned)generation, i, when, (unsigned)value,
				(unsigned)value_for(i, generation));
			exit_process(true);
		}
	}
}


static void*
replace_pages(void*)
{
	while (acquire_sem(sRequest) == B_OK) {
		uint32 generation = sGeneration + 1;
		if (mmap(sPages, kPages * B_PAGE_SIZE, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != sPages) {
			perror("mmap");
			exit_process(true);
		}
		fill(sPages, generation);
		sGeneration = generation;
		release_sem(sDone);
	}
	return NULL;
}


static void
run_process(bigtime_t end)
{
	sPages = (uint8*)mmap((void*)0x20000000, kPages * B_PAGE_SIZE,
		PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	sRequest = create_sem(0, "request");
	sDone = create_sem(0, "done");
	pthread_t thread;
	if (sPages == MAP_FAILED || sRequest < 0 || sDone < 0
		|| pthread_create(&thread, NULL, &replace_pages, NULL) != 0) {
		printf("process %d could not start\n", (int)getpid());
		exit_process(true);
	}

	fill(sPages, 0);
	unsigned random = getpid();
	for (int round = 0; round < kRoundsPerProcess && system_time() < end;
			round++) {
		// after a wait without a change
		random = random * 1103515245u + 12345;
		snooze((random >> 8) % 500);
		check(sGeneration, "after a pause");

		// after a wait during which the other thread has replaced them
		release_sem(sRequest);
		if (acquire_sem_etc(sDone, 1, B_RELATIVE_TIMEOUT, 60000000) != B_OK) {
			printf("process %d: no answer for a minute\n", (int)getpid());
			exit_process(true);
		}
		check(sGeneration, "after a replacement");
	}

	// The other thread is waiting.
	exit_process(false);
}


int
main(int argc, char** argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 5;
	int count = argc > 2 ? atoi(argv[2]) : 100;
	if (seconds < 1 || count < 1) {
		fprintf(stderr, "usage: %s [seconds [processes]]\n", argv[0]);
		return 1;
	}

	sResults = (Results*)mmap(NULL, B_PAGE_SIZE, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (sResults == MAP_FAILED) {
		perror("mmap");
		return 1;
	}

	const bigtime_t end = system_time() + seconds * 1000000LL;
	int32 started = 0;
	int32 most = 0;
	while (system_time() < end && atomic_get(&sResults->failed) == 0) {
		int32 running = started - atomic_get(&sResults->finished);
		if (running < count) {
			fflush(stdout);
			pid_t pid = fork();
			if (pid == 0)
				run_process(end);
			if (pid > 0) {
				started++;
				most = max_c(most, running + 1);
			} else if (running == 0) {
				perror("fork");
				return 1;
			} else {
				// the system has no room for more, go on with these
				count = running;
			}
		} else
			snooze(1000);

		while (waitpid(-1, NULL, WNOHANG) > 0)
			;
	}

	// They all end by themselves, or give up after a minute.
	const bigtime_t deadline = system_time() + 90000000;
	while (atomic_get(&sResults->finished) < started) {
		if (system_time() > deadline) {
			printf("%" B_PRId32 " processes have crashed or hang\n",
				started - atomic_get(&sResults->finished));
			printf("FAILED\n");
			return 1;
		}
		snooze(10000);
		while (waitpid(-1, NULL, WNOHANG) > 0)
			;
	}

	printf("%" B_PRId32 " processes, up to %" B_PRId32 " at once, %" B_PRId32
		" failed\n", started, most, sResults->failed);
	if (sResults->failed != 0 || started == 0) {
		printf("FAILED\n");
		return 1;
	}
	printf("PASSED\n");
	return 0;
}
