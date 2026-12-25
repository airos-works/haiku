/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Compares files with a model in memory while they are changed in all the
	ways there are: write(), appending, ftruncate(), O_TRUNC, stores through a
	shared mapping, and writes and reads whose buffer is a mapping of the same
	file. Every way to read them (read(), a descriptor with O_NOCACHE, two
	shared mappings, a new private mapping) has to see the same.

	write_overlay_content_test [-c] [-s seed] [-n operations] <directory> [<file>...]
		Works on a new file in the directory, and on each of the files, that
		are changed: on the write overlay, use some of the volume below.
		With -c, O_NOCACHE is not used: it goes past the file cache of most
		file systems.
		A seed tells which operations are done. Exits with 0 if all is well.
*/


#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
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


static const size_t kMaxSize = 2 * 1024 * 1024;
static const size_t kPageSize = 4096;

static unsigned int sSeed = 1;
static int sOperations = 3000;

static int sRawFlags = O_NOCACHE;

static uint8* sModel;
static uint8* sBuffer;
static size_t sSize;
static const char* sPath;
static int sFD;
static int sRawFD;
static uint8* sMap;
static uint8* sMap2;
static size_t sMapSize;

static char sLog[16][128];
static int sLogIndex;


static void
fail(const char* what, size_t offset = 0)
{
	int error = errno;
	printf("FAIL: %s: %s at %zu (size %zu), %s\n", sPath, what, offset, sSize,
		strerror(error));
	for (int i = 16; i > 0; i--) {
		if (sLogIndex >= i)
			printf("  %s\n", sLog[(sLogIndex - i) % 16]);
	}
	exit(1);
}


static void
note(const char* what, size_t offset, size_t length)
{
	snprintf(sLog[sLogIndex++ % 16], sizeof(sLog[0]),
		"%s at %zu, length %zu, size was %zu", what, offset, length, sSize);
}


static size_t
random_below(size_t limit)
{
	return limit == 0 ? 0
		: (((size_t)rand_r(&sSeed) << 15) ^ rand_r(&sSeed)) % limit;
}


static size_t
random_length()
{
	switch (random_below(4)) {
		case 0:
			return 1 + random_below(100);
		case 1:
			return 1 + random_below(3 * kPageSize);
		case 2:
			return kPageSize * (1 + random_below(8));
		default:
			return 1 + random_below(400000);
	}
}


static void
fill(uint8* buffer, size_t length)
{
	uint32 value = rand_r(&sSeed) | 1;
	for (size_t i = 0; i < length; i++) {
		value = value * 1103515245 + 12345;
		buffer[i] = value >> 16;
	}
}


static void
compare(const uint8* data, size_t offset, size_t length, const char* what)
{
	if (memcmp(data, sModel + offset, length) == 0)
		return;
	for (size_t i = 0; i < length; i++) {
		if (data[i] != sModel[offset + i]) {
			errno = 0;
			fail(what, offset + i);
		}
	}
}


static void
check_all()
{
	struct stat st;
	if (fstat(sFD, &st) != 0 || st.st_size != (off_t)sSize)
		fail("wrong size", st.st_size);

	if (pread(sFD, sBuffer, kMaxSize, 0) != (ssize_t)sSize)
		fail("read all");
	compare(sBuffer, 0, sSize, "read() differs");

	if (pread(sRawFD, sBuffer, kMaxSize, 0) != (ssize_t)sSize)
		fail("read all, O_NOCACHE");
	compare(sBuffer, 0, sSize, "O_NOCACHE read() differs");

	compare(sMap, 0, std::min(sSize, sMapSize), "mapping differs");
	compare(sMap2, 0, std::min(sSize, sMapSize), "second mapping differs");

	// what is behind the end in the last page must not come to light: the
	// tests that make the file larger find it if it does

	if (sSize > 0) {
		uint8* map = (uint8*)mmap(NULL, sSize, PROT_READ | PROT_WRITE,
			MAP_PRIVATE, sFD, 0);
		if (map == MAP_FAILED)
			fail("private mapping");
		compare(map, 0, sSize, "private mapping differs");
		map[random_below(sSize)]++;
			// nobody else may see it
		munmap(map, sSize);
	}
}


static void
wrote(size_t offset, const uint8* data, size_t length)
{
	if (offset > sSize)
		memset(sModel + sSize, 0, offset - sSize);
	memmove(sModel + offset, data, length);
	if (offset + length > sSize)
		sSize = offset + length;
}


