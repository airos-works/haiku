/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Page tables that are not needed anymore must be freed while the program
	runs, not only when it ends (airos-works/haiku#663), and never while someone
	still uses them.

	1. A process maps files of many different sizes, reads them, and unmaps
	   them. Reports how much memory comes back only when it ends. That was a
	   page table for nearly every mapping.
	2. The same, but with many mappings at a time, which spreads them over the
	   whole address space.
	3. Threads on all CPUs do at the same time, in one process, what empties
	   page tables and fills them again: map, touch and unmap memory and files
	   anywhere, replace memory in ranges they share page tables in, and write
	   to memory that another thread throws away. Other threads fork(), and the
	   children do some of it, too. All contents are checked: whoever reads
	   through a page table that is used for something else sees other data, or
	   damages someone else's.

	Usage: page_tables_test [mappings [seconds [threads]]]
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


static const size_t kFilePages = 64;
static const size_t kMaxMappedPages = 25;
	// 100 KB
static const int kHeldMappings = 512;

static const size_t kTableRange = 2 * 1024 * 1024;
	// what one page table maps
static const int kRanges = 96;
	// more than the empty page tables the kernel keeps
static const int kSlotsPerRange = 4;
static const size_t kSlotSize = kTableRange / kSlotsPerRange;

static const int64 kMaxLeftPages = 1024;

static int sFile = -1;
static bigtime_t sEnd;
static int32 sFailures = 0;
static int32 sRounds = 0;
static int32 sForks = 0;
static int32 sFailedForks = 0;

static uint8* sSlots;
static int32 sSlotUsed[kRanges * kSlotsPerRange];
static uint8* sDiscarded;


#define FAIL(format, args...) \
	do { \
		if (atomic_add(&sFailures, 1) < 20) \
			printf("FAILED: line %d: " format "\n", __LINE__, args); \
		fflush(stdout); \
	} while (false)


static uint32
next_random(uint32& state)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}


static uint32
file_value(size_t page)
{
	return 0x5a000000 | (uint32)page;
}


static uint32*
word(void* base, size_t page)
{
	return (uint32*)((uint8*)base + page * B_PAGE_SIZE + 16);
}


static int64
used_pages()
{
	system_info info;
	get_system_info(&info);
	return info.used_pages;
}


static void*
map_file(uint32& random, size_t& _pages, size_t& _offset)
{
	_pages = 1 + next_random(random) % kMaxMappedPages;
	_offset = next_random(random) % (kFilePages - _pages);
	void* address = mmap(NULL, _pages * B_PAGE_SIZE, PROT_READ,
		(next_random(random) & 1) != 0 ? MAP_PRIVATE : MAP_SHARED, sFile,
		_offset * B_PAGE_SIZE);
	if (address == MAP_FAILED) {
		FAIL("mmap: %s", strerror(errno));
		return NULL;
	}

	return address;
}


static void
check_file(void* address, size_t pages, size_t offset)
{
	for (size_t i = 0; i < pages; i++) {
		uint32 value = *(volatile uint32*)word(address, i);
		if (value != file_value(offset + i)) {
			FAIL("file page %zu at %p is %#" B_PRIx32, offset + i,
				word(address, i), value);
			return;
		}
	}
}


// #pragma mark - memory


/*!	Maps, reads and unmaps \a count files, with \a held of them mapped at a
	time.
*/
static void
map_many(uint32& random, int count, int held)
{
	struct Mapping {
		void*	address;
		size_t	pages;
	};
	Mapping* mappings = (Mapping*)calloc(held, sizeof(Mapping));

	for (int i = 0; i < count + held; i++) {
		Mapping& mapping = mappings[i % held];
		if (mapping.address != NULL
			&& munmap(mapping.address, mapping.pages * B_PAGE_SIZE) != 0) {
			FAIL("munmap: %s", strerror(errno));
		}
		mapping.address = NULL;
		if (i >= count)
			continue;

		size_t offset;
		mapping.address = map_file(random, mapping.pages, offset);
		if (mapping.address == NULL)
			break;
		check_file(mapping.address, mapping.pages, offset);
	}

	free(mappings);
}


