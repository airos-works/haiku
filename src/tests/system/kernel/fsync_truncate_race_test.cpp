/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	fsync() of a file whose pages are freed while it writes them.

	write_modified_page_range_synchronously() unlocks the file's cache to
	write each run of modified pages. Its page iterator held the page after
	the run, and nothing kept that page in the cache meanwhile: a truncate
	could free it and an anonymous cache take it, and the walk went on in
	that cache, writing its pages to swap (a panic in swap_slot_alloc()
	without a swap file) or following a page that was free.

	The file here has modified and clean pages in turn, so that every
	modified page is a run of its own and the cache is unlocked after each.
	One thread fsync()s it, one truncates it to half and grows it again, and
	others keep anonymous memory written so that freed pages are taken again
	at once. A kernel with the bug panics or corrupts memory within seconds
	to minutes; a fixed one runs to the end.

	The freed pages are only taken again by anonymous memory once no cleared
	pages are left, so the anonymous threads together should map close to
	all free memory (but not more: mapping fails beyond it).

	Usage: fsync_truncate_race_test [seconds [directory [MiB per anonymous
		thread [anonymous threads]]]]
*/


#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <OS.h>


static const size_t kPageSize = B_PAGE_SIZE;
static const size_t kFilePages = 4096;
	// 16 MiB
static size_t sAnonymousSize = 64 * 1024 * 1024;
static int sAnonymousThreads = 2;
static const int kMaxAnonymousThreads = 16;

static volatile bool sStop = false;
static int sFD = -1;
static int64 sFsyncs = 0;
static int64 sTruncates = 0;
static int64 sAnonymousRounds = 0;
static volatile int sErrors = 0;


static void*
fsync_thread(void*)
{
	char buffer[kPageSize];
	uint32 round = 0;
	while (!sStop) {
		round++;
		memset(buffer, (int)(round & 0xff), sizeof(buffer));

		// Read the odd pages (clean in the cache) and write the even ones
		// (modified): every modified page is its own run.
		for (size_t page = 0; page < kFilePages && !sStop; page++) {
			off_t offset = (off_t)page * kPageSize;
			ssize_t result;
			if ((page & 1) == 0)
				result = pwrite(sFD, buffer, kPageSize, offset);
			else
				result = pread(sFD, buffer, kPageSize, offset);
			if (result < 0) {
				fprintf(stderr, "page %zu: %s\n", page, strerror(errno));
				sErrors++;
				sStop = true;
				return NULL;
			}
		}

		if (fsync(sFD) != 0) {
			fprintf(stderr, "fsync(): %s\n", strerror(errno));
			sErrors++;
			sStop = true;
			return NULL;
		}
		atomic_add64(&sFsyncs, 1);
	}
	return NULL;
}


static void*
truncate_thread(void*)
{
	uint32 seed = (uint32)system_time();
	while (!sStop) {
		// Somewhere in the file, so that the pages fsync() has not reached
		// yet go away while it writes.
		seed = seed * 1103515245 + 12345;
		// (and every other time in the middle of a page)
		off_t size = (off_t)((seed >> 8) % kFilePages) * kPageSize
			+ (seed >> 7) % 2 * (kPageSize / 2 + 1);
		if (ftruncate(sFD, size) != 0
			|| ftruncate(sFD, (off_t)kFilePages * kPageSize) != 0) {
			fprintf(stderr, "ftruncate(): %s\n", strerror(errno));
			sErrors++;
			sStop = true;
			return NULL;
		}
		atomic_add64(&sTruncates, 1);
		snooze(200 + (seed >> 20) % 2000);
	}
	return NULL;
}


static void*
anonymous_thread(void*)
{
	while (!sStop) {
		uint8* memory = (uint8*)mmap(NULL, sAnonymousSize,
			PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (memory == MAP_FAILED) {
			snooze(10000);
			continue;
		}
		for (size_t offset = 0; offset < sAnonymousSize && !sStop;
				offset += kPageSize) {
			memory[offset] = (uint8)offset;
		}
		munmap(memory, sAnonymousSize);
		atomic_add64(&sAnonymousRounds, 1);
	}
	return NULL;
}


int
main(int argc, char** argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 60;
	const char* directory = argc > 2 ? argv[2] : "/boot/home";
	if (argc > 3)
		sAnonymousSize = (size_t)atol(argv[3]) * 1024 * 1024;
	if (argc > 4)
		sAnonymousThreads = atoi(argv[4]);
	if (sAnonymousThreads < 0 || sAnonymousThreads > kMaxAnonymousThreads)
		sAnonymousThreads = kMaxAnonymousThreads;

	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/fsync_truncate_race_test.%d", directory,
		(int)getpid());
	sFD = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (sFD < 0) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return 1;
	}

	// Put the whole file on disk first, so that the pages read later are
	// clean.
	char buffer[kPageSize];
	memset(buffer, 0x5a, sizeof(buffer));
	for (size_t page = 0; page < kFilePages; page++) {
		if (write(sFD, buffer, kPageSize) != (ssize_t)kPageSize) {
			fprintf(stderr, "write: %s\n", strerror(errno));
			return 1;
		}
	}
	fsync(sFD);

	pthread_t fsyncThread, truncateThread;
	pthread_t anonymousThreads[kMaxAnonymousThreads];
	pthread_create(&fsyncThread, NULL, fsync_thread, NULL);
	pthread_create(&truncateThread, NULL, truncate_thread, NULL);
	for (int i = 0; i < sAnonymousThreads; i++)
		pthread_create(&anonymousThreads[i], NULL, anonymous_thread, NULL);

	bigtime_t end = system_time() + (bigtime_t)seconds * 1000000;
	while (!sStop && system_time() < end) {
		snooze(5000000);
		printf("%" B_PRId64 " fsync, %" B_PRId64 " truncate, %" B_PRId64
			" anonymous rounds\n", sFsyncs, sTruncates, sAnonymousRounds);
		fflush(stdout);
	}
	sStop = true;

	pthread_join(fsyncThread, NULL);
	pthread_join(truncateThread, NULL);
	for (int i = 0; i < sAnonymousThreads; i++)
		pthread_join(anonymousThreads[i], NULL);

	close(sFD);
	unlink(path);

	if (sErrors != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS: %" B_PRId64 " fsync, %" B_PRId64 " truncate\n", sFsyncs,
		sTruncates);
	return 0;
}