/*!	Only what the file has can be mapped. When \a wide is set, it is made
	larger for that, so that it can grow into the mappings later.
*/
static void
open_file(bool wide)
{
	sFD = open(sPath, O_RDWR | O_CREAT, 0644);
	sRawFD = open(sPath, O_RDWR | sRawFlags);
	if (sFD < 0 || sRawFD < 0)
		fail("open");

	sMapSize = wide ? kMaxSize
		: (sSize + kPageSize - 1) / kPageSize * kPageSize;
	if (sMapSize == 0)
		return;
	if (wide && ftruncate(sFD, kMaxSize) != 0)
		fail("ftruncate");
	sMap = (uint8*)mmap(NULL, sMapSize, PROT_READ | PROT_WRITE, MAP_SHARED,
		sFD, 0);
	sMap2 = (uint8*)mmap(NULL, sMapSize, PROT_READ, MAP_SHARED, sFD, 0);
	if (sMap == MAP_FAILED || sMap2 == MAP_FAILED)
		fail("mmap");
	if (wide && ftruncate(sFD, sSize) != 0)
		fail("ftruncate");
}


static void
close_file()
{
	if (sMapSize > 0) {
		munmap(sMap, sMapSize);
		munmap(sMap2, sMapSize);
	}
	close(sFD);
	close(sRawFD);
}


static void
do_operation()
{
	size_t offset = random_below(kMaxSize - 1);
	if (random_below(3) != 0)
		offset = random_below(sSize + 5000);
	if (random_below(4) == 0)
		offset = offset / kPageSize * kPageSize;
	if (offset >= kMaxSize)
		offset = kMaxSize - 1;
	size_t length = std::min(random_length(), kMaxSize - offset);
	const size_t mapped = std::min(sSize, sMapSize);

	switch (random_below(13)) {
		case 0:
		case 1:
		{
			note("write", offset, length);
			fill(sBuffer, length);
			int fd = random_below(4) == 0 ? sRawFD : sFD;
			if (pwrite(fd, sBuffer, length, offset) != (ssize_t)length)
				fail("write", offset);
			wrote(offset, sBuffer, length);
			break;
		}
		case 2:
		{
			length = std::min(length, kMaxSize - sSize);
			if (length == 0)
				break;
			note("append", sSize, length);
			fill(sBuffer, length);
			int fd = open(sPath, O_WRONLY | O_APPEND);
			if (fd < 0 || write(fd, sBuffer, length) != (ssize_t)length)
				fail("append");
			close(fd);
			wrote(sSize, sBuffer, length);
			break;
		}
		case 3:
		{
			size_t size = random_below(3) == 0 ? random_below(kMaxSize)
				: random_below(sSize + 1);
			note("ftruncate", size, 0);
			if (ftruncate(sFD, size) != 0)
				fail("ftruncate", size);
			if (size > sSize)
				memset(sModel + sSize, 0, size - sSize);
			sSize = size;
			break;
		}
		case 4:
		{
			if (random_below(8) != 0)
				break;
			note("O_TRUNC", 0, 0);
			int fd = open(sPath, O_WRONLY | O_TRUNC);
			if (fd < 0)
				fail("O_TRUNC");
			close(fd);
			sSize = 0;
			break;
		}
		case 5:
		case 6:
		{
			// store through the mapping
			if (offset >= mapped)
				break;
			length = std::min(length, mapped - offset);
			note("store", offset, length);
			fill(sBuffer, length);
			memcpy(sMap + offset, sBuffer, length);
			memcpy(sModel + offset, sBuffer, length);
			break;
		}
		case 7:
		{
			// write() from the mapping
			size_t from = random_below(mapped);
			length = std::min(length, mapped - from);
			if (length == 0)
				break;
			if (offset < from + length && from < offset + length) {
				// the result of overlapping ones is not defined
				break;
			}
			note("write from the mapping", offset, length);
			if (offset > sSize) {
				// (the hole does not overlap)
				memset(sModel + sSize, 0, offset - sSize);
			}
			if (random_below(2) == 0) {
				// have it read in by the write()
				madvise(sMap2, sMapSize, MADV_DONTNEED);
			}
			if (pwrite(sFD, sMap2 + from, length, offset) != (ssize_t)length)
				fail("write from the mapping", offset);
			memcpy(sModel + offset, sModel + from, length);
			if (offset + length > sSize)
				sSize = offset + length;
			break;
		}
		case 8:
		{
			// read() into the mapping
			size_t from = random_below(sSize);
			if (offset >= mapped)
				break;
			length = std::min(length, sSize - from);
			length = std::min(length, mapped - offset);
			if (length == 0 || (offset < from + length
					&& from < offset + length)) {
				break;
			}
			note("read into the mapping", offset, length);
			if (pread(sFD, sMap + offset, length, from) != (ssize_t)length)
				fail("read into the mapping", from);
			memcpy(sModel + offset, sModel + from, length);
			break;
		}
		case 9:
		{
			note("reopen", 0, 0);
			close_file();
			open_file(random_below(2) == 0);
			break;
		}
		case 10:
		{
			if (sSize % kPageSize == 0 || sSize > sMapSize)
				break;
			note("store behind the end", sSize, 0);
			memset(sMap + sSize, 0x55, kPageSize - sSize % kPageSize);
			break;
		}
		default:
		{
			if (offset >= sSize)
				break;
			note("read", offset, length);
			size_t expected = std::min(length, sSize - offset);
			int fd = random_below(4) == 0 ? sRawFD : sFD;
			if (pread(fd, sBuffer, length, offset) != (ssize_t)expected)
				fail("read", offset);
			compare(sBuffer, offset, expected, "read() differs");
			if (offset + expected <= sMapSize) {
				compare((random_below(2) == 0 ? sMap : sMap2) + offset, offset,
					expected, "mapping differs");
			}
			break;
		}
	}
}


