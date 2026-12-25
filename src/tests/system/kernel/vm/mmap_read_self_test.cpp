/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	read() and write() whose buffer is a mapping of the same file: while the
	kernel copies, the pages it works on are busy, and the buffer can be the
	same ones, not mapped yet. The call has to work nevertheless, and must not
	change anything else.

	mmap_read_self_test [<directory>]
*/


#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <OS.h>


static const size_t kPageSize = B_PAGE_SIZE;
static const size_t kPages = 300;
	// more than what is locked into memory at a time
static const size_t kSize = kPages * kPageSize - 1000;

static int sFD;
static uint8* sData;
static uint8* sBuffer;
static int sErrors;


static void
fail(const char* what, ssize_t result)
{
	printf("FAIL: %s: %zd, %s\n", what, result, strerror(errno));
	exit(1);
}


static uint8*
map_file()
{
	// a new mapping has no page mapped yet
	uint8* map = (uint8*)mmap(NULL, kSize, PROT_READ | PROT_WRITE, MAP_SHARED,
		sFD, 0);
	if (map == MAP_FAILED)
		fail("mmap", -1);
	return map;
}


static void
check_file(const char* what)
{
	memset(sBuffer, 0, kSize);
	ssize_t bytes = pread(sFD, sBuffer, kSize, 0);
	if (bytes != (ssize_t)kSize)
		fail(what, bytes);
	for (size_t i = 0; i < kSize; i++) {
		if (sBuffer[i] != sData[i]) {
			printf("FAIL: %s: byte %zu is %#x, not %#x\n", what, i, sBuffer[i],
				sData[i]);
			exit(1);
		}
	}
	printf("ok: %s\n", what);
}


static void
transfer(bool write, size_t offset, size_t bufferOffset, size_t length,
	const char* what)
{
	uint8* map = map_file();
	ssize_t bytes = write ? pwrite(sFD, map + bufferOffset, length, offset)
		: pread(sFD, map + bufferOffset, length, offset);
	if (bytes != (ssize_t)length)
		fail(what, bytes);
	if (write)
		memmove(sData + offset, sData + bufferOffset, length);
	else
		memmove(sData + bufferOffset, sData + offset, length);
	munmap(map, kSize);
	check_file(what);
}


/*!	Four threads read and write between two halves in both directions: each
	may have the pages busy that the buffer of another consists of.
*/
static void*
copy_thread(void* _index)
{
	const size_t index = (size_t)_index;
	const size_t half = 64 * kPageSize;
	const size_t offset = (index % 2) * half;
	const bigtime_t end = system_time() + 2000000;
	while (system_time() < end) {
		uint8* map = map_file();
		ssize_t bytes = index < 2 ? pread(sFD, map + half - offset, half, offset)
			: pwrite(sFD, map + half - offset, half, offset);
		if (bytes != (ssize_t)half)
			atomic_add(&sErrors, 1);
		munmap(map, kSize);
	}
	return NULL;
}


int
main(int argc, char** argv)
{
	alarm(60);
		// a hang is a failure, too

	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/mmap-read-self-test-%d",
		argc > 1 ? argv[1] : "/tmp", (int)getpid());
	sFD = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
	if (sFD < 0)
		fail(path, -1);
	unlink(path);

	sData = (uint8*)malloc(kSize);
	sBuffer = (uint8*)malloc(kSize);
	for (size_t i = 0; i < kSize; i++)
		sData[i] = i * 7 + i / kPageSize + 1;
	ssize_t bytes = write(sFD, sData, kSize);
	if (bytes != (ssize_t)kSize)
		fail("write", bytes);
	check_file("write from the heap");

	transfer(false, 0, 0, 512, "read a few bytes onto themselves");
	transfer(false, 0, 0, kSize, "read the file onto itself");
	transfer(true, 0, 0, 512, "write a few bytes onto themselves");
	transfer(true, 0, 0, kSize, "write the file onto itself");
	transfer(false, 0, 2048, 2048, "read within a page");
	transfer(true, 0, 2048, 2048, "write within a page");
	transfer(false, 100 * kPageSize, 10 * kPageSize + 5, 20 * kPageSize,
		"read into other pages");
	transfer(true, 100 * kPageSize, 10 * kPageSize + 5, 20 * kPageSize,
		"write from other pages");

	// a buffer that ends behind what can be used
	uint8* map = map_file();
	const size_t mapped = kPages * kPageSize;
	munmap(map + 8 * kPageSize, mapped - 8 * kPageSize);
	bytes = pwrite(sFD, map, 16 * kPageSize, 0);
	if (bytes > (ssize_t)(8 * kPageSize))
		fail("write from a bad buffer", bytes);
	munmap(map, 8 * kPageSize);
	check_file("write from a bad buffer");

	pthread_t threads[4];
	for (size_t i = 0; i < 4; i++)
		pthread_create(&threads[i], NULL, &copy_thread, (void*)i);
	for (size_t i = 0; i < 4; i++)
		pthread_join(threads[i], NULL);
	if (sErrors != 0)
		fail("threads", sErrors);
	printf("ok: threads\n");

	close(sFD);
	printf("PASS\n");
	return 0;
}
