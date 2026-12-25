/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Many programs use the pages of the same file at the same time, as when
	they all start with the same libraries, and make and delete areas all the
	time. Checks
	- that what a program writes to its private mapping of a file is seen by
	  nobody else, neither in the file nor in another private mapping, and that
	  the rest of the written page is what the file has,
	- small read()s, also into a buffer that is a mapping of the very page that
	  is read,
	- that areas are found by ID and by name as long as they exist, and not
	  any longer.
	Usage: shared_file_pages_test [seconds [processes [directory]]]
*/

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const size_t kPages = 256;
static const size_t kSize = kPages * B_PAGE_SIZE;

static char sFile[B_PATH_NAME_LENGTH];

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, \
				#condition, strerror(errno)); \
			_exit(1); \
		} \
	} while (false)


static uint32
expected(size_t offset)
{
	return (uint32)(offset / sizeof(uint32)) * 2654435761u;
}


static void
check_page(const uint8* page, size_t pageIndex, size_t changedAt)
{
	const uint32* values = (const uint32*)page;
	for (size_t i = 0; i < B_PAGE_SIZE / sizeof(uint32); i++) {
		if (i * sizeof(uint32) == changedAt)
			continue;
		CHECK(values[i] == expected(pageIndex * B_PAGE_SIZE
			+ i * sizeof(uint32)));
	}
}


static void
check_private_mapping(int fd, uint32 self, uint32 round)
{
	uint8* address = (uint8*)mmap(NULL, kSize, PROT_READ | PROT_WRITE,
		MAP_PRIVATE, fd, 0);
	CHECK(address != MAP_FAILED);

	// write a value of our own somewhere in each page (all processes take the
	// pages in the same order), and only then look at them
	const size_t position = (self * 64 + round * 4) % B_PAGE_SIZE;
	const uint32 value = 0x80000000 | (self << 16) | (round & 0xffff);
	for (size_t i = 0; i < kPages; i++)
		*(uint32*)(address + i * B_PAGE_SIZE + position) = value;
	for (size_t i = 0; i < kPages; i++) {
		const uint8* page = address + i * B_PAGE_SIZE;
		CHECK(*(const uint32*)(page + position) == value);
		check_page(page, i, position);
	}

	CHECK(munmap(address, kSize) == 0);
}


static void
check_small_reads(int fd, uint32 self, uint32 round)
{
	static const size_t kSizes[] = { 4, 64, 504, 764, 768, 772, 1024, 4096 };

	uint32 buffer[B_PAGE_SIZE / sizeof(uint32)];
	for (size_t i = 0; i < 64; i++) {
		const size_t bytes = kSizes[(i + self) % B_COUNT_OF(kSizes)];
		const size_t offset
			= (((i * 7919 + round * 31) * 4 + self * 4000) % (kSize - bytes))
				& ~(size_t)3;
		memset(buffer, 0, sizeof(buffer));
		CHECK(pread(fd, buffer, bytes, offset) == (ssize_t)bytes);
		for (size_t k = 0; k < bytes / sizeof(uint32); k++)
			CHECK(buffer[k] == expected(offset + k * sizeof(uint32)));
	}

	// at the end of the file
	CHECK(pread(fd, buffer, 512, kSize - 100) == 100);
	CHECK(pread(fd, buffer, 512, kSize) == 0);

	// a buffer that can't be written to
	CHECK(pread(fd, (void*)check_small_reads, 64, 0) < 0);
}


/*!	Reads a page of a file into a mapping of the same page, which isn't there
	yet.
*/
static void
check_read_into_own_mapping(uint32 self)
{
	char path[B_PATH_NAME_LENGTH + 16];
	snprintf(path, sizeof(path), "%s.%" B_PRIu32, sFile, self);
	int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0600);
	CHECK(fd >= 0);
	uint8 page[B_PAGE_SIZE];
	for (size_t i = 0; i < sizeof(page); i++)
		page[i] = i / 600;
	CHECK(write(fd, page, sizeof(page)) == (ssize_t)sizeof(page));

	uint8* address = (uint8*)mmap(NULL, B_PAGE_SIZE, PROT_READ | PROT_WRITE,
		MAP_SHARED, fd, 0);
	CHECK(address != MAP_FAILED);
	CHECK(pread(fd, address + 1200, 600, 0) == 600);
	for (size_t i = 0; i < 600; i++)
		CHECK(address[1200 + i] == 0);
	CHECK(munmap(address, B_PAGE_SIZE) == 0);

	CHECK(close(fd) == 0 && unlink(path) == 0);
}


