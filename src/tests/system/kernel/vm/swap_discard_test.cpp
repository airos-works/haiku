/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Drops pages with madvise(MADV_DONTNEED) while they are read from or written
	to swap space, and checks that they are zero afterwards, and that their old
	contents don't come back later.

	The pages of a mapping larger than the free memory belong to several threads
	in turn, so that a page is read from swap together with pages of the other
	threads. In each round one thread reads its pages in a small part of the
	mapping, and the others drop theirs there at the same time. No thread ever
	touches a page of another one. In every other part a thread has 16 pages in
	a row and drops them with a single call.

	swap_discard_test [-m <MiB>] [-t <seconds>]

	-m	how much memory to use, by default a quarter more than there is free
	-t	how long, 30 seconds by default

	Does nothing without enough swap space.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <OS.h>


static const uint32 kThreads = 4;
static const size_t kWindowPages = 64;
static const bigtime_t kStallLimit = 120 * 1000000LL;

static uint8* sBase;
static uint32* sGenerations;
	// what a page was filled with last, and whether it was dropped since
static const uint32 kDropped = 0x80000000;
static size_t sPages;
static bigtime_t sEnd;

static int32 sArrived;
static int32 sRound;
static int32 sStop;
static int64 sDropped;
static int32 sFailures;


static uint64
page_value(size_t page, uint32 generation)
{
	return (((uint64)page << 32) | generation) * 0x9e3779b97f4a7c15ull;
}


static void
fill_page(size_t page)
{
	const uint32 generation = (sGenerations[page] & ~kDropped) + 1;
	sGenerations[page] = generation;
	uint64* words = (uint64*)(sBase + page * B_PAGE_SIZE);
	for (size_t i = 0; i < B_PAGE_SIZE / 8; i++)
		words[i] = page_value(page, generation) + i;
}


static void
check_page(const char* when, size_t page)
{
	const uint32 generation = sGenerations[page];
	const bool dropped = (generation & kDropped) != 0;
	const uint64* words = (const uint64*)(sBase + page * B_PAGE_SIZE);
	for (size_t i = 0; i < B_PAGE_SIZE / 8; i++) {
		const uint64 expected = dropped ? 0 : page_value(page, generation) + i;
		if (words[i] == expected)
			continue;

		if (atomic_add(&sFailures, 1) < 10) {
			const bool isOld = dropped && words[i]
				== page_value(page, generation & ~kDropped) + i;
			fprintf(stderr, "FAIL %s: page %zu, word %zu: %#llx instead of "
				"%#llx%s\n", when, page, i, (unsigned long long)words[i],
				(unsigned long long)expected,
				isOld ? " (what it had before it was dropped)" : "");
		}
		return;
	}
}


static void
drop_pages(size_t page, size_t count)
{
	if (madvise(sBase + page * B_PAGE_SIZE, count * B_PAGE_SIZE,
			MADV_DONTNEED) != 0) {
		perror("FAIL madvise");
		_exit(1);
	}
	for (size_t i = 0; i < count; i++)
		sGenerations[page + i] |= kDropped;
	atomic_add64(&sDropped, count);
}


//!	Waits until all threads are here.
static void
next_round()
{
	const int32 round = atomic_get(&sRound);
	if (atomic_add(&sArrived, 1) == (int32)kThreads - 1) {
		if (system_time() >= sEnd)
			atomic_set(&sStop, 1);
		atomic_set(&sArrived, 0);
		atomic_add(&sRound, 1);
		return;
	}

	// (main() ends the test when this takes too long)
	for (uint32 i = 0; atomic_get(&sRound) == round; i++) {
		if (i > 2000)
			snooze(50);
	}
}


static status_t
worker(void* data)
{
	const uint32 self = (uint32)(addr_t)data;
	unsigned windowSeed = 1;
		// the same for all threads
	unsigned seed = self + 100;

	while (true) {
		next_round();
		if (atomic_get(&sStop) != 0)
			break;

		const uint32 round = (uint32)atomic_get(&sRound);
		const size_t window = ((size_t)rand_r(&windowSeed) * 31)
			% (sPages / kWindowPages) * kWindowPages;

		const size_t count = (window / kWindowPages) % 2 == 0 ? 1 : 16;

		for (size_t first = window + self * count;
				first < window + kWindowPages; first += kThreads * count) {
			const size_t end = first + count;

			if (round % kThreads == self) {
				for (size_t page = first; page < end; page++) {
					check_page("read", page);
					if (rand_r(&seed) % 4 == 0)
						fill_page(page);
				}
				continue;
			}

			// pages dropped earlier have to be zero still
			bool wereDropped = false;
			for (size_t page = first; page < end; page++) {
				if ((sGenerations[page] & kDropped) != 0) {
					check_page("later", page);
					fill_page(page);
					wereDropped = true;
				}
			}
			if (wereDropped)
				continue;

			drop_pages(first, count);
			if (rand_r(&seed) % 2 == 0) {
				for (size_t page = first; page < end; page++) {
					check_page("dropped", page);
					fill_page(page);
				}
			}
		}
	}

	return B_OK;
}


