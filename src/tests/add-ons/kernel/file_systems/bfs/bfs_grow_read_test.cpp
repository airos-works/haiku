/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Reads files while they are written, on blocks that had other contents
	before.

	- Files that grow: what read() and mappings (shared and private) have must be
	  what was written, up to the size that fstat() told before. And all of that
	  must be there.
	- A file that grows with ftruncate(): the same, but it must be zeros.
	- A file that is written over in large pieces, while its pages are read
	  through mappings: when the write is done, read() and new mappings must have
	  the new contents.
	- A write whose buffer ends too early must not leave anything else in the file
	  than what it says it has written.
	- Mappings of a file that is written with O_NOCACHE have what was written.

	The volume should be a small one that is used for nothing else: its free
	blocks are filled with a pattern first. A full disk is not an error.

	With files that are large in comparison to the memory, their pages are
	written back and reused while they still grow, and large writes go around the
	file cache.

	Usage: bfs_grow_read_test <directory> [seconds [MB to fill [MB per file]]]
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

#include <OS.h>


static const int kFiles = 4;
	// the last one grows with ftruncate()
static const int kReaders = 3;
	// for each file: read(), shared mappings, private mappings
static const int kOverwriteReaders = 4;
static const uint8 kOld = 0xee;
static const uint8 kNew = 0x55;

static char sPath[kFiles][B_PATH_NAME_LENGTH];
static char sOverwritePath[B_PATH_NAME_LENGTH];
static off_t sMaxSize = 8 * 1024 * 1024;
static off_t sOverwriteSize;
static int64 sOverwriteOffset;
static size_t sOverwriteLength;
static volatile bool sStop = false;

static int64 sWrites, sReads, sMaps, sOverwrites, sFull;
static int64 sReadOld, sReadZero, sReadShort, sMapOld, sMapZero;
static int64 sOverwriteRead, sOverwriteMap, sErrors;


static inline uint32
next_random(uint32& random)
{
	random = random * 1664525 + 1013904223;
	return random >> 8;
}


static void
report_error(const char* what)
{
	const int error = errno;
	if (atomic_add64(&sErrors, 1) < 5)
		fprintf(stderr, "%s: %s\n", what, strerror(error));
}


static void*
grow(void* data)
{
	const addr_t index = (addr_t)data;
	const char* path = sPath[index];
	const bool truncate = index == kFiles - 1;
	uint32 random = index + 1;
	static const size_t kBuffer = 1024 * 1024;
	uint8* buffer = (uint8*)malloc(kBuffer);
	memset(buffer, kNew, kBuffer);

	while (!sStop) {
		int fd = open(path, O_RDWR | O_CREAT, 0644);
		if (fd < 0) {
			if (errno != ENOSPC)
				report_error("open");
			snooze(10000);
			continue;
		}
		off_t size = 0;
		while (!sStop && size < sMaxSize) {
			const uint32 value = next_random(random);
			size_t length = value % 16 == 0
				? value % kBuffer + 1 : value % 20000 + 1;
			ssize_t written;
			if (truncate)
				written = ftruncate(fd, size + length) == 0 ? length : -1;
			else
				written = pwrite(fd, buffer, length, size);
			if (written < 0 && errno == ENOSPC) {
				atomic_add64(&sFull, 1);
				break;
			}
			if (written <= 0) {
				report_error("write");
				break;
			}
			size += written;
			atomic_add64(&sWrites, 1);
		}
		close(fd);
		unlink(path);
			// (the readers may still have it open)
	}
	free(buffer);
	return NULL;
}


static void
check(const uint8* buffer, uint8 expected, off_t start, size_t length,
	const char* how, int64* _old, int64* _zero)
{
	for (size_t i = 0; i < length; i++) {
		if (buffer[i] == expected)
			continue;

		if (atomic_add64(buffer[i] == 0 ? _zero : _old, 1) < 5) {
			fprintf(stderr, "%s: %#x instead of %#x from byte %zu of %zu at %"
				B_PRIdOFF "\n", how, buffer[i], expected, i, length, start);
		}
		return;
	}
}


