/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Maps badly fragmented files while other threads of the team read past the
	file cache (airos-works/haiku#593).

	mmap() starts to read the first MiB of the file. If that is in more than
	64 parts, it waits for the disk before it can send the last of them
	(do_iterative_fd_io()). It must not have the address space locked then:
	the thread that reports a disk's finished transfers unlocks the memory of
	those that read directly into a program's buffer, and needs the address
	space for that. If both wait for each other, nothing uses the disk any
	more.

	The test interleaves the blocks of a few files in a disk image, and mounts
	that again before each pass, so that the files are not in memory. The
	threads run in a child team, as they cannot be interrupted once they wait
	for the disk: the test ends without them. It fails when none of them got
	anything from the disk for a while, however long they take. Prints PASS or
	FAIL, exits 0 on PASS.

	fragmented_mmap_test [directory [seconds]]
		The directory needs 48 MiB.
*/


#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>
#include <fs_volume.h>


static const off_t kImageSize = 48 * 1024 * 1024;
static const int kFiles = 8;
static const size_t kFileSize = 1024 * 1024;
static const size_t kPiece = 4096;
static const size_t kWholeSize = 8 * 1024 * 1024;
static const size_t kReadSize = 64 * 1024;
static const int kReaders = 3;
static const bigtime_t kDefaultDuration = 15000000;
static const bigtime_t kStallTimeout = 30000000;

static int32* sProgress;
	// counts what the child team has read, shared with it

static char sDirectory[256];
static char sImage[300];
static char sMountPoint[300];


static void
file_path(char* path, size_t size, int index)
{
	snprintf(path, size, "%s/file%d", sMountPoint, index);
}


static bool
mount_image()
{
	if (fs_mount_volume(sMountPoint, sImage, "bfs", 0, NULL) < 0) {
		fprintf(stderr, "mounting the image: %s\n", strerror(errno));
		return false;
	}
	return true;
}


static bool
unmount_image()
{
	// (a team that just ended may not be gone completely yet)
	status_t error = B_OK;
	for (int i = 0; i < 100; i++) {
		error = fs_unmount_volume(sMountPoint, 0);
		if (error == B_OK)
			return true;
		snooze(50000);
	}
	fprintf(stderr, "unmounting the image: %s\n", strerror(error));
	return false;
}


static bool
create_files()
{
	static char piece[kPiece];
	char path[320];
	snprintf(path, sizeof(path), "%s/whole", sMountPoint);
	int fd = open(path, O_WRONLY | O_CREAT, 0644);
	for (size_t offset = 0; offset < kWholeSize; offset += kPiece) {
		if (fd < 0 || write(fd, piece, kPiece) != (ssize_t)kPiece) {
			fprintf(stderr, "writing %s: %s\n", path, strerror(errno));
			return false;
		}
	}
	close(fd);

	// Appending a piece to each file in turn, and closing it every time, gives
	// the preallocated blocks back: the files' blocks alternate.
	for (size_t offset = 0; offset < kFileSize; offset += kPiece) {
		for (int i = 0; i < kFiles; i++) {
			file_path(path, sizeof(path), i);
			memset(piece, i + 1, sizeof(piece));
			fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
			if (fd < 0 || write(fd, piece, kPiece) != (ssize_t)kPiece) {
				fprintf(stderr, "writing %s: %s\n", path, strerror(errno));
				return false;
			}
			close(fd);
		}
	}
	return true;
}


static void*
read_whole(void* data)
{
	char path[320];
	snprintf(path, sizeof(path), "%s/whole", sMountPoint);
	int fd = open(path, O_RDONLY | O_NOCACHE);
	void* buffer = NULL;
	posix_memalign(&buffer, B_PAGE_SIZE, kReadSize);
	for (size_t offset = 0;; offset = (offset + kReadSize) % kWholeSize) {
		if (pread(fd, buffer, kReadSize, offset) != (ssize_t)kReadSize)
			_exit(3);
		atomic_add(sProgress, 1);
	}
}


static void
run_child()
{
	// (who waits for the end of our output must not wait for this team)
	close(STDIN_FILENO);
	close(STDOUT_FILENO);
	close(STDERR_FILENO);

	for (int i = 0; i < kReaders; i++) {
		pthread_t thread;
		pthread_create(&thread, NULL, read_whole, NULL);
	}
	snooze(20000);

	for (int i = 0; i < kFiles; i++) {
		char path[320];
		file_path(path, sizeof(path), i);
		int fd = open(path, O_RDONLY);
		const char* address = (const char*)mmap(NULL, kFileSize, PROT_READ,
			MAP_PRIVATE, fd, 0);
		if (address == MAP_FAILED)
			_exit(3);
		for (size_t offset = 0; offset < kFileSize; offset += kPiece) {
			if (address[offset] != i + 1)
				_exit(4);
			atomic_add(sProgress, 1);
		}
		munmap((void*)address, kFileSize);
		close(fd);
	}
	_exit(0);
}


int
main(int argc, char** argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	const char* base = argc > 1 ? argv[1] : ".";
	const bigtime_t duration = argc > 2
		? atoll(argv[2]) * 1000000LL : kDefaultDuration;

	char path[B_PATH_NAME_LENGTH];
	if (realpath(base, path) == NULL || strlen(path) > 200) {
		fprintf(stderr, "%s: not usable\n", base);
		return 2;
	}
	snprintf(sDirectory, sizeof(sDirectory), "%s/fragmented_mmap_test.%d",
		path, (int)getpid());
	snprintf(sImage, sizeof(sImage), "%s/image", sDirectory);
	snprintf(sMountPoint, sizeof(sMountPoint), "%s/mounted", sDirectory);
	mkdir(sDirectory, 0755);
	mkdir(sMountPoint, 0755);

	int fd = open(sImage, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (fd < 0 || ftruncate(fd, kImageSize) != 0) {
		fprintf(stderr, "creating %s: %s\n", sImage, strerror(errno));
		return 2;
	}
	close(fd);
	char command[1024];
	snprintf(command, sizeof(command),
		"mkfs -t bfs -q \"%s\" fragmented > /dev/null", sImage);
	if (system(command) != 0) {
		fprintf(stderr, "could not initialize the image\n");
		return 2;
	}
	if (!mount_image() || !create_files() || !unmount_image())
		return 2;

	sProgress = (int32*)mmap(NULL, B_PAGE_SIZE, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (sProgress == MAP_FAILED) {
		perror("mmap");
		return 2;
	}

	int passes = 0;
	const bigtime_t start = system_time();
	do {
		if (!mount_image())
			return 2;

		pid_t child = fork();
		if (child == 0)
			run_child();
		if (child < 0) {
			perror("fork");
			return 2;
		}

		int status = 0;
		int32 progress = -1;
		bigtime_t lastProgress = system_time();
		while (waitpid(child, &status, WNOHANG) != child) {
			if (atomic_get(sProgress) != progress) {
				progress = atomic_get(sProgress);
				lastProgress = system_time();
			} else if (system_time() - lastProgress > kStallTimeout) {
				printf("FAIL nothing was read for %lld s (pass %d)\n",
					(long long)(kStallTimeout / 1000000), passes + 1);
				return 1;
			}
			snooze(5000);
		}
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			printf("FAIL the files could not be read or hold something else "
				"(status %#x, pass %d)\n", status, passes + 1);
			return 1;
		}
		if (!unmount_image())
			return 2;
		passes++;
	} while (system_time() - start < duration);

	snprintf(command, sizeof(command), "rm -rf \"%s\"", sDirectory);
	system(command);

	printf("PASS %d fragmented files mapped and read %d times\n", kFiles,
		passes);
	return 0;
}