static void
test_memory(int count, int held)
{
	fflush(stdout);
	pid_t child = fork();
	if (child == 0) {
		alarm(600);

		// so that everything that is only needed once is there
		uint32 random = 12345;
		map_many(random, 200, 100);

		// What is counted is the memory all of the system uses, and that may
		// grow for other reasons once, but not each time.
		bool bad = true;
		for (int i = 0; i < 3 && bad; i++) {
			const int64 before = used_pages();
			const bigtime_t start = system_time();
			map_many(random, count, held);
			const bigtime_t time = system_time() - start;
			const int64 more = used_pages() - before;

			bad = more > kMaxLeftPages;
			printf("%d mappings of up to 100 KB, %d at a time: %.1f us each, %"
				B_PRId64 " pages (%.1f MB) more in use afterwards%s\n", count,
				held, (double)time / count, more,
				more * (B_PAGE_SIZE / 1048576.0), bad ? ": TOO MANY" : "");
			fflush(stdout);
		}
		_exit(bad || sFailures != 0);
	}

	int status = -1;
	if (child < 0 || waitpid(child, &status, 0) != child || status != 0)
		FAIL("the mapping process ended with status %#x", status);
}


// #pragma mark - at the same time


/*!	Maps memory or a file anywhere. */
static void
use_anywhere(uint32& random)
{
	if ((next_random(random) & 1) != 0) {
		size_t pages, offset;
		void* address = map_file(random, pages, offset);
		if (address == NULL)
			return;
		check_file(address, pages, offset);
		munmap(address, pages * B_PAGE_SIZE);
		return;
	}

	size_t pages = 1 + next_random(random) % 40;
	if (next_random(random) % 32 == 0)
		pages = 600;
	void* address = mmap(NULL, pages * B_PAGE_SIZE, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (address == MAP_FAILED) {
		FAIL("mmap: %s", strerror(errno));
		return;
	}

	// Sometimes only a part is used, and the protection of all of it changed:
	// that also concerns the entries without a page.
	const uint32 value = next_random(random);
	const bool protect = next_random(random) % 4 == 0;
	const size_t used = protect ? 1 + pages / 2 : pages;
	for (size_t i = 0; i < used; i++) {
		if (*word(address, i) != 0)
			FAIL("new memory at %p is not empty", word(address, i));
		*word(address, i) = value + i;
	}
	if (protect && mprotect(address, pages * B_PAGE_SIZE, PROT_READ) != 0)
		FAIL("mprotect: %s", strerror(errno));
	for (size_t i = 0; i < used; i++) {
		if (*word(address, i) != value + i)
			FAIL("wrong contents at %p", word(address, i));
	}
	munmap(address, pages * B_PAGE_SIZE);
}


/*!	Replaces the memory of a slot. Other threads do the same with the other
	slots that share the page table.
*/
static void
use_slot(uint32& random)
{
	const int slot = next_random(random) % (kRanges * kSlotsPerRange);
	if (atomic_test_and_set(&sSlotUsed[slot], 1, 0) != 0)
		return;

	uint8* address = sSlots + slot * kSlotSize;
	const size_t pages = 1 + next_random(random) % 8;
	const size_t first = next_random(random) % (kSlotSize / B_PAGE_SIZE - pages);
	uint8* start = address + first * B_PAGE_SIZE;

	if (mmap(start, pages * B_PAGE_SIZE, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != start) {
		FAIL("mmap(MAP_FIXED): %s", strerror(errno));
	} else {
		const uint32 value = next_random(random);
		for (size_t i = 0; i < pages; i++) {
			if (*word(start, i) != 0)
				FAIL("new memory at %p is not empty", word(start, i));
			*word(start, i) = value + i;
		}
		for (size_t i = 0; i < pages; i++) {
			if (*word(start, i) != value + i)
				FAIL("wrong contents at %p", word(start, i));
		}
	}

	// keep the range, without memory
	if (mmap(address, kSlotSize, PROT_NONE,
			MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != address) {
		FAIL("mmap(PROT_NONE): %s", strerror(errno));
	}

	atomic_set(&sSlotUsed[slot], 0);
}


static status_t
mapper_thread(void* data)
{
	uint32 random = 7919 * (uint32)(addr_t)data + 1;
	while (system_time() < sEnd) {
		if (next_random(random) % 3 == 0)
			use_anywhere(random);
		else
			use_slot(random);
		atomic_add(&sRounds, 1);
	}
	return B_OK;
}


/*!	Writes to the memory discard_thread() throws away. Its faults, also those
	that only set the accessed and dirty flags of an entry, meet page tables
	that are being emptied and freed.
*/
static status_t
writer_thread(void* data)
{
	const uint32 number = (uint32)(addr_t)data;
	uint32 random = 104729 * number + 1;
	while (system_time() < sEnd) {
		for (int i = 0; i < 1000; i++) {
			volatile uint32* address = word(sDiscarded
				+ next_random(random) % kRanges * kTableRange, 0) + number;
			uint32 value = *address;
			if (value != 0 && value != number + 1)
				FAIL("%#" B_PRIx32 " at %p", value, address);
			*address = number + 1;
		}
	}
	return B_OK;
}


static status_t
discard_thread(void*)
{
	while (system_time() < sEnd) {
		for (int i = 0; i < kRanges; i++) {
			if (madvise(sDiscarded + i * kTableRange, B_PAGE_SIZE,
					MADV_DONTNEED) != 0) {
				FAIL("madvise: %s", strerror(errno));
				return B_ERROR;
			}
		}
	}
	return B_OK;
}


static status_t
fork_thread(void*)
{
	while (system_time() < sEnd) {
		pid_t child = fork();
		if (child == 0) {
			alarm(60);
			sFailures = 0;
			memset(sSlotUsed, 0, sizeof(sSlotUsed));
			uint32 random = (uint32)getpid() * 31 + 1;
			for (int i = 0; i < 60; i++) {
				if ((i & 1) != 0)
					use_anywhere(random);
				else
					use_slot(random);
			}
			_exit(sFailures != 0);
		}
		if (child < 0) {
			// fork() can fail when other threads unmap and map memory while it
			// copies the areas. That is not what this is about.
			sFailedForks++;
			continue;
		}
		int status = -1;
		if (waitpid(child, &status, 0) != child || status != 0)
			FAIL("the forked process ended with status %#x", status);
		else
			sForks++;
	}
	return B_OK;
}


static void
test_threads(int seconds, int count)
{
	sSlots = (uint8*)mmap(NULL, (kRanges + 1) * kTableRange, PROT_NONE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	sDiscarded = (uint8*)mmap(NULL, (kRanges + 1) * kTableRange,
		PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1,
		0);
	if (sSlots == MAP_FAILED || sDiscarded == MAP_FAILED) {
		FAIL("mmap: %s", strerror(errno));
		return;
	}
	sSlots = (uint8*)(((addr_t)sSlots + kTableRange - 1)
		& ~(addr_t)(kTableRange - 1));
	sDiscarded = (uint8*)(((addr_t)sDiscarded + kTableRange - 1)
		& ~(addr_t)(kTableRange - 1));

	sEnd = system_time() + seconds * 1000000LL;

	thread_id threads[128];
	int started = 0;
	for (int i = 0; i < count && i < 60; i++) {
		threads[started++] = spawn_thread(&mapper_thread, "mapper",
			B_NORMAL_PRIORITY, (void*)(addr_t)(i + 1));
	}
	for (int i = 0; i < 2 + count / 4 && i < 60; i++) {
		threads[started++] = spawn_thread(&writer_thread, "writer",
			B_NORMAL_PRIORITY, (void*)(addr_t)i);
	}
	threads[started++] = spawn_thread(&discard_thread, "discarder",
		B_NORMAL_PRIORITY, NULL);
	threads[started++] = spawn_thread(&fork_thread, "forker",
		B_NORMAL_PRIORITY, NULL);

	for (int i = 0; i < started; i++)
		resume_thread(threads[i]);
	for (int i = 0; i < started; i++) {
		status_t result;
		wait_for_thread(threads[i], &result);
	}

	printf("%d threads for %d s: %" B_PRId32 " mappings, %" B_PRId32
		" processes, fork() failed %" B_PRId32 " times\n", started, seconds,
		sRounds, sForks, sFailedForks);
}


int
main(int argc, char** argv)
{
	const int mappings = argc > 1 ? atoi(argv[1]) : 40000;
	const int seconds = argc > 2 ? atoi(argv[2]) : 20;
	system_info info;
	get_system_info(&info);
	const int threads = argc > 3 ? atoi(argv[3]) : info.cpu_count;

	// a deadline
	alarm(1200 + seconds);

	char path[] = "/tmp/page_tables_test-XXXXXX";
	sFile = mkstemp(path);
	if (sFile < 0) {
		printf("FAILED: no file: %s\n", strerror(errno));
		return 1;
	}
	unlink(path);
	for (size_t i = 0; i < kFilePages; i++) {
		uint32 page[B_PAGE_SIZE / sizeof(uint32)] = {};
		page[4] = file_value(i);
		if (write(sFile, page, sizeof(page)) != (ssize_t)sizeof(page)) {
			printf("FAILED: writing the file: %s\n", strerror(errno));
			return 1;
		}
	}

	if (mappings > 0) {
		test_memory(mappings, 1);
		test_memory(mappings, kHeldMappings);
	}
	if (seconds > 0)
		test_threads(seconds, threads);

	printf("page_tables_test: %s\n", sFailures == 0 ? "PASSED" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
