/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The I/O of badly fragmented files in a disk image that someone writes to
	(airos-works/haiku#593).

	The transfers of a file in more than eight extents were sent in parts: the
	disk driver's report of the first part sent the next one, on the thread
	that reports. In a mounted disk image, each part locks the inode of the
	image file for reading, until it is on the disk. A write to the image file
	(the image's log, for example) waits to lock the inode for writing, and
	everyone who comes later queues up behind it. If the reporting thread was
	one of those, it never got to report the transfers that held the lock.

	The test interleaves the blocks of a few files in an image. Then one
	thread per file writes it over and over and syncs it, others read the files
	past the file cache, and two more write to the end of the image file, which
	does not belong to the volume in it. With the bug everything stops within
	seconds. The threads run in a child team, as they cannot be interrupted
	once they wait for the disk: the test ends without them. Prints PASS or
	FAIL, exits 0 on PASS.

	fragmented_image_test [directory [seconds]]
		The directory needs 64 MiB.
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


static const off_t kVolumeSize = 63 * 1024 * 1024;
static const off_t kImageSize = 64 * 1024 * 1024;
static const int kFiles = 4;
static const size_t kFileSize = 1024 * 1024;
static const size_t kPiece = 4096;
static const size_t kChunk = 512 * 1024;
	// (128 pieces: more than a transfer is sent in at once)
static const int kImageWriters = 2;
static const bigtime_t kDefaultDuration = 20000000;
static const bigtime_t kStallTimeout = 20000000;


struct shared_state {
	int32	writes;
	int32	reads;
	int32	imageWrites;
	int32	errors;
	char	error[200];
};

static shared_state* sState;
static char sDirectory[256];
static char sImage[300];
static char sMountPoint[300];


static void
set_error(const char* what, const char* error)
{
	if (atomic_add(&sState->errors, 1) == 0) {
		snprintf(sState->error, sizeof(sState->error), "%s: %s", what,
			error);
	}
}


static void
file_path(char* path, size_t size, int index)
{
	snprintf(path, size, "%s/file%d", sMountPoint, index);
}


static void
fill_piece(uint32* buffer, int file, size_t offset)
{
	for (size_t i = 0; i < kPiece / sizeof(uint32); i++)
		buffer[i] = ((uint32)file << 28) ^ (uint32)(offset + i * 4);
}


/*!	Appends a piece to each file in turn and closes the file every time,
	which gives its preallocated blocks back: the files' blocks alternate.
*/
static bool
create_files()
{
	uint32 piece[kPiece / sizeof(uint32)];
	for (size_t offset = 0; offset < kFileSize; offset += kPiece) {
		for (int i = 0; i < kFiles; i++) {
			char path[320];
			file_path(path, sizeof(path), i);
			fill_piece(piece, i, offset);
			int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
			if (fd < 0 || write(fd, piece, kPiece) != (ssize_t)kPiece) {
				fprintf(stderr, "writing %s: %s\n", path, strerror(errno));
				return false;
			}
			close(fd);
		}
	}
	return true;
}


static bool
check_chunk(int file, size_t start, const uint8* buffer)
{
	uint32 piece[kPiece / sizeof(uint32)];
	for (size_t offset = start; offset < start + kChunk; offset += kPiece) {
		fill_piece(piece, file, offset);
		if (memcmp(piece, buffer + offset - start, kPiece) != 0) {
			char error[64];
			snprintf(error, sizeof(error), "wrong at %zu", offset);
			set_error("reading a file", error);
			return false;
		}
	}
	return true;
}


static void*
write_file(void* data)
{
	const int file = (int)(addr_t)data;
	uint8* buffer = (uint8*)malloc(kFileSize);
	for (size_t offset = 0; offset < kFileSize; offset += kPiece)
		fill_piece((uint32*)(buffer + offset), file, offset);

	char path[320];
	file_path(path, sizeof(path), file);
	int fd = open(path, O_WRONLY);
	for (size_t offset = 0;; offset = (offset + kChunk) % kFileSize) {
		if (pwrite(fd, buffer + offset, kChunk, offset) != (ssize_t)kChunk
			|| fsync(fd) != 0) {
			set_error("writing a file", strerror(errno));
			return NULL;
		}
		atomic_add(&sState->writes, 1);
	}
}


static void*
read_file(void* data)
{
	const int file = (int)(addr_t)data;
	void* buffer = NULL;
	posix_memalign(&buffer, B_PAGE_SIZE, kChunk);

	char path[320];
	file_path(path, sizeof(path), file);
	int fd = open(path, O_RDONLY | O_NOCACHE);
	for (size_t offset = 0;; offset = (offset + kChunk) % kFileSize) {
		memset(buffer, 0, kChunk);
		if (pread(fd, buffer, kChunk, offset) != (ssize_t)kChunk) {
			set_error("reading a file", strerror(errno));
			return NULL;
		}
		if (!check_chunk(file, offset, (uint8*)buffer))
			return NULL;
		atomic_add(&sState->reads, 1);
	}
}


static void*
write_image(void* data)
{
	const int index = (int)(addr_t)data;
	char buffer[2048];
	memset(buffer, index, sizeof(buffer));
	int fd = open(sImage, O_WRONLY);
	while (true) {
		if (pwrite(fd, buffer, sizeof(buffer),
				kImageSize - (index + 1) * 65536) != (ssize_t)sizeof(buffer)) {
			set_error("writing to the image file", strerror(errno));
			return NULL;
		}
		atomic_add(&sState->imageWrites, 1);
	}
}


static void
run_threads()
{
	// (who waits for the end of our output must not wait for these threads)
	close(STDIN_FILENO);
	close(STDOUT_FILENO);
	close(STDERR_FILENO);

	pthread_t thread;
	for (int i = 0; i < kFiles; i++) {
		pthread_create(&thread, NULL, write_file, (void*)(addr_t)i);
		pthread_create(&thread, NULL, read_file, (void*)(addr_t)i);
	}
	for (int i = 0; i < kImageWriters; i++)
		pthread_create(&thread, NULL, write_image, (void*)(addr_t)i);
	pthread_join(thread, NULL);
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
	snprintf(sDirectory, sizeof(sDirectory), "%s/fragmented_image_test.%d",
		path, (int)getpid());
	snprintf(sImage, sizeof(sImage), "%s/image", sDirectory);
	snprintf(sMountPoint, sizeof(sMountPoint), "%s/mounted", sDirectory);
	mkdir(sDirectory, 0755);
	mkdir(sMountPoint, 0755);

	sState = (shared_state*)mmap(NULL, sizeof(shared_state),
		PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (sState == MAP_FAILED) {
		perror("mmap");
		return 2;
	}

	int fd = open(sImage, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (fd < 0 || ftruncate(fd, kVolumeSize) != 0) {
		fprintf(stderr, "creating %s: %s\n", sImage, strerror(errno));
		return 2;
	}
	char command[1024];
	snprintf(command, sizeof(command),
		"mkfs -t bfs -q \"%s\" fragmented > /dev/null", sImage);
	if (system(command) != 0) {
		fprintf(stderr, "could not initialize the image\n");
		return 2;
	}
	// (the rest of the file is for write_image())
	if (ftruncate(fd, kImageSize) != 0) {
		fprintf(stderr, "enlarging %s: %s\n", sImage, strerror(errno));
		return 2;
	}
	close(fd);

	if (fs_mount_volume(sMountPoint, sImage, "bfs", 0, NULL) < 0) {
		fprintf(stderr, "mounting the image: %s\n", strerror(errno));
		return 2;
	}
	if (!create_files())
		return 2;
	sync();

	pid_t child = fork();
	if (child == 0) {
		run_threads();
		_exit(0);
	}
	if (child < 0) {
		perror("fork");
		return 2;
	}

	const bigtime_t start = system_time();
	int32 lastCount = -1;
	bigtime_t lastProgress = start;
	bigtime_t now;
	while ((now = system_time()) - start < duration
		&& atomic_get(&sState->errors) == 0) {
		const int32 count = atomic_get(&sState->writes)
			+ atomic_get(&sState->reads);
		if (count != lastCount) {
			lastCount = count;
			lastProgress = now;
		} else if (now - lastProgress > kStallTimeout) {
			printf("FAIL no file was read or written for %lld s, after %d "
				"writes, %d reads and %d writes to the image file\n",
				(long long)(kStallTimeout / 1000000),
				(int)atomic_get(&sState->writes),
				(int)atomic_get(&sState->reads),
				(int)atomic_get(&sState->imageWrites));
			return 1;
		}
		snooze(20000);
	}

	int status;
	kill(child, SIGKILL);
	waitpid(child, &status, 0);
	if (atomic_get(&sState->errors) != 0) {
		printf("FAIL %s\n", sState->error);
		return 1;
	}

	status_t error = fs_unmount_volume(sMountPoint, B_FORCE_UNMOUNT);
	if (error != B_OK) {
		printf("FAIL unmounting the image: %s\n", strerror(error));
		return 1;
	}
	snprintf(command, sizeof(command), "rm -rf \"%s\"", sDirectory);
	system(command);

	printf("PASS %d writes and %d reads of fragmented files, %d writes to the "
		"image file\n", (int)atomic_get(&sState->writes),
		(int)atomic_get(&sState->reads),
		(int)atomic_get(&sState->imageWrites));
	return 0;
}