/*!	Reads the range at \a start and checks it. */
static void
read_range(int fd, uint8 expected, off_t start, size_t length)
{
	uint8 buffer[16384];
	length = min_c(length, sizeof(buffer));
	ssize_t bytes = pread(fd, buffer, length, start);
	if (bytes < (ssize_t)length && atomic_add64(&sReadShort, 1) < 5) {
		fprintf(stderr, "read %zd of %zu bytes at %" B_PRIdOFF ": %s\n", bytes,
			length, start, strerror(bytes < 0 ? errno : 0));
	}
	if (bytes > 0)
		check(buffer, expected, start, bytes, "read", &sReadOld, &sReadZero);
	atomic_add64(&sReads, 1);
}


static void
map_range(int fd, uint8 expected, off_t start, size_t length, int flags,
	int64* _old, int64* _zero)
{
	void* address = mmap(NULL, length, PROT_READ, flags, fd, start);
	if (address == MAP_FAILED) {
		if (errno != ENOMEM)
			report_error("mmap");
		return;
	}
	check((uint8*)address, expected, start, length,
		flags == MAP_SHARED ? "shared mapping" : "private mapping", _old,
		_zero);
	munmap(address, length);
	atomic_add64(&sMaps, 1);
}


static void*
read_growing(void* data)
{
	const int index = (addr_t)data / kReaders;
	const int kind = (addr_t)data % kReaders;
	const char* path = sPath[index];
	const uint8 expected = index == kFiles - 1 ? 0 : kNew;
	uint32 random = find_thread(NULL);

	while (!sStop) {
		int fd = open(path, O_RDONLY);
		if (fd < 0) {
			snooze(1000);
			continue;
		}
		struct stat st;
		off_t last = 0;
		for (int i = 0; i < 2000 && !sStop && fstat(fd, &st) == 0; i++) {
			if (st.st_size == last)
				continue;
			last = st.st_size;

			if (kind == 0) {
				off_t start = max_c(last - 16384, 0);
				read_range(fd, expected, start, last - start);

				// and somewhere before
				start = (off_t)next_random(random) * 64 % last;
				read_range(fd, expected, start, last - start);
			} else {
				const off_t start = max_c(last - 3 * B_PAGE_SIZE, 0)
					/ B_PAGE_SIZE * B_PAGE_SIZE;
				map_range(fd, expected, start, last - start,
					kind == 1 ? MAP_SHARED : MAP_PRIVATE, &sMapOld, &sMapZero);
				read_range(fd, expected, start, last - start);
			}
		}
		close(fd);
	}
	return NULL;
}


/*!	Reads the pages that are just being written over through mappings. Any
	contents are fine here.
*/
static void*
map_overwritten(void* data)
{
	uint32 random = find_thread(NULL);
	int fd = open(sOverwritePath, O_RDONLY);
	if (fd < 0) {
		report_error("open");
		return NULL;
	}
	while (!sStop) {
		const size_t length = sOverwriteLength;
		if (length == 0) {
			snooze(100);
			continue;
		}
		const off_t start = (atomic_get64(&sOverwriteOffset)
			+ next_random(random) % length) / B_PAGE_SIZE * B_PAGE_SIZE;
		// (at times a shared one: then the write uses the cache)
		volatile uint8* address = (volatile uint8*)mmap(NULL, B_PAGE_SIZE,
			PROT_READ, next_random(random) % 64 == 0 ? MAP_SHARED : MAP_PRIVATE,
			fd, start);
		if (address == MAP_FAILED)
			continue;
		(void)address[0];
		munmap((void*)address, B_PAGE_SIZE);
	}
	close(fd);
	return NULL;
}


