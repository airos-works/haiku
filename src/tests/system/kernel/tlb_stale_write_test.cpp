/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Does a CPU ever go on using a translation that has been taken away?

	Threads write to a page all the time, from as many CPUs as there are. The
	main thread of the team makes the page read-only, or replaces the area it
	belongs to with another one. Once the system call has returned, no write may
	arrive in the page anymore: one that does went through a stale TLB entry.
	Several teams do that at once, more threads than CPUs in all, so that CPUs
	change between address spaces and go idle in between, too.

	usage: tlb_stale_write_test [seconds [teams [threads per team]]]
*/


#include <OS.h>

#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>


static const int kMaxThreads = 64;
static const int kPages = 4;
static const size_t kSize = kPages * B_PAGE_SIZE;
static const int kSlots = B_PAGE_SIZE / sizeof(int32);

static volatile int32* sPages;
static volatile int32 sAccessible;
static volatile int32 sQuit;
static volatile int32 sWrites[kMaxThreads][16];


static void
segv_handler(int)
{
	// The page is not writable at the moment. Wait until it is again, and
	// repeat the access by returning.
	for (int i = 0; sAccessible == 0 && sQuit == 0; i++) {
		if (i > 200)
			snooze(50);
	}
	if (sQuit != 0)
		exit_thread(0);
}


static status_t
writer(void* data)
{
	const int slot = (int)(addr_t)data;
	unsigned int random = slot * 7919 + getpid();

	for (int32 i = 1; sQuit == 0; i++) {
		sPages[(i % kPages) * kSlots + slot] = i;
		sWrites[slot][0]++;

		if (i % 4096 == 0) {
			// let the CPU go idle, or run someone else
			random = random * 1103515245 + 12345;
			if (random % 3 == 0)
				snooze(random % 200);
			else if (random % 3 == 1)
				sched_yield();
		}
	}
	return B_OK;
}


/*!	Whether the pages stay as they are for a moment. */
static bool
check_unchanged(const volatile int32* pages, int threads, const char* what)
{
	int32 before[kPages][kMaxThreads];
	for (int page = 0; page < kPages; page++) {
		for (int i = 0; i < threads; i++)
			before[page][i] = pages[page * kSlots + i];
	}

	const bigtime_t end = system_time() + 20;
	do {
		for (int page = 0; page < kPages; page++) {
			for (int i = 0; i < threads; i++) {
				int32 now = pages[page * kSlots + i];
				if (now != before[page][i]) {
					printf("FAILED: thread %d wrote page %d after %s: %d -> "
						"%d\n", i, page, what, (int)before[page][i], (int)now);
					return false;
				}
			}
		}
	} while (system_time() < end);
	return true;
}


static int
run_team(int threads, bigtime_t duration)
{
	signal(SIGSEGV, &segv_handler);
	signal(SIGBUS, &segv_handler);

	// two areas, that take turns at the address the threads write to
	void* backing[2];
	area_id backingAreas[2];
	for (int i = 0; i < 2; i++) {
		backing[i] = NULL;
		backingAreas[i] = create_area("tlb test backing", &backing[i],
			B_ANY_ADDRESS, kSize, B_NO_LOCK,
			B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
		if (backingAreas[i] < 0) {
			printf("FAILED: create_area(): %s\n", strerror(backingAreas[i]));
			return 1;
		}
		memset(backing[i], 0, kSize);
	}

	void* address = NULL;
	area_id mapped = clone_area("tlb test", &address, B_ANY_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, backingAreas[0]);
	if (mapped < 0) {
		printf("FAILED: clone_area(): %s\n", strerror(mapped));
		return 1;
	}
	sPages = (volatile int32*)address;
	sAccessible = 1;

	thread_id ids[kMaxThreads];
	for (int i = 0; i < threads; i++) {
		ids[i] = spawn_thread(&writer, "tlb writer", B_NORMAL_PRIORITY,
			(void*)(addr_t)i);
		resume_thread(ids[i]);
	}

	int result = 0;
	int which = 0;
	int32 protects = 0;
	int32 replacements = 0;
	const bigtime_t end = system_time() + duration;
	for (int round = 0; system_time() < end && result == 0; round++) {
		sAccessible = 0;
		if (round % 4 != 3) {
			// one page, or all of them
			const size_t size = round % 4 == 0 ? kSize : B_PAGE_SIZE;
			if (mprotect(address, size, PROT_READ) != 0) {
				perror("FAILED: mprotect()");
				result = 1;
				break;
			}
			if (size == kSize) {
				if (!check_unchanged(sPages, threads, "mprotect()"))
					result = 1;
			} else {
				int32 before = sPages[0];
				for (int i = 0; i < 100; i++) {
					if (sPages[0] != before) {
						printf("FAILED: page written after mprotect()\n");
						result = 1;
						break;
					}
				}
			}
			mprotect(address, size, PROT_READ | PROT_WRITE);
			protects++;
		} else {
			delete_area(mapped);
			if (!check_unchanged((int32*)backing[which], threads,
					"delete_area()")) {
				result = 1;
			}
			which ^= 1;
			mapped = clone_area("tlb test", &address, B_EXACT_ADDRESS,
				B_READ_AREA | B_WRITE_AREA, backingAreas[which]);
			if (mapped < 0) {
				printf("FAILED: clone_area(): %s\n", strerror(mapped));
				result = 1;
				break;
			}
			replacements++;
		}
		sAccessible = 1;
		if (round % 8 == 0)
			snooze(20);
	}

	sQuit = 1;
	int64 writes = 0;
	for (int i = 0; i < threads; i++) {
		status_t status;
		if (wait_for_thread_etc(ids[i], B_RELATIVE_TIMEOUT, 20000000, &status)
				!= B_OK) {
			printf("FAILED: thread %d does not end\n", i);
			result = 1;
		}
		writes += (uint32)sWrites[i][0];
	}

	printf("team %d: %d protections, %d replacements, %lld writes: %s\n",
		(int)getpid(), (int)protects, (int)replacements, (long long)writes,
		result == 0 ? "ok" : "FAILED");
	fflush(stdout);
	if (protects < 10 || replacements < 3) {
		printf("FAILED: too few rounds to say anything\n");
		result = 1;
	}
	return result;
}


int
main(int argc, char** argv)
{
	system_info info;
	get_system_info(&info);

	const int seconds = argc > 1 ? atoi(argv[1]) : 5;
	const int teams = argc > 2 ? atoi(argv[2]) : 3;
	int threads = argc > 3 ? atoi(argv[3]) : info.cpu_count;
	if (threads > kMaxThreads)
		threads = kMaxThreads;

	pid_t children[64];
	int count = 0;
	for (; count < teams && count < 64; count++) {
		children[count] = fork();
		if (children[count] == 0)
			_exit(run_team(threads, seconds * 1000000LL));
		if (children[count] < 0) {
			perror("FAILED: fork()");
			break;
		}
	}

	int result = count == teams ? 0 : 1;
	const bigtime_t deadline = system_time() + (seconds + 60) * 1000000LL;
	for (int i = 0; i < count; i++) {
		int status = 0;
		pid_t pid;
		while ((pid = waitpid(children[i], &status, WNOHANG)) == 0) {
			if (system_time() > deadline) {
				printf("FAILED: team %d hangs\n", (int)children[i]);
				kill(children[i], SIGKILL);
				result = 1;
				break;
			}
			snooze(20000);
		}
		if (pid > 0 && (!WIFEXITED(status) || WEXITSTATUS(status) != 0))
			result = 1;
	}

	printf("%s\n", result == 0 ? "PASSED" : "FAILED");
	return result;
}
