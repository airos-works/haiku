/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Unmaps a page in the middle of mappings while the system swaps, or maps a
	new one there, and checks that the pages on both sides keep their contents,
	also those that were being read from or written to swap space at that time.

	mmap_cut_swap_test [-m <MiB>] [-t <seconds>] [-d <raw device>]

	-m	how much memory to use, by default a quarter more than there is free
	-t	how long, 30 seconds by default

	-d	also trim, shrink and discard while another thread reads this disk.
		Use the disk with the swap file. The scheduler must complete swap I/O
		even when it has to wait for our address space to unwire a buffer.

	Does nothing without enough swap space.
*/

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <OS.h>


static const size_t kBlockPages = 512;
static const size_t kBlockSize = kBlockPages * B_PAGE_SIZE;
static const int64 kStallLimit = 120;

struct block {
	uint8*	base;
	uint32	generation;
	size_t	cutPage;
		// kBlockPages: none yet
	bool	mapped;
		// there is a new page
};


static uint64
page_value(size_t block, size_t page, uint32 generation)
{
	return (((uint64)(block * kBlockPages + page) << 32) | generation)
		* 0x9e3779b97f4a7c15ull;
}


static bool
fill_block(block& block, size_t index)
{
	block.base = (uint8*)mmap(NULL, kBlockSize, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (block.base == MAP_FAILED) {
		perror("FAIL mmap");
		return false;
	}
	block.generation++;
	block.cutPage = kBlockPages;
	for (size_t page = 0; page < kBlockPages; page++) {
		uint64* words = (uint64*)(block.base + page * B_PAGE_SIZE);
		words[0] = page_value(index, page, block.generation);
		words[B_PAGE_SIZE / 8 - 1] = ~words[0];
	}
	return true;
}


//!	Returns the number of pages with wrong contents.
static uint32
check_block(const block& block, size_t index)
{
	uint32 failures = 0;
	for (size_t page = 0; page < kBlockPages; page++) {
		const bool isCut = page == block.cutPage;
		if (isCut && !block.mapped)
			continue;

		const uint64* words = (const uint64*)(block.base + page * B_PAGE_SIZE);
		const uint64 value
			= isCut ? 0 : page_value(index, page, block.generation);
		const uint64 lastValue = isCut ? 0 : ~value;
		if (words[0] == value && words[B_PAGE_SIZE / 8 - 1] == lastValue)
			continue;

		if (failures++ == 0) {
			fprintf(stderr, "FAIL block %zu, unmapped page %zu: page %zu has "
				"%#llx instead of %#llx\n", index, block.cutPage, page,
				(unsigned long long)words[0], (unsigned long long)value);
		}
	}
	return failures;
}


static int32 sStopReader;
static uint32 sReads;


static int32
read_disk(void* data)
{
	int fd = open((const char*)data, O_RDONLY);
	if (fd < 0) {
		perror("FAIL open device");
		return 1;
	}

	static uint8 buffer[64 * 1024];
	while (atomic_get(&sStopReader) == 0) {
		if (read_pos(fd, 0, buffer, sizeof(buffer)) != (ssize_t)sizeof(buffer)) {
			fprintf(stderr, "FAIL reading device\n");
			close(fd);
			return 1;
		}
		sReads++;
	}
	close(fd);
	return 0;
}


int
main(int argc, char** argv)
{
	size_t size = 0;
	int seconds = 30;
	char* device = NULL;
	int option;
	while ((option = getopt(argc, argv, "m:t:d:")) != -1) {
		switch (option) {
			case 'd':
				device = optarg;
				break;
			case 'm':
				size = (size_t)strtoul(optarg, NULL, 0) << 20;
				break;
			case 't':
				seconds = atoi(optarg);
				break;
			default:
				fprintf(stderr, "usage: %s [-m <MiB>] [-t <seconds>] [-d <raw device>]\n",
					argv[0]);
				return 2;
		}
	}

	disable_debugger(1);
	setvbuf(stdout, NULL, _IOLBF, 0);

	system_info info;
	get_system_info(&info);
	const uint64 freeMemory
		= (uint64)(info.max_pages - info.used_pages) * B_PAGE_SIZE;
	const uint64 freeSwap = (uint64)info.free_swap_pages * B_PAGE_SIZE;
	if (size == 0)
		size = freeMemory + freeMemory / 4;
	printf("%zu MiB in %d seconds; free: %" B_PRIu64 " MiB, swap: %" B_PRIu64
		" MiB\n", size >> 20, seconds, freeMemory >> 20, freeSwap >> 20);
	if (freeSwap < freeMemory / 2 || size > freeMemory + freeSwap / 4 * 3) {
		printf("not enough swap space for this test, nothing done\n");
		return 0;
	}

	const size_t blockCount = size / kBlockSize;
	block* blocks = (block*)calloc(blockCount, sizeof(block));
	if (blocks == NULL || blockCount == 0)
		return 1;

	// SIGALRM ends the test when it hangs
	alarm(kStallLimit);
	for (size_t i = 0; i < blockCount; i++) {
		if (!fill_block(blocks[i], i))
			return 1;
	}

	thread_id reader = -1;
	if (device != NULL) {
		reader = spawn_thread(read_disk, "raw disk reader", B_NORMAL_PRIORITY, device);
		if (reader < B_OK || resume_thread(reader) != B_OK)
			return 1;
	}

	unsigned seed = 1;
	uint32 cuts = 0;
	uint32 checked = 0;
	uint32 failures = 0;
	const bigtime_t end = system_time() + seconds * 1000000LL;
	while (system_time() < end) {
		alarm(kStallLimit);

		const size_t index = rand_r(&seed) % blockCount;
		block& block = blocks[index];
		if (block.cutPage == kBlockPages) {
			enum { CUT_MIDDLE, REPLACE, CUT_HEAD, CUT_TAIL, SHRINK, DISCARD };
			const unsigned action = rand_r(&seed) % (device != NULL ? 6 : 2);
			block.cutPage = 1 + rand_r(&seed) % (kBlockPages / 2);
			if (action == CUT_HEAD)
				block.cutPage = 0;
			else if (action == CUT_TAIL || action == SHRINK)
				block.cutPage = kBlockPages - 1;

			block.mapped = action == REPLACE || action == DISCARD;
			uint8* address = block.base + block.cutPage * B_PAGE_SIZE;
			if (action == SHRINK) {
				if (resize_area(area_for(block.base), kBlockSize - B_PAGE_SIZE) != B_OK) {
					fprintf(stderr, "FAIL resize_area\n");
					return 1;
				}
			} else if (action == DISCARD) {
				if (madvise(address, B_PAGE_SIZE, MADV_DONTNEED) != 0) {
					perror("FAIL madvise");
					return 1;
				}
			} else if (action == REPLACE) {
				if (mmap(address, B_PAGE_SIZE, PROT_READ | PROT_WRITE,
						MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0)
						!= address) {
					perror("FAIL mmap MAP_FIXED");
					return 1;
				}
			} else if (munmap(address, B_PAGE_SIZE) != 0) {
				perror("FAIL munmap");
				return 1;
			}
			cuts++;
			continue;
		}

		failures += check_block(block, index);
		checked++;
		munmap(block.base, kBlockSize);
		if (!fill_block(block, index))
			return 1;
	}

	for (size_t i = 0; i < blockCount; i++) {
		alarm(kStallLimit);
		failures += check_block(blocks[i], i);
		checked++;
	}

	if (device != NULL) {
		atomic_set(&sStopReader, 1);
		status_t result;
		if (wait_for_thread(reader, &result) != B_OK || result != B_OK || sReads == 0)
			return 1;
		printf("%" B_PRIu32 " raw device reads\n", sReads);
	}

	printf("%" B_PRIu32 " pages cut out, %" B_PRIu32 " blocks checked, %"
		B_PRIu32 " pages with wrong contents\n", cuts, checked, failures);
	if (failures != 0)
		return 1;
	printf("ok\n");
	return 0;
}
