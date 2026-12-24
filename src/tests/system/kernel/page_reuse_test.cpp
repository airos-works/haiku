/*
 * Copyright 2026, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */


/*!	Do pages that were given back still get accessed by their previous owner?

	Several processes each have a window of pages at the same address. Threads
	write words with their process' ID to it, and look for such with another one.
	Another thread replaces parts of the window all the time, so that the pages go
	to other processes. Whoever then finds a word of another process has met a
	CPU that used an old TLB entry.

	The processes also fork: the child's copy must not change, although the
	parent's threads go on writing. The threads sleep for short, random times, so
	that CPUs go idle and change between address spaces. Threads and processes
	come and go, which puts page tables and kernel stacks to new use.

	Usage: page_reuse_test [seconds [processes [threads]]]
*/


#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const int kPages = 32;
static const int kWords = B_PAGE_SIZE / sizeof(uint64);
static const int kMaxThreads = 60;
static const int kSamples = 16;
	// words of each page that a forked child looks at

static volatile uint64* const sWindow = (volatile uint64*)0x30000000000;

struct Results {
	int32	errors;
	int32	processes;
	int32	finished;
	int32	forks;
	int32	replacements;
	int32	threads;
	int64	writes;
};

static Results* sResults;
	// shared by all processes
static int32 sStop;
static uint64 sTag;


static void
report(const char* what, int page, uint64 value)
{
	if (atomic_add(&sResults->errors, 1) >= 20)
		return;

	char buffer[160];
	int length = snprintf(buffer, sizeof(buffer), "process %d, page %d: %s "
		"(%#llx)\n", (int)getpid(), page, what, (unsigned long long)value);
	write(STDOUT_FILENO, buffer, length);
}


static uint32
next_random(uint32& seed)
{
	seed = seed * 1103515245u + 12345;
	return seed >> 8;
}


static void
page_missing(int)
{
	// It is being replaced: repeat the access.
	if (atomic_get(&sStop) != 0)
		pthread_exit(NULL);
	snooze(20);
}


static void
page_missing_in_child(int)
{
	// The fork came while a part was being replaced.
	_exit(0);
}


static void*
writer(void* data)
{
	const int slot = (int)(addr_t)data;
	uint32 seed = slot * 7919 + getpid() * 31;
	int64 writes = 0;

	while (atomic_get(&sStop) == 0) {
		for (int i = next_random(seed) % 3000; i > 0; i--) {
			int page = next_random(seed) % kPages;
			int word = slot * 8 + next_random(seed) % 8;
			sWindow[page * kWords + word] = sTag | (uint32)writes++;

			page = next_random(seed) % kPages;
			uint64 value = sWindow[page * kWords + next_random(seed) % kWords];
			if (value != 0 && (value & 0xffffffff00000000ull) != sTag)
				report("a word of another process", page, value);
		}

		switch (next_random(seed) % 5) {
			case 0:
				snooze(next_random(seed) % 300);
				break;
			case 1:
				sched_yield();
				break;
			case 2:
				snooze(1);
				break;
		}
	}

	atomic_add64(&sResults->writes, writes);
	return NULL;
}


