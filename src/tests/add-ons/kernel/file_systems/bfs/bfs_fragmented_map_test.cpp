/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The file map of a very fragmented file (airos-works/haiku#461).

	To find a position in a file, the kernel needs the extents before it, and
	asks the file system for them. BFS searched its list of runs from the start
	for each of them, so this took time that grew with the square of their
	number.

	The test makes two files grow in turns, by a single block each, in an image
	of its own, so that nearly every block is a run. It then mounts the image
	again and again, measures how long it takes to read the last block of a
	file (the map is built for this), and checks the contents of the files,
	which would be wrong if a run was missed or found twice. The files reach
	into the double indirect range of the stream.

	bfs_fragmented_map_test [-b BLOCK_SIZE] [DIRECTORY]
		DIRECTORY with 170 MB of free space
*/


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

#include <OS.h>
#include <fs_volume.h>


static const off_t kImageSize = 160LL * 1024 * 1024;
static const int32 kMounts = 9;
static const int32 kDeadline = 600;
	// seconds

static uint32 sBlockSize = 2048;
static char sMountPoint[B_PATH_NAME_LENGTH];


static void
fill_block(uint32* buffer, int32 file, int32 block)
{
	for (uint32 i = 0; i < sBlockSize / sizeof(uint32); i++)
		buffer[i] = (file << 28) ^ (block << 12) ^ i;
}


static void
file_path(int32 file, char* path, size_t size)
{
	snprintf(path, size, "%.950s/file%" B_PRId32, sMountPoint, file);
}


static bool
create_files(int32 blocks)
{
	uint32* buffer = (uint32*)malloc(sBlockSize);
	for (int32 block = 0; block < blocks; block++) {
		for (int32 file = 0; file < 2; file++) {
			char path[B_PATH_NAME_LENGTH];
			file_path(file, path, sizeof(path));
			fill_block(buffer, file, block);

			// closing the file gives back what was allocated in advance
			int fd = open(path, O_CREAT | O_WRONLY | O_APPEND, 0644);
			if (fd < 0
				|| write(fd, buffer, sBlockSize) != (ssize_t)sBlockSize) {
				fprintf(stderr, "writing %s: %s\n", path, strerror(errno));
				return false;
			}
			close(fd);
		}
	}
	free(buffer);
	return true;
}


static bool
check_files(int32 blocks)
{
	uint32* expected = (uint32*)malloc(sBlockSize);
	uint32* buffer = (uint32*)malloc(sBlockSize);
	bool ok = true;
	for (int32 file = 0; file < 2 && ok; file++) {
		char path[B_PATH_NAME_LENGTH];
		file_path(file, path, sizeof(path));
		int fd = open(path, O_RDONLY);
		for (int32 i = 0; i < blocks && ok; i++) {
			// not in the order of the file
			const int32 block = (int64)i * 7919 % blocks;
			fill_block(expected, file, block);
			if (pread(fd, buffer, sBlockSize, (off_t)block * sBlockSize)
					!= (ssize_t)sBlockSize
				|| memcmp(buffer, expected, sBlockSize) != 0) {
				fprintf(stderr, "%s: block %" B_PRId32 " is wrong\n", path,
					block);
				ok = false;
			}
		}
		close(fd);
	}
	free(buffer);
	free(expected);
	return ok;
}


static bigtime_t
time_to_read(int32 file, off_t offset)
{
	char path[B_PATH_NAME_LENGTH];
	file_path(file, path, sizeof(path));
	int fd = open(path, O_RDONLY | O_NOCACHE);
	void* buffer = NULL;
	posix_memalign(&buffer, B_PAGE_SIZE, sBlockSize);

	bigtime_t start = system_time();
	if (pread(fd, buffer, sBlockSize, offset) != (ssize_t)sBlockSize) {
		fprintf(stderr, "reading %s: %s\n", path, strerror(errno));
		exit(1);
	}
	bigtime_t time = system_time() - start;

	free(buffer);
	close(fd);
	return time;
}


int
main(int argc, char** argv)
{
	int option;
	while ((option = getopt(argc, argv, "b:")) != -1) {
		if (option != 'b') {
			fprintf(stderr, "usage: %s [-b BLOCK_SIZE] [DIRECTORY]\n", argv[0]);
			return 2;
		}
		sBlockSize = atoi(optarg);
	}
	alarm(kDeadline);

	char base[B_PATH_NAME_LENGTH];
	char directory[B_PATH_NAME_LENGTH];
	char image[B_PATH_NAME_LENGTH];
	char command[2 * B_PATH_NAME_LENGTH];
	if (realpath(optind < argc ? argv[optind] : ".", base) == NULL) {
		perror("directory");
		return 2;
	}
	snprintf(directory, sizeof(directory), "%.900s/fragmented_map_test.%d",
		base, (int)getpid());
	snprintf(image, sizeof(image), "%.950s/image", directory);
	snprintf(sMountPoint, sizeof(sMountPoint), "%.950s/mounted", directory);
	mkdir(directory, 0755);
	mkdir(sMountPoint, 0755);

	int fd = open(image, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (fd < 0 || ftruncate(fd, kImageSize) != 0) {
		fprintf(stderr, "creating %s: %s\n", image, strerror(errno));
		return 1;
	}
	close(fd);
	snprintf(command, sizeof(command), "mkfs -t bfs -q -o 'block_size %" B_PRIu32
		"' \"%s\" fragmented > /dev/null", sBlockSize, image);
	if (system(command) != 0) {
		fprintf(stderr, "could not initialize the image\n");
		return 1;
	}

	// The indirect range has four blocks of runs, of eight bytes each; 200
	// more go into the double indirect range.
	const int32 blocks = 12 + 4 * sBlockSize / 8 + 200;
	const int32 indirectBlocks = 12 + 4 * sBlockSize / 8;
	bool ok = true;
	bigtime_t first[kMounts];
	bigtime_t last[kMounts];

	for (int32 i = 0; i < kMounts + 1 && ok; i++) {
		dev_t device = fs_mount_volume(sMountPoint, image, "bfs", 0, NULL);
		if (device < 0) {
			fprintf(stderr, "mounting the image: %s\n", strerror(device));
			return 1;
		}
		if (i == 0)
			ok = create_files(blocks) && check_files(blocks);
		else {
			first[i - 1] = time_to_read(0, 0);
			last[i - 1] = time_to_read(1, (off_t)(indirectBlocks - 20)
				* sBlockSize);
			ok = check_files(blocks);
		}

		status_t status = fs_unmount_volume(sMountPoint, 0);
		for (int tries = 0; status == B_BUSY && tries < 100; tries++) {
			// (others look at a new volume, too, like the launch_daemon)
			snooze(100000);
			status = fs_unmount_volume(sMountPoint, 0);
		}
		if (status != B_OK) {
			fprintf(stderr, "unmounting the image: %s\n", strerror(status));
			ok = false;
		}
	}

	if (ok) {
		std::sort(first, first + kMounts);
		std::sort(last, last + kMounts);
		printf("blocks of %" B_PRIu32 " bytes, the first one read in %"
			B_PRIdBIGTIME " us (%" B_PRIdBIGTIME " to %" B_PRIdBIGTIME
			"), number %" B_PRId32 " in %" B_PRIdBIGTIME " us (%" B_PRIdBIGTIME
			" to %" B_PRIdBIGTIME ")\n", sBlockSize, first[kMounts / 2],
			first[0], first[kMounts - 1], indirectBlocks - 20,
			last[kMounts / 2], last[0], last[kMounts - 1]);
	}

	snprintf(command, sizeof(command), "rm -rf \"%s\"", directory);
	system(command);

	printf("%s\n", ok ? "passed" : "FAILED");
	return ok ? 0 : 1;
}