static void
test_file(const char* path)
{
	sPath = path;
	sLogIndex = 0;

	int fd = open(path, O_RDWR | O_CREAT, 0644);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) != 0)
		fail("open");
	if (st.st_size > (off_t)kMaxSize)
		fail("file too large");
	sSize = st.st_size;
	memset(sModel, 0, kMaxSize);
	if (pread(fd, sModel, kMaxSize, 0) != (ssize_t)sSize)
		fail("first read");
	close(fd);
	printf("%s: %zu bytes\n", path, sSize);

	open_file(false);
	check_all();
	if (fsync(sFD) != 0)
		fail("fsync");
	for (int i = 0; i < sOperations; i++) {
		do_operation();
		if (i < 20 || i % 16 == 0)
			check_all();
	}
	check_all();
	close_file();

	open_file(false);
	check_all();
	close_file();
}


// #pragma mark - several threads


static const size_t kSharedSize = 256 * 1024;
static bigtime_t sEnd;
static int sSharedErrors;


/*!	Each thread has its own pages, and reads into, and writes from, a mapping
	of the file they are in.
*/
static void*
shared_thread(void* _index)
{
	const size_t index = (size_t)_index;
	unsigned int seed = index;
	uint8 local[3 * kPageSize];
	const size_t slots = kSharedSize / (sizeof(local) * 8);
	uint8 value = index;
	uint8 current[64] = {};
	while (system_time() < sEnd) {
		const size_t slot = rand_r(&seed) % slots;
		const size_t offset = (slot * 8 + index) * sizeof(local);
		switch (rand_r(&seed) % 4) {
			case 0:
				memset(local, ++value, sizeof(local));
				if (pwrite(sFD, local, sizeof(local), offset)
						!= (ssize_t)sizeof(local)) {
					atomic_add(&sSharedErrors, 1);
				}
				current[slot] = value;
				break;
			case 1:
				memset(sMap + offset, ++value, sizeof(local));
				current[slot] = value;
				break;
			case 2:
			{
				const size_t to = rand_r(&seed) % slots;
				if (to == slot)
					break;
				const size_t toOffset = (to * 8 + index) * sizeof(local);
				if ((rand_r(&seed) % 2 == 0
						? pread(sFD, sMap + toOffset, sizeof(local), offset)
						: pwrite(sFD, sMap2 + offset, sizeof(local), toOffset))
						!= (ssize_t)sizeof(local)) {
					atomic_add(&sSharedErrors, 1);
				}
				current[to] = current[slot];
				break;
			}
			case 3:
				if (pread(sFD, local, sizeof(local), offset)
						!= (ssize_t)sizeof(local)) {
					atomic_add(&sSharedErrors, 1);
				}
				for (size_t i = 0; i < sizeof(local); i++) {
					if (local[i] != current[slot]
						|| sMap2[offset + i] != current[slot]) {
						atomic_add(&sSharedErrors, 1);
						break;
					}
				}
				break;
		}
	}
	return NULL;
}


