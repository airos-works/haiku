/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Calls sync() while threads keep creating and writing files. sync() has to
	write what was there when it was called, not what comes after it: it must
	return even though there are always new files. Prints how long it took.

	Usage: sync_busy_writers_test [directory [seconds [writers [KB [limit]]]]]
		seconds:	for how long sync() is called again and again
		KB:			largest size of a file; with 0, each writer appends to one
					file all the time
		limit:		seconds a sync() may take at most
*/


#include <algorithm>
#include <vector>

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <OS.h>


static const int kMaxWriters = 64;
static const int kFilesPerWriter = 200;
static const size_t kBufferSize = 65536;
static const off_t kMaxGrowingSize = 256 * 1024 * 1024;

static char sBase[B_PATH_NAME_LENGTH];
static int sMaxSize;
static volatile bool sStop = false;
static int64 sBytes = 0;
static int64 sFiles = 0;
static int32 sErrors = 0;


static bool
write_some(int fd, const void* buffer, size_t size)
{
	const ssize_t written = write(fd, buffer, size);
	if (written < 0) {
		perror("write");
		atomic_add(&sErrors, 1);
		return false;
	}
	atomic_add64(&sBytes, written);
	return true;
}


static void*
writer(void* _index)
{
	const int index = (int)(addr_t)_index;
	unsigned seed = index * 77 + 5;
	char path[B_PATH_NAME_LENGTH + 64];
	void* buffer = malloc(kBufferSize);
	memset(buffer, index + 1, kBufferSize);

	for (int i = 0; !sStop; i++) {
		snprintf(path, sizeof(path), "%s/%d-%d", sBase, index,
			i % kFilesPerWriter);
		const int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
		if (fd < 0) {
			perror(path);
			atomic_add(&sErrors, 1);
			break;
		}

		off_t left = sMaxSize == 0 ? kMaxGrowingSize
			: (1 + rand_r(&seed) % sMaxSize) * 1024;
		while (left > 0 && (sMaxSize != 0 || !sStop)) {
			const size_t size = std::min(left, (off_t)kBufferSize);
			if (!write_some(fd, buffer, size))
				break;
			left -= size;
		}
		close(fd);
		atomic_add64(&sFiles, 1);
		if (sMaxSize == 0 || rand_r(&seed) % 8 == 0)
			unlink(path);
		if (atomic_get(&sErrors) != 0)
			break;
	}

	free(buffer);
	return NULL;
}


int
main(int argc, char** argv)
{
	const char* directory = argc > 1 ? argv[1] : ".";
	const int seconds = argc > 2 ? atoi(argv[2]) : 10;
	const int writers = std::min(argc > 3 ? atoi(argv[3]) : 4, kMaxWriters);
	sMaxSize = argc > 4 ? atoi(argv[4]) : 64;
	const int limit = argc > 5 ? atoi(argv[5]) : 60;

	snprintf(sBase, sizeof(sBase), "%s/sync_busy_writers_test.%d", directory,
		(int)getpid());
	if (mkdir(sBase, 0755) != 0) {
		perror(sBase);
		return 1;
	}

	pthread_t threads[kMaxWriters];
	for (int i = 0; i < writers; i++)
		pthread_create(&threads[i], NULL, writer, (void*)(addr_t)i);
	snooze(1000000);

	std::vector<bigtime_t> times;
	const bigtime_t start = system_time();
	const int64 bytesBefore = atomic_get64(&sBytes);
	do {
		const bigtime_t syncStart = system_time();
		sync();
		times.push_back(system_time() - syncStart);
		snooze(200000);
	} while (system_time() - start < seconds * 1000000LL);
	const bigtime_t elapsed = system_time() - start;
	const int64 bytes = atomic_get64(&sBytes) - bytesBefore;

	sStop = true;
	for (int i = 0; i < writers; i++)
		pthread_join(threads[i], NULL);

	for (int i = 0; i < writers; i++) {
		for (int k = 0; k < kFilesPerWriter; k++) {
			char path[B_PATH_NAME_LENGTH + 64];
			snprintf(path, sizeof(path), "%s/%d-%d", sBase, i, k);
			unlink(path);
		}
	}
	rmdir(sBase);

	std::sort(times.begin(), times.end());
	const bool passed = times.back() < limit * 1000000LL
		&& atomic_get(&sErrors) == 0;
	printf("%s: %d times sync() next to %d writers: median %.1f ms, longest "
		"%.1f ms\n", passed ? "PASSED" : "FAILED", (int)times.size(), writers,
		times[times.size() / 2] / 1000.0, times.back() / 1000.0);
	printf("they wrote %" B_PRId64 " files, %.1f MB/s\n", sFiles,
		(double)bytes / elapsed);
	return passed ? 0 : 1;
}
