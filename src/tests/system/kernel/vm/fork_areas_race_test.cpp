/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	fork() while other threads map, unmap, resize and protect memory
	(airos-works/haiku#677).

	- fork() must not fail.
	- The child must get the areas as they were at one time. The threads map
	  memory, fill it, and only then publish its address; they take the address
	  back before they unmap it. So whatever address the child finds published
	  has to be there, with the right contents and protection.

	Usage: fork_areas_race_test [seconds [threads]]
*/


#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const int kMaxThreads = 64;
static const size_t kWindow = 64 * B_PAGE_SIZE;

struct Published {
	uint32* volatile	address;
	size_t volatile		pages;
	char				padding[B_PAGE_SIZE - 2 * sizeof(void*)];
};

// Two copies, at the lowest and the highest address we can get, as fork() goes
// through the areas in the order of their addresses.
static Published* sLow;
static Published* sHigh;
static uint8* sWindows;
static bigtime_t sEnd;
static int32 sRounds;
static int32 sFailures;
static int sThreadCount;


static uint32
next_random(uint32& state)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}


static void
publish(int index, uint32* address, size_t pages)
{
	Published* published[] = {&sLow[index], &sHigh[index]};
	for (int i = 0; i < 2; i++) {
		published[i]->address = NULL;
		__sync_synchronize();
		published[i]->pages = pages;
		__sync_synchronize();
		published[i]->address = address;
	}
	__sync_synchronize();
}


