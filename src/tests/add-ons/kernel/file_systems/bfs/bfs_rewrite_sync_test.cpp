/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Writes files, truncates them while the page writer may be busy with them,
	and writes them anew. After an fsync(), the disk must have the new contents:
	what the page writer had picked up before the truncation must not get there
	later.

	Usage: bfs_rewrite_sync_test <directory> [seconds [processes]]
*/


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const size_t kSize = 1024 * 1024;


static int
run(const char* directory, int index, bigtime_t end)
{
	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/rewrite%d", directory, index);
	uint8* buffer = (uint8*)malloc(kSize);
	srand(index + 1);
	int rounds = 0;
	int wrong = 0;

	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || buffer == NULL) {
		perror(path);
		return 2;
	}

	for (; system_time() < end; rounds++) {
		const uint8 oldValue = 1 + (rounds * 2) % 250;
		const uint8 newValue = oldValue + 1;
		memset(buffer, oldValue, kSize);
		if (pwrite(fd, buffer, kSize, 0) != (ssize_t)kSize) {
			perror("write");
			return 2;
		}
		snooze(rand() % 40000);

		memset(buffer, newValue, kSize);
		if (ftruncate(fd, 0) != 0
			|| pwrite(fd, buffer, kSize, 0) != (ssize_t)kSize
			|| fsync(fd) != 0) {
			perror("write anew");
			return 2;
		}
		snooze(rand() % 40000);

		// this takes the file out of the cache
		int uncached = open(path, O_RDONLY | O_NOCACHE);
		if (uncached < 0 || pread(uncached, buffer, kSize, 0)
				!= (ssize_t)kSize) {
			perror("read");
			return 2;
		}
		close(uncached);

		size_t count = 0;
		size_t first = 0;
		for (size_t i = kSize; i-- > 0;) {
			if (buffer[i] != newValue) {
				first = i;
				count++;
			}
		}
		if (count != 0) {
			if (wrong++ == 0) {
				fprintf(stderr, "%s, round %d: %zu bytes from %zu on are wrong, "
					"%#x instead of %#x%s\n", path, rounds, count, first,
					buffer[first], newValue,
					buffer[first] == oldValue ? ": from before the truncation"
						: "");
			}
		}
	}
	close(fd);
	unlink(path);
	printf("process %d: %d of %d rounds wrong\n", index, wrong, rounds);
	fflush(stdout);
	return wrong == 0 && rounds > 0 ? 0 : 1;
}


int
main(int argc, char** argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <directory> [seconds [processes]]\n",
			argv[0]);
		return 1;
	}
	const bigtime_t end = system_time()
		+ (argc > 2 ? atoi(argv[2]) : 20) * 1000000LL;
	const int processes = argc > 3 ? atoi(argv[3]) : 4;

	for (int i = 0; i < processes; i++) {
		const pid_t child = fork();
		if (child == 0)
			_exit(run(argv[1], i, end));
		if (child < 0) {
			perror("fork");
			return 1;
		}
	}

	bool failed = false;
	int status;
	while (wait(&status) > 0) {
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
			failed = true;
	}
	printf("%s\n", failed ? "FAILED" : "PASSED");
	return failed ? 1 : 0;
}
