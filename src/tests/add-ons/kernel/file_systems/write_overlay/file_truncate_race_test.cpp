/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Makes a file shorter and longer again and again, while other threads read
	it, and map it (shared and private) and use the mappings. Nothing may hang
	or crash the kernel, and each byte that is read has to be the one the file
	had there from the start, or 0.

	file_truncate_race_test [-n] [-s seed] [-t milliseconds] <file>...
		Files that don't exist or are empty are filled first. On the write
		overlay, files of the volume below find more; make them with -c on the
		volume that is mounted below it later.
		-c	only makes the files
		-n	does not look at the data, for file systems that show what was on
			the disk while a file grows
		Exits with 0 if all is well.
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

#include <OS.h>


static const size_t kPageSize = 4096;
static const size_t kNewFileSize = 1500000;
static const int kReaders = 5;
static const int kThreads = 8;

static const char* sPath;
static off_t sSize;
static bool sCheckData = true;
static int32 sStop;
static int32 sReads;
static int32 sMappings;

static __thread sigjmp_buf sJumpBuffer;
static __thread volatile bool sMayFault;


static uint8
original(off_t offset)
{
	uint64 value = offset / 8 * 0x9e3779b97f4a7c15ULL;
	value ^= value >> 29;
	return (value >> (8 * (offset % 8))) | 1;
}


static void
fail(const char* what, off_t offset)
{
	printf("FAIL: %s: %s at %lld: %s\n", sPath, what, (long long)offset,
		strerror(errno));
	exit(1);
}


static void
check(const uint8* data, off_t offset, size_t length, const char* what)
{
	if (!sCheckData)
		return;
	for (size_t i = 0; i < length; i++) {
		if (data[i] != 0 && data[i] != original(offset + i)) {
			errno = 0;
			fail(what, offset + i);
		}
	}
}


static void
handle_fault(int signal)
{
	if (!sMayFault) {
		static const char kMessage[] = "FAIL: unexpected fault\n";
		write(STDOUT_FILENO, kMessage, sizeof(kMessage) - 1);
		_exit(2);
	}
	siglongjmp(sJumpBuffer, 1);
}


static void*
reader(void* argument)
{
	unsigned int seed = (addr_t)argument;
	const size_t chunkSize = seed % 2 != 0 ? 65536 : kPageSize;
	uint8* buffer = (uint8*)malloc(chunkSize);

	while (atomic_get(&sStop) == 0) {
		int fd = open(sPath, O_RDONLY);
		if (fd < 0)
			fail("open", 0);
		off_t offset = 0;
		if (rand_r(&seed) % 3 == 0)
			offset = rand_r(&seed) % sSize / kPageSize * kPageSize;

		ssize_t bytesRead;
		while (atomic_get(&sStop) == 0
			&& (bytesRead = pread(fd, buffer, chunkSize, offset)) > 0) {
			check(buffer, offset, bytesRead, "read()");
			offset += bytesRead;
			atomic_add(&sReads, 1);
		}
		close(fd);
	}

	free(buffer);
	return NULL;
}


static void*
mapper(void* argument)
{
	unsigned int seed = (addr_t)argument;
	uint8 buffer[kPageSize];
	int fd = open(sPath, O_RDWR);
	if (fd < 0)
		fail("open", 0);

	while (atomic_get(&sStop) == 0) {
		const size_t size = (1 + rand_r(&seed) % 100) * kPageSize;
		const off_t offset = rand_r(&seed) % sSize / kPageSize * kPageSize;
		const bool shared = rand_r(&seed) % 3 != 0;
		uint8* map = (uint8*)mmap(NULL, size, PROT_READ | PROT_WRITE,
			shared ? MAP_SHARED : MAP_PRIVATE, fd, offset);
		if (map == MAP_FAILED)
			continue;
				// the file is too short right now
		atomic_add(&sMappings, 1);

		for (size_t i = 0; i < size; i += kPageSize) {
			// (no longer in the file: that is a fault)
			if (sigsetjmp(sJumpBuffer, 1) == 0) {
				sMayFault = true;
				memcpy(buffer, map + i, kPageSize);
				volatile uint8* data = map + i;
					// the stores must not move behind the next line
				if (rand_r(&seed) % 4 == 0)
					data[7] = 0;
				if (rand_r(&seed) % 4 == 0)
					data[9] = original(offset + i + 9);
				sMayFault = false;
				check(buffer, offset + i, kPageSize,
					shared ? "shared mapping" : "private mapping");
			} else
				sMayFault = false;
		}
		munmap(map, size);
	}

	close(fd);
	return NULL;
}


