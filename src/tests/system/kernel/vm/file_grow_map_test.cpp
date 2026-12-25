/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	What is stored through a mapping behind the end of a file, in its last page
	or, where that is possible, in the pages after it, must not become part of
	the file when it grows: the new part is zeros, for read() and for mappings.

	file_grow_map_test [-m <MB to take>] [<directory>]
		Without a directory, shared memory (shm_open()) is used.
*/


#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

#include <fs_attr.h>
#include <OS.h>
#include <TypeConstants.h>


enum grow_method {
	FTRUNCATE,
	WRITE_BEHIND,
	APPEND_THEN_TRUNCATE,
	WRITE_FAR_BEHIND,
	WRITE_BEHIND_NO_CACHE,
	GROW_METHODS
};

static const char* const kMethodNames[] = { "ftruncate()",
	"write() behind the end", "append, then ftruncate()",
	"write() 1 MB behind the end", "O_NOCACHE write() behind the end" };

static const size_t kPageSize = B_PAGE_SIZE;
static const size_t kMaxSize = 2 * 1024 * 1024;

static const char* sPath;
static uint8 sBuffer[kMaxSize];
static int sFailed;
static volatile bool sStop;
static sigjmp_buf sJump;


static void
fail(const char* what)
{
	printf("FAIL: %s: %s\n", what, strerror(errno));
	exit(1);
}


static int
open_file(int flags, bool mayFail = false)
{
	int fd = sPath != NULL ? open(sPath, O_RDWR | flags, 0644)
		: shm_open("/file_grow_map_test", O_RDWR | flags, 0644);
	if (fd < 0 && !mayFail)
		fail("open");
	return fd;
}


static uint8*
map_file(int fd, size_t size = kMaxSize)
{
	uint8* map = (uint8*)mmap(NULL, size, PROT_READ | PROT_WRITE,
		MAP_SHARED, fd, 0);
	if (map == MAP_FAILED)
		fail("mmap");
	return map;
}


static void
fault_handler(int)
{
	siglongjmp(sJump, 1);
}


static void
check_zeros(const uint8* data, size_t start, size_t end, const char* what,
	const char* method, size_t size)
{
	for (size_t i = start; i < end; i++) {
		if (data[i] != 0) {
			printf("FAIL: %s, size was %zu: %s has %#x at %zu\n", method, size,
				what, data[i], i);
			sFailed++;
			return;
		}
	}
}


/*!	\a unmap: whether the mapping is gone when the file grows. */
static void
test_grow(size_t size, grow_method method, bool unmap)
{
	int fd = open_file(O_CREAT | O_TRUNC);
	// (BFS only lets us have one before the file is mapped)
	int noCache = -1;
	if (method == WRITE_BEHIND_NO_CACHE) {
		noCache = open_file(O_NOCACHE, true);
		if (noCache < 0) {
			// not supported
			close(fd);
			return;
		}
	}
	if (ftruncate(fd, kMaxSize) != 0)
		fail("ftruncate");
	uint8* map = map_file(fd);
	if (ftruncate(fd, size) != 0)
		fail("ftruncate");
	memset(sBuffer, 1, size);
	if (size > 0 && pwrite(fd, sBuffer, size, 0) != (ssize_t)size)
		fail("write");

	const size_t pageEnd = (size + kPageSize - 1) / kPageSize * kPageSize;
	memset(map + size, 0x55, pageEnd - size);
	if (sigsetjmp(sJump, 1) == 0) {
		memset(map + pageEnd, 0x66, kPageSize);
		printf("FAIL: a page behind the end can be used, size %zu\n", size);
		sFailed++;
	}

	if (unmap) {
		munmap(map, kMaxSize);
		map = NULL;
		if (sPath != NULL)
			fsync(fd);
	}

	size_t zeroStart = size;
	size_t zeroEnd = kMaxSize;
	bool ok = true;
	switch (method) {
		case WRITE_BEHIND:
			zeroEnd = size + 3000;
			ok = pwrite(fd, "x", 1, zeroEnd) == 1;
			break;
		case WRITE_FAR_BEHIND:
			zeroEnd = size + 1024 * 1024;
			ok = pwrite(fd, "x", 1, zeroEnd) == 1;
			break;
		case WRITE_BEHIND_NO_CACHE:
			zeroEnd = size + 9000;
			ok = pwrite(noCache, "x", 1, zeroEnd) == 1;
			break;
		case APPEND_THEN_TRUNCATE:
			zeroStart = size + 10;
			ok = pwrite(fd, sBuffer, 10, size) == 10
				&& ftruncate(fd, kMaxSize) == 0;
			break;
		default:
			ok = ftruncate(fd, kMaxSize) == 0;
			break;
	}
	if (!ok)
		fail(kMethodNames[method]);

	size_t mapped = kMaxSize;
	if (map == NULL) {
		mapped = zeroEnd;
		map = map_file(fd, mapped);
	}
	check_zeros(map, zeroStart, zeroEnd, "the mapping", kMethodNames[method],
		size);
	memset(sBuffer, 0xff, zeroEnd);
	if (pread(fd, sBuffer, zeroEnd, 0) != (ssize_t)zeroEnd)
		fail("read");
	check_zeros(sBuffer, zeroStart, zeroEnd, "read()", kMethodNames[method],
		size);
	if (noCache >= 0) {
		memset(sBuffer, 0xff, zeroEnd);
		if (pread(noCache, sBuffer, zeroEnd, 0) != (ssize_t)zeroEnd)
			fail("read");
		check_zeros(sBuffer, zeroStart, zeroEnd, "O_NOCACHE read()",
			kMethodNames[method], size);
		close(noCache);
	}

	munmap(map, mapped);
	close(fd);
}


