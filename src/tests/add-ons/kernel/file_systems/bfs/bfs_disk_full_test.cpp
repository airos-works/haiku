/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Lets many writes fail because the disk is full, and has checkfs look for
	blocks that nobody owns afterwards (airos-works/haiku#662).

	A file that cannot grow has to give back everything it got already. That is
	easy as long as its transaction is thrown away. But when blocks were freed a
	moment ago, the transaction is finished, and the write tries again.

	The test makes a small BFS image, and leaves little space in it: in one
	piece, or in holes of one or of about four blocks. With holes, files need
	array blocks soon, and these are what is missing in the end.

	bfs_disk_full_test [-t SECONDS] [-n ROUNDS] [DIRECTORY]
		DIRECTORY with 40 MB of free space, /tmp if there is none. Each round
		takes SECONDS for each of the three kinds of volumes.
*/


#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>
#include <fs_volume.h>


struct volume_type {
	const char*	name;
	off_t		holes;
		// size of the files that are removed again; -1: all in one piece
	off_t		space;
		// what is left for the writers
	int			writers;
	off_t		maxSize;
		// of a file
	int			cutRarely;
		// one of so many truncations leaves any size
};

static const volume_type kTypes[] = {
	{"free space in one piece", -1, 300 * 1024, 8, 2000000, 8},
	{"holes of 1 block", 0, 400 * 1024, 8, 400000, 8},
	{"holes of 4 blocks", 3 * 1024, 12 * 1024 * 1024, 4, 6000000, 200}
};

static const off_t kImageSize = 32 * 1024 * 1024;
static const int kMaxWriters = 8;

static char sImage[1024];
static char sMount[1024];


static bool
run(const char* format, const char* argument)
{
	char command[2048];
	snprintf(command, sizeof(command), format, argument);
	return system(command) == 0;
}


static bool
unmount()
{
	// (someone may still look at the new volume, #624)
	for (int i = 0; i < 100; i++) {
		if (fs_unmount_volume(sMount, 0) == B_OK)
			return true;
		snooze(100000);
	}
	perror("unmount");
	return false;
}


static bool
mount()
{
	dev_t device = fs_mount_volume(sMount, sImage, "bfs", 0, NULL);
	if (device >= 0)
		return true;
	fprintf(stderr, "mount: %s\n", strerror(device));
	return false;
}


//!	Uses all space but \a space bytes, which are left in one or many pieces.
static bool
fill(const volume_type& type)
{
	char path[1100];
	static char buffer[65536];

	if (type.holes >= 0) {
		// every other file is removed again
		const int count = type.space / (type.holes + 1024) * 2;
		for (int i = 0; i < count; i++) {
			snprintf(path, sizeof(path), "%s/%d", sMount, i);
			int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
			if (fd < 0 || write(fd, buffer, type.holes) != type.holes) {
				perror(path);
				return false;
			}
			close(fd);
		}
	}

	snprintf(path, sizeof(path), "%s/ballast", sMount);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return false;
	for (size_t size = sizeof(buffer); size >= 1024; size /= 2) {
		while (write(fd, buffer, size) == (ssize_t)size)
			;
	}
	if (type.holes < 0) {
		struct stat stat;
		if (fstat(fd, &stat) != 0
			|| ftruncate(fd, stat.st_size - type.space) != 0)
			return false;
	} else {
		const int count = type.space / (type.holes + 1024) * 2;
		for (int i = 0; i < count; i += 2) {
			snprintf(path, sizeof(path), "%s/%d", sMount, i);
			if (unlink(path) != 0)
				return false;
		}
	}
	return close(fd) == 0;
}


/*!	One of the processes that make the volume full. Returns how many writes
	failed because of that, or -1 on another error.
*/
static int
write_files(const volume_type& type, int index, unsigned seed, bigtime_t end)
{
	static char buffer[128 * 1024];
	memset(buffer, 'a' + index, sizeof(buffer));

	char path[1100];
	snprintf(path, sizeof(path), "%s/writer%d", sMount, index);
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return errno == ENOSPC ? 0 : -1;

	int full = 0;
	while (system_time() < end) {
		struct stat stat;
		if (fstat(fd, &stat) != 0)
			return -1;

		int result = 0;
		if (rand_r(&seed) % 4 == 0 || stat.st_size > type.maxSize) {
			// Mostly only the last part, so that the files get large
			off_t size = stat.st_size;
			if (rand_r(&seed) % type.cutRarely == 0 || size > type.maxSize)
				size = rand_r(&seed) % (size + 1);
			else
				size -= rand_r(&seed) % (min_c(size, 20000) + 1);
			result = ftruncate(fd, size);
		} else {
			const size_t length = rand_r(&seed) % 8 == 0
				? rand_r(&seed) % sizeof(buffer) + 1
				: rand_r(&seed) % 10000 + 1;
			result = pwrite(fd, buffer, length, stat.st_size);
		}
		if (result < 0) {
			if (errno != ENOSPC)
				return -1;
			full++;
		}
	}
	close(fd);
	return full;
}


//!	Returns the number of problems checkfs reports.
static int
check_volume()
{
	char command[2048];
	snprintf(command, sizeof(command), "checkfs -c \"%s\"", sMount);
	FILE* output = popen(command, "r");
	if (output == NULL)
		return -1;

	int lines = 0;
	int problems = 0;
	char line[1024];
	while (fgets(line, sizeof(line), output) != NULL) {
		int count;
		char what[64];
		if (sscanf(line, " %d blocks %63[^\n]", &count, what) != 2)
			continue;
		if (strncmp(what, "could be freed", 14) == 0
			|| strncmp(what, "already set", 11) == 0
			|| strncmp(what, "not allocated", 13) == 0) {
			lines++;
			if (count != 0) {
				printf("  checkfs: %d blocks %s\n", count, what);
				problems += count;
			}
		}
	}
	if (pclose(output) != 0 || lines != 3)
		return -1;
	return problems;
}


static bool
test(const volume_type& type, int seconds, unsigned seed)
{
	int fd = open(sImage, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || ftruncate(fd, kImageSize) != 0) {
		perror(sImage);
		return false;
	}
	close(fd);
	if (!run("mkfs -t bfs -q -o 'block_size 1024' \"%s\" disk_full_test "
			">/dev/null", sImage)) {
		fprintf(stderr, "mkfs failed\n");
		return false;
	}
	if (!mount())
		return false;

	if (!fill(type)) {
		fprintf(stderr, "could not fill the volume: %s\n", strerror(errno));
		unmount();
		return false;
	}
	sync();

	int pipes[2];
	if (pipe(pipes) != 0)
		return false;
	const bigtime_t end = system_time() + seconds * 1000000LL;
	fflush(stdout);
	for (int i = 0; i < type.writers; i++) {
		pid_t child = fork();
		if (child == 0) {
			disable_debugger(1);
			alarm(seconds + 60);
			int full = write_files(type, i, seed * 100 + i, end);
			if (full < 0)
				perror("writer");
			write(pipes[1], &full, sizeof(full));
			_exit(0);
		}
	}
	close(pipes[1]);

	bool ok = true;
	int full = 0;
	int count = 0;
	int result;
	while (read(pipes[0], &result, sizeof(result)) == (ssize_t)sizeof(result)) {
		count++;
		if (result < 0)
			ok = false;
		else
			full += result;
	}
	close(pipes[0]);
	while (wait(NULL) > 0)
		;
	if (count != type.writers) {
		fprintf(stderr, "a writer did not end\n");
		ok = false;
	}

	// Files that were still being written back are gone for sure then
	sync();
	if (!unmount() || !mount())
		return false;
	int problems = check_volume();
	if (problems < 0) {
		fprintf(stderr, "checkfs failed\n");
		ok = false;
	}
	printf("%s: %d writes failed, %d blocks wrong\n", type.name, full,
		problems);
	fflush(stdout);
	return unmount() && ok && problems == 0;
}


int
main(int argc, char** argv)
{
	int seconds = 5;
	int rounds = 1;
	int option;
	while ((option = getopt(argc, argv, "t:n:")) != -1) {
		if (option == 't')
			seconds = atoi(optarg);
		else if (option == 'n')
			rounds = atoi(optarg);
		else {
			fprintf(stderr, "usage: %s [-t seconds] [-n rounds] [directory]\n",
				argv[0]);
			return 1;
		}
	}
	const char* directory = optind < argc ? argv[optind] : "/tmp";
	snprintf(sImage, sizeof(sImage), "%s/disk_full_test.image", directory);
	snprintf(sMount, sizeof(sMount), "%s/disk_full_test.mount", directory);
	if (mkdir(sMount, 0755) != 0 && errno != EEXIST) {
		perror(sMount);
		return 1;
	}

	int failed = 0;
	for (int round = 0; round < rounds; round++) {
		for (size_t i = 0; i < B_COUNT_OF(kTypes); i++) {
			if (!test(kTypes[i], seconds, round * 10 + i + 1))
				failed++;
		}
	}

	unlink(sImage);
	rmdir(sMount);
	printf("%s\n", failed == 0 ? "PASSED" : "FAILED");
	return failed == 0 ? 0 : 1;
}
