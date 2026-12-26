/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Fills a ramfs (airos-works/haiku#679). That must end with "no space left on
	device" while there is still memory for everything else: before, programs
	crashed. What is there already can still be overwritten, and statvfs() tells
	how much is free.

	Usage: ramfs_full_test [directory on a ramfs]
*/


#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>
#include <TypeConstants.h>
#include <fs_attr.h>


static const size_t kBufferSize = 1024 * 1024;

static int sFailures;
static char sBuffer[kBufferSize];
static char sDirectory[B_PATH_NAME_LENGTH];


#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAILED: line %d: %s (%s)\n", __LINE__, #condition, \
				strerror(errno)); \
			sFailures++; \
		} \
	} while (false)


static off_t
free_memory()
{
	struct statvfs info;
	if (statvfs(".", &info) != 0)
		return -1;
	return (off_t)info.f_bavail * info.f_frsize;
}


static off_t
used_memory()
{
	struct statvfs info;
	if (statvfs(".", &info) != 0)
		return -1;
	return (off_t)(info.f_blocks - info.f_bfree) * info.f_frsize;
}


/*!	Whether a program can still get some memory, and start another one. */
static bool
others_work()
{
	pid_t child = fork();
	if (child < 0)
		return false;
	if (child == 0) {
		signal(SIGSEGV, _exit);
		signal(SIGBUS, _exit);
		const size_t size = 8 * 1024 * 1024;
		char* memory = (char*)mmap(NULL, size, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (memory == MAP_FAILED)
			_exit(101);
		for (size_t i = 0; i < size; i += B_PAGE_SIZE)
			memory[i] = 1;
		execl("/bin/true", "true", (char*)NULL);
		_exit(102);
	}
	int status = -1;
	waitpid(child, &status, 0);
	if (status != 0)
		printf("another program ended with status %x\n", status);
	return status == 0;
}


static void
clean_up()
{
	chdir("/");
	char command[B_PATH_NAME_LENGTH + 16];
	snprintf(command, sizeof(command), "rm -r '%s'", sDirectory);
	system(command);
}


static void
crashed(int signal)
{
	static const char kText[] = "FAILED: crashed\n";
	write(1, kText, sizeof(kText) - 1);
	_exit(1);
}


int
main(int argc, char** argv)
{
	snprintf(sDirectory, sizeof(sDirectory), "%s/full_test_XXXXXX",
		argc > 1 ? argv[1] : "/var/shared_memory");
	if (mkdtemp(sDirectory) == NULL || chdir(sDirectory) != 0) {
		printf("FAILED: no directory: %s\n", strerror(errno));
		return 1;
	}
	signal(SIGSEGV, crashed);
	signal(SIGBUS, crashed);
	alarm(300);

	memset(sBuffer, 'x', sizeof(sBuffer));
	const off_t freeBefore = free_memory();
	const off_t usedBefore = used_memory();
	printf("%.1f MB free, %.1f MB used\n", freeBefore / 1048576.0,
		usedBefore / 1048576.0);

	// written to, in ever smaller pieces, until nothing more fits
	int fd = open("large", O_CREAT | O_RDWR, 0644);
	CHECK(fd >= 0);
	int small = open("small", O_CREAT | O_RDWR, 0644);
	CHECK(write(small, sBuffer, 100) == 100);
	off_t size = 0;
	int error = 0;
	for (size_t piece = kBufferSize; piece >= B_PAGE_SIZE; piece /= 4) {
		while (true) {
			const ssize_t written = pwrite(fd, sBuffer, piece, size);
			if (written <= 0) {
				error = errno;
				break;
			}
			size += written;
		}
	}
	printf("%.1f MB written, then: %s; %.1f MB free, %.1f MB used\n",
		size / 1048576.0, strerror(error), free_memory() / 1048576.0,
		used_memory() / 1048576.0);
	CHECK(error == ENOSPC);
	CHECK(free_memory() < 4 * 1024 * 1024);
	CHECK(used_memory() - usedBefore >= size);
	CHECK(used_memory() - usedBefore <= size + 1024 * 1024);
	CHECK(others_work());

	// what is there can be overwritten, and mapped
	bool good = true;
	memset(sBuffer, 'y', sizeof(sBuffer));
	for (off_t offset = 0; offset + (off_t)kBufferSize <= size;
			offset += kBufferSize) {
		good &= pwrite(fd, sBuffer, kBufferSize, offset)
			== (ssize_t)kBufferSize;
	}
	CHECK(good);
	char* map = (char*)mmap(NULL, kBufferSize, PROT_READ | PROT_WRITE,
		MAP_SHARED, fd, 0);
	CHECK(map != MAP_FAILED);
	if (map != MAP_FAILED) {
		memset(map, 'z', kBufferSize);
		munmap(map, kBufferSize);
	}
	CHECK(pread(fd, sBuffer, 1, 5) == 1 && sBuffer[0] == 'z');
	CHECK(pwrite(small, "within", 6, 200) == 6);

	// nothing new, though. (Others come and go: so ask for more than a bit.)
	const off_t kMuch = 64 * 1024 * 1024;
	errno = 0;
	CHECK(ftruncate(fd, size + kMuch) != 0 && errno == ENOSPC);
	errno = 0;
	CHECK(ftruncate(small, kMuch) != 0 && errno == ENOSPC);
	struct stat st;
	CHECK(fstat(small, &st) == 0 && st.st_size == 206);
	CHECK(fstat(fd, &st) == 0 && st.st_size == size);

	int shared = shm_open("/ramfs_full_test", O_CREAT | O_RDWR, 0600);
	if (shared >= 0) {
		errno = 0;
		CHECK(ftruncate(shared, kMuch) != 0 && errno == ENOSPC);
		close(shared);
		shm_unlink("/ramfs_full_test");
	} else
		CHECK(errno == ENOSPC);

	// attributes and files, however small
	int attributes = 0;
	ssize_t written = 0;
	memset(sBuffer, 'a', sizeof(sBuffer));
	for (; attributes < 20000; attributes++) {
		char name[32];
		snprintf(name, sizeof(name), "attribute %d", attributes);
		errno = 0;
		written = fs_write_attr(small, name, B_RAW_TYPE, 0, sBuffer, 1024);
		if (written != 1024)
			break;
	}
	printf("%d attributes of 1 KB, then: %s\n", attributes, strerror(errno));
	CHECK(attributes < 20000 && errno == ENOSPC);
	int files = 0;
	for (; files < 20000; files++) {
		char name[32];
		snprintf(name, sizeof(name), "file %d", files);
		int file = open(name, O_CREAT | O_RDWR, 0644);
		if (file < 0)
			break;
		written = write(file, sBuffer, 5000);
		const int writeError = errno;
		close(file);
		errno = writeError;
		if (written < 0)
			break;
	}
	printf("%d files of 5 KB, then: %s\n", files, strerror(errno));
	CHECK(files < 20000 && errno == ENOSPC);
	CHECK(others_work());

	// there is room again
	CHECK(ftruncate(fd, size / 2) == 0);
	CHECK(free_memory() >= size / 2 - 16 * 1024 * 1024);
	CHECK(pwrite(fd, sBuffer, kBufferSize, size / 2) == (ssize_t)kBufferSize);
	close(fd);
	close(small);
	clean_up();

	chdir(argc > 1 ? argv[1] : "/var/shared_memory");
	printf("%.1f MB free, %.1f MB used afterwards\n",
		free_memory() / 1048576.0, used_memory() / 1048576.0);
	CHECK(free_memory() >= freeBefore - 64 * 1024 * 1024);
		// (caches of the kernel have grown meanwhile)
	CHECK(used_memory() <= usedBefore + 1024 * 1024);

	printf("%s\n", sFailures == 0 ? "PASSED" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