static void*
store_thread(void* _map)
{
	uint8* map = (uint8*)_map;
	while (!sStop) {
		for (size_t i = 0; i < kPageSize; i += 64)
			((volatile uint8*)map)[i] = 0x77;
	}
	return NULL;
}


/*!	Another thread stores to the last page while the file grows. Its bytes may
	be there or not, but read() and the mapping have to agree on them, and the
	others have to be zeros.
*/
static void
test_race()
{
	int fd = open_file(O_CREAT | O_TRUNC);
	const int kPages = 64;
	if (ftruncate(fd, kMaxSize) != 0)
		fail("ftruncate");
	uint8* map = map_file(fd);
	int differ = 0;
	int wrong = 0;
	int rounds = 0;
	const bigtime_t end = system_time() + 3000000;
	while (system_time() < end) {
		const size_t size = (rounds % kPages) * kPageSize + 1 + rounds % 4000;
		uint8* page = map + size / kPageSize * kPageSize;
		if (ftruncate(fd, size) != 0)
			fail("ftruncate");
		sStop = false;
		pthread_t thread;
		if (pthread_create(&thread, NULL, &store_thread, page) != 0)
			fail("pthread_create");
		if (rounds % 2 == 0) {
			if (ftruncate(fd, size + 20000) != 0)
				fail("ftruncate");
		} else if (pwrite(fd, "x", 1, size + 19999) != 1)
			fail("write");
		sStop = true;
		pthread_join(thread, NULL);

		uint8 data[kPageSize];
		if (pread(fd, data, kPageSize, size / kPageSize * kPageSize)
				!= (ssize_t)kPageSize) {
			fail("read");
		}
		if (memcmp(data, page, kPageSize) != 0)
			differ++;
		for (size_t i = size % kPageSize; i < kPageSize; i++) {
			if (data[i] != 0 && (i % 64 != 0 || data[i] != 0x77)) {
				wrong++;
				break;
			}
		}
		rounds++;
	}
	printf("%d rounds with stores while the file grows: %d differ, %d wrong\n",
		rounds, differ, wrong);
	sFailed += differ + wrong;
	munmap(map, kMaxSize);
	close(fd);
}


static void*
touch_thread(void* _map)
{
	const uint8* map = (const uint8*)_map;
	int sum = 0;
	while (!sStop) {
		for (size_t i = 0; i < 16; i++)
			sum += ((volatile const uint8*)map)[i * kPageSize];
	}
	return (void*)(addr_t)sum;
}


/*!	The new part of a file has no pages yet when a write() fills it. Page faults
	at the same moment must not make other ones.
*/
static void
test_fill_race()
{
	int fd = open_file(O_CREAT | O_TRUNC);
	const size_t size = 16 * kPageSize;
	uint8* data = (uint8*)malloc(size);
	int wrong = 0;
	int rounds = 0;
	const bigtime_t end = system_time() + 3000000;
	while (system_time() < end) {
		if (ftruncate(fd, 0) != 0 || ftruncate(fd, size) != 0)
			fail("ftruncate");
		uint8* map = map_file(fd, size);
		sStop = false;
		pthread_t thread;
		if (pthread_create(&thread, NULL, &touch_thread, map) != 0)
			fail("pthread_create");
		snooze(rounds % 50);
		memset(data, rounds % 255 + 1, size);
		if (pwrite(fd, data, size, 0) != (ssize_t)size)
			fail("write");
		sStop = true;
		pthread_join(thread, NULL);

		if (memcmp(data, map, size) != 0)
			wrong++;
		if (pread(fd, sBuffer, size, 0) != (ssize_t)size
			|| memcmp(sBuffer, data, size) != 0) {
			wrong++;
		}
		munmap(map, size);
		rounds++;
	}
	printf("%d rounds with page faults while a hole is filled: %d wrong\n",
		rounds, wrong);
	sFailed += wrong;
	free(data);
	close(fd);
}