static void
make_file()
{
	int fd = open(sPath, O_WRONLY | O_CREAT, 0644);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) != 0)
		fail("creating it", 0);
	if (st.st_size > 0) {
		close(fd);
		return;
	}
	uint8* data = (uint8*)malloc(kNewFileSize);
	for (size_t i = 0; i < kNewFileSize; i++)
		data[i] = original(i);
	if (write(fd, data, kNewFileSize) != (ssize_t)kNewFileSize)
		fail("filling it", 0);
	free(data);
	close(fd);
}


static int32
truncate_it(unsigned int seed, bigtime_t duration)
{
	static const size_t kBufferSize = 300000;
	uint8* buffer = (uint8*)malloc(kBufferSize);
	int fd = open(sPath, O_RDWR);
	if (fd < 0)
		fail("open", 0);

	int32 count = 0;
	const bigtime_t end = system_time() + duration;
	while (system_time() < end) {
		off_t size = rand_r(&seed) % sSize;
		if (rand_r(&seed) % 2 == 0)
			size = size / kPageSize * kPageSize;
		if (rand_r(&seed) % 6 == 0)
			size = 0;
		if (ftruncate(fd, size) != 0)
			fail("making it shorter", size);
		count++;
		if (rand_r(&seed) % 3 == 0)
			snooze(rand_r(&seed) % 2000);

		switch (rand_r(&seed) % 3) {
			case 0:
				if (ftruncate(fd, sSize) != 0)
					fail("making it longer", sSize);
				break;
			case 1:
			{
				const off_t offset = rand_r(&seed) % sSize;
				const size_t length = std::min(
					(off_t)(rand_r(&seed) % kBufferSize), sSize - offset);
				for (size_t i = 0; i < length; i++)
					buffer[i] = original(offset + i);
				if (pwrite(fd, buffer, length, offset) != (ssize_t)length)
					fail("write()", offset);
				break;
			}
		}
	}

	close(fd);
	free(buffer);
	return count;
}


int
main(int argc, char** argv)
{
	unsigned int seed = 1;
	bigtime_t duration = 2000000;
	bool createOnly = false;
	int option;
	while ((option = getopt(argc, argv, "cns:t:")) != -1) {
		switch (option) {
			case 'c':
				createOnly = true;
				break;
			case 'n':
				sCheckData = false;
				break;
			case 's':
				seed = atoi(optarg);
				break;
			case 't':
				duration = atoi(optarg) * 1000LL;
				break;
			default:
				return 1;
		}
	}
	if (optind >= argc) {
		fprintf(stderr, "usage: %s [-c] [-n] [-s seed] [-t milliseconds] "
			"<file>...\n", argv[0]);
		return 1;
	}

	signal(SIGSEGV, handle_fault);
	signal(SIGBUS, handle_fault);

	int32 count = 0;
	for (int i = optind; i < argc; i++, seed++) {
		sPath = argv[i];
		make_file();
		if (createOnly)
			continue;

		struct stat st;
		if (stat(sPath, &st) != 0 || st.st_size == 0)
			fail("stat()", 0);
		sSize = st.st_size;

		// a deadline: threads that hang in the kernel cannot be waited for
		alarm(duration / 1000000 + 60);
		atomic_set(&sStop, 0);
		pthread_t threads[kThreads];
		for (int j = 0; j < kThreads; j++) {
			pthread_create(&threads[j], NULL, j < kReaders ? reader : mapper,
				(void*)(addr_t)(seed * kThreads + j + 1));
		}
		count += truncate_it(seed, duration);
		atomic_set(&sStop, 1);
		for (int j = 0; j < kThreads; j++)
			pthread_join(threads[j], NULL);
	}

	if (!createOnly) {
		printf("PASS: %d truncations, %d reads, %d mappings\n", (int)count,
			(int)sReads, (int)sMappings);
	}
	return 0;
}