static void*
replacer(void*)
{
	uint32 seed = getpid() * 77;
	while (atomic_get(&sStop) == 0) {
		int first = next_random(seed) % kPages;
		size_t size = (1 + next_random(seed) % (kPages - first)) * B_PAGE_SIZE;
		void* address = (void*)(sWindow + first * kWords);
		if (next_random(seed) % 2 == 0)
			munmap(address, size);
		if (mmap(address, size, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != address) {
			if (errno != ENOMEM) {
				report("mmap() failed", first, errno);
				break;
			}
			snooze(1000);
			continue;
		}
		atomic_add(&sResults->replacements, 1);

		if (next_random(seed) % 4 == 0)
			snooze(next_random(seed) % 200);
	}
	return NULL;
}


static void*
do_nothing(void*)
{
	return NULL;
}


/*!	In a forked child, which only has this thread. */
static void
check_copy()
{
	signal(SIGSEGV, &page_missing_in_child);
	signal(SIGBUS, &page_missing_in_child);

	static uint64 before[kPages][kSamples];
	for (int page = 0; page < kPages; page++) {
		for (int i = 0; i < kSamples; i++)
			before[page][i] = sWindow[page * kWords + i * 8];
	}

	const bigtime_t end = system_time() + 500;
	do {
		for (int page = 0; page < kPages; page++) {
			for (int i = 0; i < kSamples; i++) {
				uint64 value = sWindow[page * kWords + i * 8];
				if (value != before[page][i]) {
					report("the parent wrote to the child's copy", page, value);
					_exit(1);
				}
			}
		}
	} while (system_time() < end);
	_exit(0);
}


static void
run_process(int threadCount, bigtime_t end)
{
	signal(SIGSEGV, &page_missing);
	signal(SIGBUS, &page_missing);
	sTag = (uint64)getpid() << 32;

	pthread_t threads[kMaxThreads];
	pthread_t replacerThread;
	if (mmap((void*)sWindow, kPages * B_PAGE_SIZE, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != (void*)sWindow) {
		report("mmap() failed", 0, errno);
		_exit(1);
	}
	for (int i = 0; i < threadCount; i++) {
		if (pthread_create(&threads[i], NULL, &writer, (void*)(addr_t)i) != 0)
			threadCount = i;
	}
	if (pthread_create(&replacerThread, NULL, &replacer, NULL) != 0) {
		report("could not start", 0, 0);
		_exit(1);
	}

	uint32 seed = getpid();
	end = min_c(end, system_time() + 200000 + next_random(seed) % 1500000);
	while (system_time() < end) {
		if (next_random(seed) % 3 == 0) {
			pid_t child = fork();
			if (child == 0)
				check_copy();
			if (child > 0) {
				while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
					;
				atomic_add(&sResults->forks, 1);
			}
		}

		pthread_t thread;
		if (pthread_create(&thread, NULL, &do_nothing, NULL) == 0) {
			pthread_join(thread, NULL);
			atomic_add(&sResults->threads, 1);
		}
		snooze(next_random(seed) % 2000);
	}

	// Half of them just go, with all their threads running.
	if (next_random(seed) % 2 == 0) {
		atomic_set(&sStop, 1);
		for (int i = 0; i < threadCount; i++)
			pthread_join(threads[i], NULL);
		pthread_join(replacerThread, NULL);
	}
	atomic_add(&sResults->finished, 1);
	_exit(0);
}


int
main(int argc, char** argv)
{
	system_info info;
	get_system_info(&info);

	const int seconds = argc > 1 ? atoi(argv[1]) : 10;
	const int processes = argc > 2 ? atoi(argv[2]) : info.cpu_count + 2;
	const int threads = argc > 3 ? min_c(atoi(argv[3]), kMaxThreads) : 3;
	if (seconds < 1 || processes < 1 || threads < 1) {
		fprintf(stderr, "usage: %s [seconds [processes [threads]]]\n", argv[0]);
		return 1;
	}

	sResults = (Results*)mmap(NULL, B_PAGE_SIZE, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (sResults == MAP_FAILED) {
		perror("mmap");
		return 1;
	}

	const bigtime_t end = system_time() + seconds * 1000000LL;
	while (system_time() < end) {
		// (Those that crash do not count as finished, and are missed below.)
		// Once the time is up children end at once, so look at it here, too.
		while (sResults->processes - atomic_get(&sResults->finished)
				< processes && system_time() < end) {
			fflush(stdout);
			pid_t child = fork();
			if (child == 0)
				run_process(threads, end);
			if (child < 0)
				break;
			sResults->processes++;
		}
		while (waitpid(-1, NULL, WNOHANG) > 0)
			;
		snooze(5000);
	}

	const bigtime_t deadline = system_time() + 60000000;
	while (atomic_get(&sResults->finished) < sResults->processes
		&& system_time() < deadline) {
		snooze(20000);
		while (waitpid(-1, NULL, WNOHANG) > 0)
			;
	}
	const int missing = sResults->processes - sResults->finished;
	if (missing > 0)
		printf("%d processes have crashed or hang\n", missing);

	printf("%d processes, %d forks, %d replacements, %d threads, %lld writes, "
		"%d errors\n", (int)sResults->processes, (int)sResults->forks,
		(int)sResults->replacements, (int)sResults->threads,
		(long long)sResults->writes, (int)sResults->errors);
	const bool passed = sResults->errors == 0 && missing == 0
		&& sResults->replacements > 0;
	printf("%s\n", passed ? "PASSED" : "FAILED");
	return passed ? 0 : 1;
}
