/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Truncates files to a size that is no multiple of the block size, makes them
	a little longer, and, after another file got the blocks behind theirs, much
	longer. All of it is written to disk at each step, and read from there again
	past the file cache: the file system must not have used the other file's
	blocks for what was added.

	Usage: bfs_file_map_end_test <directory> [files]
*/


#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>


static const size_t kBlockSize = 8192;
	// the largest BFS has
static const size_t kFileSize = 5 * kBlockSize;


static bool
write_all(int fd, uint8_t value, off_t start, off_t end)
{
	static uint8_t buffer[kFileSize];
	memset(buffer, value, sizeof(buffer));
	return pwrite(fd, buffer, end - start, start) == (ssize_t)(end - start)
		&& fsync(fd) == 0;
}


static bool
check(const char* path, uint8_t value, off_t first, uint8_t firstValue)
{
	static uint8_t buffer[kFileSize];
	// (what is not on the disk yet is written by this open())
	int fd = open(path, O_RDONLY | O_NOCACHE);
	const ssize_t size = fd < 0 ? -1 : pread(fd, buffer, kFileSize, 0);
	if (fd >= 0)
		close(fd);
	if (size != (ssize_t)kFileSize) {
		fprintf(stderr, "%s: read %zd bytes\n", path, size);
		return false;
	}
	for (off_t i = 0; i < size; i++) {
		const uint8_t expected = i < first ? firstValue : value;
		if (buffer[i] == expected)
			continue;
		off_t end = i;
		while (end < size && buffer[end] == buffer[i])
			end++;
		fprintf(stderr, "%s: has %#x instead of %#x from %lld to %lld\n", path,
			buffer[i], expected, (long long)i, (long long)end);
		return false;
	}
	return true;
}


int
main(int argc, char** argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <directory> [files]\n", argv[0]);
		return 1;
	}
	const int files = argc > 2 ? atoi(argv[2]) : 100;

	int wrong = 0;
	for (int i = 0; i < files; i++) {
		char path[1024];
		char otherPath[1024];
		snprintf(path, sizeof(path), "%s/file%d", argv[1], i);
		snprintf(otherPath, sizeof(otherPath), "%s/other%d", argv[1], i);
		const off_t shortSize = 100 + i % 900;

		// Someone keeps the file open, so that it stays in memory.
		int keep = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
		int fd = open(path, O_RDWR);
		if (keep < 0 || fd < 0 || !write_all(fd, 'a', 0, kFileSize)
			|| ftruncate(fd, shortSize) != 0
			|| !write_all(fd, 'a', shortSize, shortSize + 20)) {
			perror(path);
			return 1;
		}
		close(fd);
			// this gives the blocks back that it does not need

		int other = open(otherPath, O_RDWR | O_CREAT | O_TRUNC, 0644);
		if (other < 0 || !write_all(other, 'o', 0, kFileSize)) {
			perror(otherPath);
			return 1;
		}
		close(other);

		if (!write_all(keep, 'b', shortSize + 20, kFileSize)) {
			perror(path);
			return 1;
		}
		close(keep);

		const bool good = check(path, 'b', shortSize + 20, 'a');
		if (!check(otherPath, 'o', 0, 'o') || !good)
			wrong++;
	}

	for (int i = 0; i < files; i++) {
		char path[1024];
		snprintf(path, sizeof(path), "%s/file%d", argv[1], i);
		unlink(path);
		snprintf(path, sizeof(path), "%s/other%d", argv[1], i);
		unlink(path);
	}

	printf("%d of %d pairs of files wrong\n%s\n", wrong, files,
		wrong == 0 ? "PASSED" : "FAILED");
	return wrong == 0 ? 0 : 1;
}
