/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	libroot's allocator gives freed memory back to the system (#252).

	The page allocator returns the pages of its free chunks with MADV_FREE,
	and the heap pools keep fewer free pages. What a team frees has to leave
	the heap's resident size, and memory handed out again still has to be
	right: calloc() returns zeros, realloc() keeps the content, and after a
	fork() the parent's and the child's heaps stay apart (MADV_FREE in one of
	them drops only its own pages: the other one's copies, which the first one
	would see again below, must not leak into a calloc()).

	For each block size range, a fresh team allocates kAllocateSize, fills it,
	frees it and checks that at most kMaxKeptPercentage of it stayed resident
	in the heap areas. Before the change 96 % of the 4 to 128 KiB blocks and
	60 % of the 132 KiB to 2 MiB blocks stayed (pool caches of 64 regions per
	size, free page allocator chunks never given back); after it, 16 and 9 %.
*/

#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>
#include <image.h>


static const size_t kAllocateSize = 32 * 1024 * 1024;
static const size_t kMaxKeptPercentage = 30;

struct SizeRange {
	const char*	name;
	size_t		minimum;
	size_t		maximum;
};

static const SizeRange kRanges[] = {
	{ "small (16 B to 1 KiB)", 16, 1024 },
	{ "pages (4 to 128 KiB)", 4096, 128 * 1024 },
	{ "big (132 KiB to 2 MiB)", 132 * 1024, 2 * 1024 * 1024 },
};

static int sFailures = 0;

extern char** environ;


static size_t
heap_resident()
{
	size_t resident = 0;
	ssize_t cookie = 0;
	area_info info;
	while (get_next_area_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
		if (strcmp(info.name, "heap area") == 0
			|| strcmp(info.name, "heap large allocation") == 0)
			resident += info.ram_size;
	}
	return resident;
}


static size_t
random_size(const SizeRange& range, unsigned* seed)
{
	return range.minimum + rand_r(seed) % (range.maximum - range.minimum + 1);
}


static void
fill(unsigned char* block, size_t size, unsigned char value)
{
	memset(block, value, size);
}


static bool
check(const unsigned char* block, size_t size, unsigned char value)
{
	for (size_t i = 0; i < size; i++) {
		if (block[i] != value)
			return false;
	}
	return true;
}


struct Blocks {
	unsigned char**	blocks;
	size_t*			sizes;
	size_t			count;
};


static Blocks
allocate(const SizeRange& range, size_t total, unsigned char value,
	bool zeroed)
{
	Blocks result;
	size_t capacity = total / ((range.minimum + range.maximum) / 2) * 2 + 16;
	result.blocks = (unsigned char**)malloc(capacity * sizeof(void*));
	result.sizes = (size_t*)malloc(capacity * sizeof(size_t));
	result.count = 0;
	unsigned seed = 252;
	size_t allocated = 0;
	while (allocated < total && result.count < capacity) {
		size_t size = random_size(range, &seed);
		unsigned char* block = (unsigned char*)(zeroed
			? calloc(1, size) : malloc(size));
		if (block == NULL) {
			printf("FAIL: %s: allocating %zu bytes failed\n", range.name,
				size);
			sFailures++;
			break;
		}
		if (zeroed && !check(block, size, 0)) {
			printf("FAIL: %s: calloc(%zu) returned memory that isn't "
				"zeroed\n", range.name, size);
			sFailures++;
		}
		fill(block, size, value);
		result.blocks[result.count] = block;
		result.sizes[result.count] = size;
		result.count++;
		allocated += size;
	}
	return result;
}


static void
release(Blocks& blocks)
{
	// every other one first, as a real program frees
	for (size_t i = 0; i < blocks.count; i += 2)
		free(blocks.blocks[i]);
	for (size_t i = 1; i < blocks.count; i += 2)
		free(blocks.blocks[i]);
	free(blocks.blocks);
	free(blocks.sizes);
}


static bool
check_all(const Blocks& blocks, unsigned char value)
{
	for (size_t i = 0; i < blocks.count; i++) {
		if (!check(blocks.blocks[i], blocks.sizes[i], value))
			return false;
	}
	return true;
}


static void
test_return(const SizeRange& range)
{
	size_t before = heap_resident();
	Blocks blocks = allocate(range, kAllocateSize, 0x5a, false);
	size_t full = heap_resident();
	release(blocks);
	size_t after = heap_resident();

	size_t kept = after > before ? after - before : 0;
	bool ok = kept * 100 <= kAllocateSize * kMaxKeptPercentage;
	printf("%s: %s: heap resident %zu KiB, %zu KiB with %zu MiB allocated, "
		"%zu KiB after freeing it (%zu %% kept, at most %zu %% allowed)\n",
		ok ? "PASS" : "FAIL", range.name, before / 1024, full / 1024,
		kAllocateSize / 1024 / 1024, after / 1024,
		kept * 100 / kAllocateSize, kMaxKeptPercentage);
	if (!ok)
		sFailures++;
}