static void*
overwrite(void* data)
{
	static const size_t kLength = 512 * 1024;
	uint8* buffer = (uint8*)malloc(kLength);
	uint32 random = 1;
	uint8 value = 0;

	int fd = open(sOverwritePath, O_RDWR);
	if (fd < 0) {
		report_error("open");
		return NULL;
	}
	while (!sStop) {
		if (++value == 0)
			value++;
		const size_t length = 64 * 1024
			+ next_random(random) % (kLength - 64 * 1024);
		const off_t start = (off_t)next_random(random) * 512
			% (sOverwriteSize - length);
		memset(buffer, value, length);
		atomic_set64(&sOverwriteOffset, start);
		sOverwriteLength = length;

		if (pwrite(fd, buffer, length, start) != (ssize_t)length) {
			report_error("overwrite");
			break;
		}
		atomic_add64(&sOverwrites, 1);

		memset(buffer, 0, length);
		if (pread(fd, buffer, length, start) != (ssize_t)length)
			report_error("read overwritten");
		check(buffer, value, start, length, "read of overwritten data",
			&sOverwriteRead, &sOverwriteRead);

		const off_t mapStart = (start + B_PAGE_SIZE - 1) / B_PAGE_SIZE
			* B_PAGE_SIZE;
		map_range(fd, value, mapStart, start + length - mapStart, MAP_PRIVATE,
			&sOverwriteMap, &sOverwriteMap);
	}
	close(fd);
	free(buffer);
	return NULL;
}


/*!	Makes a file longer from a buffer whose second half does not exist. */
static void
test_failing_write(const char* directory)
{
	static const size_t kGood = 300 * 1024;
	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/failing", directory);
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	uint8* buffer = (uint8*)mmap(NULL, 2 * kGood, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (fd < 0 || buffer == MAP_FAILED) {
		report_error("test_failing_write()");
		return;
	}
	memset(buffer, kNew, kGood);
	munmap(buffer + kGood, kGood);

	off_t size = 0;
	for (int i = 0; i < 10; i++) {
		if (pwrite(fd, buffer, 1000, size) != 1000)
			report_error("write");
		size += 1000;

		const ssize_t written = pwrite(fd, buffer, 2 * kGood, size);
		if (written > 0)
			size += written;

		struct stat st;
		if (fstat(fd, &st) != 0 || st.st_size != size) {
			fprintf(stderr, "write returned %zd, but the size is %" B_PRIdOFF
				" instead of %" B_PRIdOFF "\n", written, st.st_size, size);
			atomic_add64(&sErrors, 1);
			size = st.st_size;
		}
		for (off_t offset = 0; offset < size; offset += 16384)
			read_range(fd, kNew, offset, min_c(size - offset, 16384));
		map_range(fd, kNew, 0, size, MAP_SHARED, &sMapOld, &sMapZero);
	}
	munmap(buffer, kGood);
	close(fd);
	unlink(path);
}


static void
test_uncached(const char* directory)
{
	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/uncached", directory);
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_NOCACHE, 0644);
	uint8 buffer[7000];
	if (fd < 0 && (errno == B_UNSUPPORTED || errno == B_NOT_SUPPORTED)) {
		// as on FAT
		printf("no files without cache here\n");
		return;
	}
	if (fd < 0) {
		report_error("test_uncached()");
		return;
	}

	off_t size = 0;
	memset(buffer, kNew, sizeof(buffer));
	for (int i = 0; i < 50; i++) {
		if (pwrite(fd, buffer, sizeof(buffer), size) != (ssize_t)sizeof(buffer))
			report_error("write without cache");
		size += sizeof(buffer);
		read_range(fd, kNew, size - sizeof(buffer), sizeof(buffer));
			// this leaves the last page in the cache
		map_range(fd, kNew, 0, size, i % 2 ? MAP_SHARED : MAP_PRIVATE,
			&sMapOld, &sMapZero);
	}

	memset(buffer, 1, sizeof(buffer));
	if (pwrite(fd, buffer, sizeof(buffer), B_PAGE_SIZE)
			!= (ssize_t)sizeof(buffer))
		report_error("write without cache");
	map_range(fd, 1, B_PAGE_SIZE, sizeof(buffer), MAP_SHARED, &sMapOld,
		&sMapZero);
	close(fd);
	unlink(path);
}