static void
check_areas(uint32 self, uint32 round)
{
	area_id areas[40];
	char name[B_OS_NAME_LENGTH];
	for (size_t i = 0; i < B_COUNT_OF(areas); i++) {
		snprintf(name, sizeof(name), "sfpt %" B_PRId32 " %" B_PRIu32 " %zu",
			getpid(), round, i);
		void* address;
		areas[i] = create_area(name, &address, B_ANY_ADDRESS, B_PAGE_SIZE,
			B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
		CHECK(areas[i] >= 0);
		CHECK(area_for(address) == areas[i]);
	}

	CHECK(find_area(name) == areas[B_COUNT_OF(areas) - 1]);

	for (size_t i = 0; i < B_COUNT_OF(areas); i++) {
		snprintf(name, sizeof(name), "sfpt %" B_PRId32 " %" B_PRIu32 " %zu",
			getpid(), round, i);
		area_info info;
		CHECK(get_area_info(areas[i], &info) == B_OK);
		CHECK(info.area == areas[i] && info.team == getpid()
			&& strcmp(info.name, name) == 0);
		CHECK(delete_area(areas[i]) == B_OK);
		CHECK(get_area_info(areas[i], &info) != B_OK);
	}

	CHECK(find_area(name) == B_NAME_NOT_FOUND);
}


static void
run_process(uint32 self, bigtime_t end)
{
	uint32 round = 0;
	do {
		// (opened anew each time, so that the file isn't always in use)
		int fd = open(sFile, O_RDONLY);
		CHECK(fd >= 0);
		check_private_mapping(fd, self, round);
		check_small_reads(fd, self, round);
		CHECK(close(fd) == 0);
		check_read_into_own_mapping(self);
		check_areas(self, round);
		round++;
	} while (system_time() < end);

	printf("process %2" B_PRIu32 ": %" B_PRIu32 " rounds\n", self, round);
}


int
main(int argc, char** argv)
{
	disable_debugger(1);

	const int seconds = argc > 1 ? atoi(argv[1]) : 10;
	const int processes = argc > 2 ? atoi(argv[2]) : 8;
	snprintf(sFile, sizeof(sFile), "%s/shared_file_pages_test-%d",
		argc > 3 ? argv[3] : "/tmp", (int)getpid());

	uint32* data = (uint32*)malloc(kSize);
	if (data == NULL)
		return 1;
	for (size_t i = 0; i < kSize / sizeof(uint32); i++)
		data[i] = expected(i * sizeof(uint32));
	int fd = open(sFile, O_CREAT | O_TRUNC | O_RDWR, 0600);
	if (fd < 0 || write(fd, data, kSize) != (ssize_t)kSize) {
		fprintf(stderr, "FAIL writing %s: %s\n", sFile, strerror(errno));
		return 1;
	}

	const bigtime_t end = system_time() + seconds * 1000000LL;
	int failures = 0;
	pid_t children[64];
	int count = 0;
	fflush(stdout);
	for (; count < processes && count < (int)B_COUNT_OF(children); count++) {
		children[count] = fork();
		if (children[count] == 0) {
			run_process(count, end);
			fflush(stdout);
			_exit(0);
		}
		if (children[count] < 0) {
			fprintf(stderr, "FAIL fork: %s\n", strerror(errno));
			failures++;
			break;
		}
	}

	// a process that hangs is a failure, too
	for (int running = count; running > 0;) {
		int status;
		pid_t child = waitpid(-1, &status, WNOHANG);
		if (child > 0) {
			running--;
			if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
				failures++;
			for (int i = 0; i < count; i++) {
				if (children[i] == child)
					children[i] = -1;
			}
		} else if (system_time() > end + 120 * 1000000LL) {
			fprintf(stderr, "FAIL %d processes don't end\n", running);
			for (int i = 0; i < count; i++) {
				if (children[i] > 0)
					kill(children[i], SIGKILL);
			}
			return 1;
		} else
			snooze(50000);
	}

	// nothing of all this may have reached the file
	uint32* now = (uint32*)malloc(kSize);
	if (now == NULL || pread(fd, now, kSize, 0) != (ssize_t)kSize
		|| memcmp(data, now, kSize) != 0) {
		fprintf(stderr, "FAIL the file has changed\n");
		failures++;
	}
	close(fd);
	unlink(sFile);

	printf("%s\n", failures == 0 ? "ok" : "FAILED");
	return failures == 0 ? 0 : 1;
}