static void
test_threads(const char* path, bool resize)
{
	sPath = path;
	sSize = kSharedSize;
	sLogIndex = 0;
	if (truncate(path, 0) != 0 || truncate(path, kSharedSize) != 0)
		fail("truncate");
	open_file(false);

	sSharedErrors = 0;
	sEnd = system_time() + 4000000;
	pthread_t threads[8];
	for (size_t i = 0; i < 8; i++)
		pthread_create(&threads[i], NULL, &shared_thread, (void*)i);
	while (resize && system_time() < sEnd) {
		// behind the pages in use
		if (ftruncate(sFD, kSharedSize + 100000) != 0
			|| ftruncate(sFD, kSharedSize + 100) != 0) {
			atomic_add(&sSharedErrors, 1);
		}
	}
	for (size_t i = 0; i < 8; i++)
		pthread_join(threads[i], NULL);
	errno = 0;
	if (sSharedErrors != 0)
		fail("threads found errors", sSharedErrors);
	close_file();
	printf("%s: threads%s ok\n", path, resize ? " and ftruncate()" : "");
}


// #pragma mark - attributes


static void
test_attributes(const char* path)
{
	sPath = path;
	sSize = 0;
	sLogIndex = 0;
	int file = open(path, O_RDWR | O_CREAT, 0644);
	if (file < 0)
		fail("open");

	static const char* const kName = "test:content";
	int fd = fs_fopen_attr(file, kName, B_RAW_TYPE,
		O_RDWR | O_CREAT | O_TRUNC);
	if (fd < 0)
		fail("fs_fopen_attr");
	for (int i = 0; i < 400; i++) {
		size_t offset = random_below(sSize + 200);
		size_t length = random_length() % 6000 + 1;
		if (i % 50 == 49) {
			close(fd);
			fd = fs_fopen_attr(file, kName, B_RAW_TYPE, O_RDWR | O_TRUNC);
			sSize = 0;
			offset = 0;
		}
		note("write attribute", offset, length);
		fill(sBuffer, length);
		if (pwrite(fd, sBuffer, length, offset) != (ssize_t)length)
			fail("write attribute", offset);
		wrote(offset, sBuffer, length);
		if (pread(fd, sBuffer, kMaxSize, 0) != (ssize_t)sSize)
			fail("read attribute");
		compare(sBuffer, 0, sSize, "attribute differs");
	}

	// still there for who has it open
	if (fs_remove_attr(file, kName) != 0)
		fail("fs_remove_attr");
	if (pread(fd, sBuffer, kMaxSize, 0) != (ssize_t)sSize)
		fail("read removed attribute");
	compare(sBuffer, 0, sSize, "removed attribute differs");
	close(fd);
	close(file);
	printf("%s: attributes ok\n", path);
}


int
main(int argc, char** argv)
{
	int option;
	while ((option = getopt(argc, argv, "s:n:c")) != -1) {
		if (option == 's')
			sSeed = atoi(optarg);
		else if (option == 'n')
			sOperations = atoi(optarg);
		else if (option == 'c')
			sRawFlags = 0;
		else
			return 2;
	}
	if (optind >= argc) {
		fprintf(stderr, "usage: %s [-c] [-s seed] [-n operations] <directory> "
			"[<file>...]\n", argv[0]);
		return 2;
	}

	alarm(60 + sOperations / 10 * (argc - optind));
		// a hang is a failure, too

	sModel = (uint8*)malloc(kMaxSize);
	sBuffer = (uint8*)malloc(kMaxSize);
	setvbuf(stdout, NULL, _IOLBF, 0);

	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/content-test-%d", argv[optind],
		(int)getpid());
	test_file(path);
	test_threads(path, false);
	test_threads(path, true);
	test_attributes(path);

	char renamed[B_PATH_NAME_LENGTH];
	snprintf(renamed, sizeof(renamed), "%s.renamed", path);
	if (rename(path, renamed) != 0)
		fail("rename");
	test_file(renamed);
	unlink(renamed);

	for (int i = optind + 1; i < argc; i++) {
		test_file(argv[i]);
		test_attributes(argv[i]);
	}

	printf("PASS\n");
	return 0;
}