int
main(int argc, char** argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <directory> [seconds [MB to fill "
			"[MB per file]]]\n",
			argv[0]);
		return 1;
	}
	const int seconds = argc > 2 ? atoi(argv[2]) : 20;
	const int megaBytes = argc > 3 ? atoi(argv[3]) : 100;
	if (argc > 4)
		sMaxSize = (off_t)atoi(argv[4]) * 1024 * 1024;
	sOverwriteSize = min_c(sMaxSize, 256 * 1024 * 1024);

	// leave the pattern in the free blocks
	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/fill", argv[1]);
	snprintf(sOverwritePath, sizeof(sOverwritePath), "%s/overwrite", argv[1]);
	static uint8 pattern[1024 * 1024];
	memset(pattern, kOld, sizeof(pattern));
	for (int pass = 0; pass < 2; pass++) {
		int fd = open(pass == 0 ? path : sOverwritePath,
			O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd < 0) {
			perror(path);
			return 1;
		}
		const off_t size = pass == 0
			? (off_t)megaBytes * 1024 * 1024 : sOverwriteSize;
		for (off_t i = 0; i < size; i += sizeof(pattern)) {
			if (write(fd, pattern, sizeof(pattern))
					!= (ssize_t)sizeof(pattern)) {
				if (pass == 0)
					break;
				perror(sOverwritePath);
				return 1;
			}
		}
		fsync(fd);
		close(fd);
		if (pass == 0)
			unlink(path);
		sync();
	}

	test_failing_write(argv[1]);
	test_uncached(argv[1]);

	pthread_t threads[kFiles * (1 + kReaders) + 1 + kOverwriteReaders];
	int count = 0;
	for (int i = 0; i < kFiles; i++) {
		snprintf(sPath[i], sizeof(sPath[i]), "%s/grow%d", argv[1], i);
		pthread_create(&threads[count++], NULL, grow, (void*)(addr_t)i);
		for (int j = 0; j < kReaders; j++) {
			pthread_create(&threads[count++], NULL, read_growing,
				(void*)(addr_t)(i * kReaders + j));
		}
	}
	pthread_create(&threads[count++], NULL, overwrite, NULL);
	for (int i = 0; i < kOverwriteReaders; i++)
		pthread_create(&threads[count++], NULL, map_overwritten, NULL);

	sleep(seconds);
	sStop = true;
	alarm(120);
		// (in case one of them hangs)
	for (int i = 0; i < count; i++)
		pthread_join(threads[i], NULL);
	unlink(sOverwritePath);

	printf("%" B_PRId64 " writes, %" B_PRId64 " times the disk was full\n",
		sWrites, sFull);
	printf("%" B_PRId64 " reads: %" B_PRId64 " old contents, %" B_PRId64
		" zeros, %" B_PRId64 " short\n", sReads, sReadOld, sReadZero,
		sReadShort);
	printf("%" B_PRId64 " mappings: %" B_PRId64 " old contents, %" B_PRId64
		" zeros\n", sMaps, sMapOld, sMapZero);
	printf("%" B_PRId64 " times written over: %" B_PRId64 " reads and %"
		B_PRId64 " mappings with old contents\n", sOverwrites, sOverwriteRead,
		sOverwriteMap);
	printf("%" B_PRId64 " errors\n", sErrors);

	const bool passed = sReadOld == 0 && sReadZero == 0 && sReadShort == 0
		&& sMapOld == 0 && sMapZero == 0 && sOverwriteRead == 0
		&& sOverwriteMap == 0 && sErrors == 0 && sReads > 0 && sMaps > 0
		&& sOverwrites > 0;
	printf("%s\n", passed ? "PASSED" : "FAILED");
	return passed ? 0 : 1;
}