static status_t
mapper(void* data)
{
	const int index = (int)(addr_t)data;
	uint32 random = 7919 * index + 1;
	uint8* window = sWindows + index * kWindow;

	while (system_time() < sEnd) {
		// Sometimes anywhere, sometimes overlapping what was there before
		size_t pages = 1 + next_random(random) % 16;
		const bool fixed = next_random(random) % 3 != 0;
		void* where = fixed
			? window + next_random(random) % (64 - 32) * B_PAGE_SIZE : NULL;
		uint32* address = (uint32*)mmap(where, pages * B_PAGE_SIZE,
			PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | (fixed ? MAP_FIXED : 0),
			-1, 0);
		if (address == MAP_FAILED
			|| mprotect(address, pages * B_PAGE_SIZE, PROT_READ | PROT_WRITE)
				!= 0) {
			atomic_add(&sFailures, 1);
			printf("FAILED: mmap: %s\n", strerror(errno));
			return B_ERROR;
		}
		for (size_t i = 0; i < pages; i++)
			address[i * B_PAGE_SIZE / 4] = 0x5a000000 | (index << 16) | i;

		publish(index, address, pages);
		if (next_random(random) % 4 == 0)
			snooze(next_random(random) % 300);
		publish(index, NULL, 0);

		// Never leave a hole in our window: memory another thread maps
		// anywhere could get there, and we would replace it later.
		if (fixed
			? mmap(address, pages * B_PAGE_SIZE, PROT_NONE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED
			: munmap(address, pages * B_PAGE_SIZE) != 0) {
			atomic_add(&sFailures, 1);
			printf("FAILED: unmapping: %s\n", strerror(errno));
			return B_ERROR;
		}
		atomic_add(&sRounds, 1);
	}
	return B_OK;
}


static status_t
short_thread(void*)
{
	return B_OK;
}


static status_t
thread_starter(void*)
{
	while (system_time() < sEnd) {
		thread_id thread = spawn_thread(short_thread, "short",
			B_NORMAL_PRIORITY, NULL);
		status_t result;
		if (thread >= 0)
			wait_for_thread(thread, &result);
	}
	return B_OK;
}


static status_t
area_resizer(void*)
{
	while (system_time() < sEnd) {
		void* address;
		area_id area = create_area("resized", &address, B_ANY_ADDRESS,
			B_PAGE_SIZE, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
		if (area < 0)
			continue;
		// may fail when there is no room
		if (resize_area(area, 4 * B_PAGE_SIZE) == B_OK)
			((uint32*)address)[3 * B_PAGE_SIZE / 4] = 1;
		delete_area(area);
	}
	return B_OK;
}


/*!	In the child: 0, if all that is published is right. */
static int
check()
{
	for (int side = 0; side < 2; side++) {
		for (int index = 0; index < sThreadCount; index++) {
			Published& published = side == 0 ? sLow[index] : sHigh[index];
			uint32* address = published.address;
			if (address == NULL)
				continue;
			const size_t pages = published.pages;
			for (size_t i = 0; i < pages; i++) {
				// (written back, as it must be writable, too)
				volatile uint32& value = address[i * B_PAGE_SIZE / 4];
				const uint32 found = value;
				if (found != (0x5a000000 | (index << 16) | i))
					return 2;
				value = found;
			}
		}
	}
	return 0;
}


static void
crashed(int)
{
	_exit(3);
}


int
main(int argc, char** argv)
{
	const int seconds = argc > 1 ? atoi(argv[1]) : 10;
	sThreadCount = argc > 2 ? atoi(argv[2]) : 8;
	if (sThreadCount < 1 || sThreadCount > kMaxThreads)
		return 1;

	const size_t size = kMaxThreads * sizeof(Published);
	sWindows = (uint8*)mmap(NULL, kMaxThreads * kWindow, PROT_NONE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	void* low = (void*)0x10000000;
	area_id lowArea = create_area("low", &low, B_BASE_ADDRESS, size, B_NO_LOCK,
		B_READ_AREA | B_WRITE_AREA);
#if defined(__riscv)
	// Sv39 has 256 GiB of user space, with stacks starting at 192 GiB.
	void* high = (void*)0x2f00000000;
#else
	void* high = (void*)0x7f0000000000;
#endif
	area_id highArea = create_area("high", &high, B_BASE_ADDRESS, size,
		B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	if (sWindows == MAP_FAILED || lowArea < 0 || highArea < 0) {
		printf("FAILED: no memory\n");
		return 1;
	}
	sLow = (Published*)low;
	sHigh = (Published*)high;

	signal(SIGSEGV, crashed);
	signal(SIGBUS, crashed);
	alarm(seconds + 60);

	sEnd = system_time() + seconds * 1000000LL;
	thread_id threads[kMaxThreads + 2];
	int count = 0;
	for (int i = 0; i < sThreadCount; i++) {
		threads[count++] = spawn_thread(mapper, "mapper", B_NORMAL_PRIORITY,
			(void*)(addr_t)i);
	}
	threads[count++] = spawn_thread(thread_starter, "starter",
		B_NORMAL_PRIORITY, NULL);
	threads[count++] = spawn_thread(area_resizer, "resizer", B_NORMAL_PRIORITY,
		NULL);
	for (int i = 0; i < count; i++)
		resume_thread(threads[i]);

	int forks = 0, failed = 0, wrong = 0, crashes = 0, other = 0, error = 0;
	bigtime_t forkTime = 0, longest = 0;
	while (system_time() < sEnd) {
		const bigtime_t start = system_time();
		pid_t child = fork();
		if (child == 0)
			_exit(check());
		const bigtime_t time = system_time() - start;
		forkTime += time;
		if (time > longest)
			longest = time;

		forks++;
		if (child < 0) {
			failed++;
			error = errno;
			continue;
		}
		int status = -1;
		waitpid(child, &status, 0);
		if (!WIFEXITED(status))
			other++;
		else if (WEXITSTATUS(status) == 2)
			wrong++;
		else if (WEXITSTATUS(status) == 3)
			crashes++;
		else if (status != 0)
			other++;
	}

	for (int i = 0; i < count; i++) {
		status_t result;
		wait_for_thread(threads[i], &result);
	}

	printf("%d calls of fork(), %.0f us each (longest %.1f ms), %" B_PRId32
		" mappings\n", forks, (double)forkTime / (forks > 0 ? forks : 1),
		longest / 1000.0, sRounds);
	printf("%d failed (%s)\n%d children missed memory\n%d had wrong contents\n"
		"%d ended otherwise\n", failed, failed > 0 ? strerror(error) : "-",
		crashes, wrong, other);
	const bool good = forks > 0 && failed + wrong + crashes + other == 0
		&& sFailures == 0;
	printf("%s\n", good ? "PASSED" : "FAILED");
	return good ? 0 : 1;
}