/*!	The same for attributes, which cannot be mapped: gaps are zeros. */
static void
test_attribute()
{
	int fd = open_file(O_CREAT | O_TRUNC);
	int attr = fs_fopen_attr(fd, "test:gap", B_RAW_TYPE,
		O_RDWR | O_CREAT | O_TRUNC);
	if (attr < 0) {
		printf("no attributes here\n");
		close(fd);
		return;
	}
	for (int i = 0; i < 200; i++) {
		const size_t first = i % 7;
		const size_t gapEnd = first + 1 + i % 500;
		close(attr);
		attr = fs_fopen_attr(fd, "test:gap", B_RAW_TYPE,
			O_RDWR | O_CREAT | O_TRUNC);
		memset(sBuffer, 0x44, 1000);
		if (i % 2 == 0) {
			// leaves something in the memory
			pwrite(attr, sBuffer, 30 + i, 0);
			close(attr);
			attr = fs_fopen_attr(fd, "test:gap", B_RAW_TYPE, O_RDWR | O_TRUNC);
			struct stat st;
			if (fstat(attr, &st) == 0 && st.st_size != 0) {
				printf("note: O_TRUNC does not empty an attribute here\n");
				break;
			}
		}
		if ((first > 0 && pwrite(attr, sBuffer, first, 0) != (ssize_t)first)
			|| pwrite(attr, "x", 1, gapEnd) != 1) {
			fail("write attribute");
		}
		memset(sBuffer, 0xff, 1000);
		ssize_t bytes = pread(attr, sBuffer, 1000, 0);
		if (bytes != (ssize_t)gapEnd + 1) {
			printf("FAIL: read of an attribute of %zu bytes: %zd\n", gapEnd + 1,
				bytes);
			sFailed++;
			break;
		}
		check_zeros(sBuffer, first, gapEnd, "the attribute", "a gap", first);
	}

	// one that gets larger than what is kept in the heap
	for (size_t size = 100; size <= 6400; size *= 4) {
		close(attr);
		fs_remove_attr(fd, "test:gap");
		attr = fs_fopen_attr(fd, "test:gap", B_RAW_TYPE,
			O_RDWR | O_CREAT | O_TRUNC);
		memset(sBuffer, 0x44, size);
		if (pwrite(attr, sBuffer, size, 0) != (ssize_t)size
			|| pwrite(attr, "x", 1, size * 4) != 1) {
			fail("write attribute");
		}
		memset(sBuffer, 0xff, size * 5);
		ssize_t bytes = pread(attr, sBuffer, size * 5, 0);
		if (bytes != (ssize_t)size * 4 + 1 || sBuffer[size - 1] != 0x44
			|| sBuffer[size * 4] != 'x') {
			printf("FAIL: an attribute that grows: %zd of %zu bytes\n", bytes,
				size * 4 + 1);
			sFailed++;
			break;
		}
		check_zeros(sBuffer, size, size * 4, "the attribute", "a large gap",
			size);
	}
	close(attr);
	close(fd);
}


int
main(int argc, char** argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(120);

	int option;
	while ((option = getopt(argc, argv, "m:")) != -1) {
		if (option != 'm')
			return 2;
		size_t bytes = atoi(optarg) * 1024L * 1024;
		void* memory = malloc(bytes);
		if (memory == NULL)
			fail("malloc");
		memset(memory, 1, bytes);
	}

	char path[B_PATH_NAME_LENGTH];
	if (optind < argc) {
		snprintf(path, sizeof(path), "%s/file_grow_map_test-%d", argv[optind],
			(int)getpid());
		sPath = path;
	}

	struct sigaction action = {};
	action.sa_handler = &fault_handler;
	sigaction(SIGSEGV, &action, NULL);
	sigaction(SIGBUS, &action, NULL);

	static const size_t kSizes[] = { 0, 1, 100, 4000, 4095, 4096, 4097, 70000,
		300001 };
	for (size_t i = 0; i < sizeof(kSizes) / sizeof(kSizes[0]); i++) {
		for (int method = 0; method < GROW_METHODS; method++) {
			test_grow(kSizes[i], (grow_method)method, false);
			test_grow(kSizes[i], (grow_method)method, true);
		}
	}
	test_race();
	test_fill_race();
	if (sPath != NULL)
		test_attribute();

	if (sPath != NULL)
		unlink(sPath);
	else
		shm_unlink("/file_grow_map_test");
	printf("%s\n", sFailed == 0 ? "PASS" : "FAILED");
	return sFailed == 0 ? 0 : 1;
}