static void
test_reuse(const SizeRange& range)
{
	// what was freed and given back comes again zeroed, or with the
	// content realloc() moved
	Blocks blocks = allocate(range, kAllocateSize / 2, 0x11, false);
	release(blocks);
	blocks = allocate(range, kAllocateSize / 2, 0x22, true);

	unsigned seed = 7;
	for (size_t i = 0; i < blocks.count; i++) {
		size_t size = random_size(range, &seed);
		unsigned char* block = (unsigned char*)realloc(blocks.blocks[i],
			size);
		if (block == NULL) {
			printf("FAIL: %s: realloc(%zu) failed\n", range.name, size);
			sFailures++;
			continue;
		}
		size_t kept = size < blocks.sizes[i] ? size : blocks.sizes[i];
		if (!check(block, kept, 0x22)) {
			printf("FAIL: %s: realloc() from %zu to %zu bytes lost the "
				"content\n", range.name, blocks.sizes[i], size);
			sFailures++;
		}
		fill(block, size, 0x22);
		blocks.blocks[i] = block;
		blocks.sizes[i] = size;
	}
	if (!check_all(blocks, 0x22)) {
		printf("FAIL: %s: a block changed after the others were "
			"reallocated\n", range.name);
		sFailures++;
	}
	release(blocks);
	printf("PASS: %s: calloc() and realloc() of memory given back\n",
		range.name);
}


static void
test_fork(const SizeRange& range)
{
	// Both sides free what they had before the fork and calloc() it again;
	// each must see only zeros and its own data, never the other one's.
	Blocks blocks = allocate(range, kAllocateSize / 2, 0x33, false);

	int toChild[2];
	if (pipe(toChild) != 0) {
		printf("FAIL: pipe(): %s\n", strerror(errno));
		sFailures++;
		return;
	}

	pid_t child = fork();
	if (child < 0) {
		printf("FAIL: fork(): %s\n", strerror(errno));
		sFailures++;
		return;
	}

	if (child == 0) {
		sFailures = 0;
		char go;
		// wait until the parent has freed and reallocated its copy
		if (read(toChild[0], &go, 1) != 1)
			_exit(2);
		if (!check_all(blocks, 0x33)) {
			printf("FAIL: %s: the child's blocks changed while the parent "
				"freed its copies\n", range.name);
			_exit(1);
		}
		release(blocks);
		Blocks again = allocate(range, kAllocateSize / 2, 0x55, true);
		// allocate() checked that calloc() returned zeros
		release(again);
		_exit(sFailures == 0 ? 0 : 1);
	}

	release(blocks);
	Blocks again = allocate(range, kAllocateSize / 2, 0x44, true);
	write(toChild[1], "g", 1);

	int status = 0;
	bigtime_t deadline = system_time() + 30000000;
	while (waitpid(child, &status, WNOHANG) != child) {
		if (system_time() > deadline) {
			printf("FAIL: %s: the child didn't end\n", range.name);
			kill(child, SIGKILL);
			waitpid(child, &status, 0);
			sFailures++;
			break;
		}
		snooze(10000);
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: %s: the child failed (status %#x)\n", range.name,
			status);
		sFailures++;
	}
	if (!check_all(again, 0x44)) {
		printf("FAIL: %s: the parent's blocks changed while the child "
			"freed and reallocated its copies\n", range.name);
		sFailures++;
	}
	release(again);
	close(toChild[0]);
	close(toChild[1]);
	printf("PASS: %s: memory given back around a fork()\n", range.name);
}


static void
spawn_test_return(size_t range)
{
	// in a team of its own, so that the other tests' memory doesn't count;
	// argv[0] may not be a path
	const char* self = NULL;
	image_info image;
	int32 cookie = 0;
	while (get_next_image_info(B_CURRENT_TEAM, &cookie, &image) == B_OK) {
		if (image.type == B_APP_IMAGE) {
			self = image.name;
			break;
		}
	}
	if (self == NULL) {
		printf("FAIL: %s: can't find the test's own file\n",
			kRanges[range].name);
		sFailures++;
		return;
	}

	char rangeArgument[16];
	snprintf(rangeArgument, sizeof(rangeArgument), "%zu", range);
	char* const arguments[] = { (char*)self, (char*)"return", rangeArgument,
		NULL };
	pid_t child;
	int status;
	if (posix_spawn(&child, self, NULL, NULL, arguments, environ) != 0
		|| waitpid(child, &status, 0) != child) {
		printf("FAIL: %s: can't run %s\n", kRanges[range].name, self);
		sFailures++;
	} else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		sFailures++;
}


int
main(int argc, char** argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	const size_t rangeCount = sizeof(kRanges) / sizeof(kRanges[0]);
	if (argc == 3 && strcmp(argv[1], "return") == 0) {
		size_t range = strtoul(argv[2], NULL, 10);
		if (range >= rangeCount)
			return 1;
		test_return(kRanges[range]);
		return sFailures == 0 ? 0 : 1;
	}

	for (size_t i = 0; i < rangeCount; i++) {
		spawn_test_return(i);
		test_reuse(kRanges[i]);
		test_fork(kRanges[i]);
	}

	if (sFailures == 0)
		printf("PASS: all\n");
	return sFailures == 0 ? 0 : 1;
}