int
main(int argc, char** argv)
{
	size_t size = 0;
	int seconds = 30;
	int option;
	while ((option = getopt(argc, argv, "m:t:")) != -1) {
		switch (option) {
			case 'm':
				size = (size_t)strtoul(optarg, NULL, 0) << 20;
				break;
			case 't':
				seconds = atoi(optarg);
				break;
			default:
				fprintf(stderr, "usage: %s [-m <MiB>] [-t <seconds>]\n",
					argv[0]);
				return 2;
		}
	}

	disable_debugger(1);
	setvbuf(stdout, NULL, _IOLBF, 0);

	system_info info;
	get_system_info(&info);
	const uint64 freeMemory
		= (uint64)(info.max_pages - info.used_pages) * B_PAGE_SIZE;
	const uint64 freeSwap = (uint64)info.free_swap_pages * B_PAGE_SIZE;
	if (size == 0)
		size = freeMemory + freeMemory / 4;
	printf("%zu MiB in %d seconds; free: %" B_PRIu64 " MiB, swap: %" B_PRIu64
		" MiB\n", size >> 20, seconds, freeMemory >> 20, freeSwap >> 20);
	if (freeSwap < freeMemory / 2 || size > freeMemory + freeSwap / 4 * 3) {
		printf("not enough swap space for this test, nothing done\n");
		return 0;
	}

	sPages = size / B_PAGE_SIZE / kWindowPages * kWindowPages;
	size = sPages * B_PAGE_SIZE;
	sBase = (uint8*)mmap(NULL, size, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	sGenerations = (uint32*)mmap(NULL, sPages * sizeof(uint32),
		PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (sBase == MAP_FAILED || sGenerations == MAP_FAILED) {
		perror("FAIL mmap");
		return 1;
	}

	bigtime_t lastProgress = system_time();
	for (size_t page = 0; page < sPages; page++)
		fill_page(page);
	printf("filled in %" B_PRId64 " ms\n",
		(system_time() - lastProgress) / 1000);

	sEnd = system_time() + seconds * 1000000LL;
	thread_id threads[kThreads];
	for (uint32 i = 0; i < kThreads; i++) {
		threads[i] = spawn_thread(&worker, "worker", B_NORMAL_PRIORITY,
			(void*)(addr_t)i);
		if (threads[i] < 0) {
			fprintf(stderr, "FAIL spawn_thread: %s\n", strerror(threads[i]));
			return 1;
		}
	}
	for (uint32 i = 0; i < kThreads; i++)
		resume_thread(threads[i]);

	lastProgress = system_time();
	int32 lastRound = -1;
	while (atomic_get(&sStop) == 0) {
		snooze(100000);
		const int32 round = atomic_get(&sRound);
		if (round != lastRound) {
			lastRound = round;
			lastProgress = system_time();
		} else if (system_time() - lastProgress > kStallLimit) {
			fprintf(stderr, "FAIL no progress for %" B_PRId64 " s\n",
				kStallLimit / 1000000);
			_exit(1);
		}
	}
	for (uint32 i = 0; i < kThreads; i++) {
		status_t result;
		if (wait_for_thread_etc(threads[i], B_RELATIVE_TIMEOUT, kStallLimit,
				&result) != B_OK) {
			fprintf(stderr, "FAIL a thread did not end\n");
			_exit(1);
		}
	}

	for (size_t page = 0; page < sPages; page++)
		check_page("at the end", page);

	const int32 failures = atomic_get(&sFailures);
	printf("%" B_PRId32 " rounds, %" B_PRId64 " pages dropped, %" B_PRId32
		" with wrong contents\n", atomic_get(&sRound), atomic_get64(&sDropped),
		failures);
	if (failures != 0)
		return 1;
	printf("ok\n");
	return 0;
}
