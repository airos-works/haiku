/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Page faults in anonymous memory resolve a window of pages at once. Checks
	how many faults it takes
	- to write memory again after a fork(), once the child has ended,
	- to grow memory in a team that has fork()ed,
	- to fill mappings that asked for large pages, wherever they are placed,
	and that parent and child don't see each other's writes: a page of a cache
	they share must never become writable for being next to a page that is
	written.
	The numbers are only checked with plenty of free memory: the kernel does one
	page at a time otherwise.
*/

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const size_t kSize = 32 * 1024 * 1024;
static const size_t kPages = kSize / B_PAGE_SIZE;

static int sFailures = 0;
static bool sCheckCounts = true;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, \
				#condition); \
			sFailures++; \
		} \
	} while (false)


static uint32
page_faults()
{
	// of the whole system: other teams add a few
	system_info info;
	get_system_info(&info);
	return info.page_faults;
}


static void
report(const char* what, uint32 faults, size_t pages, uint32 limit)
{
	const bool good = faults <= limit;
	printf("%-45s %6" B_PRIu32 " faults for %zu pages%s\n", what, faults, pages,
		good ? "" : sCheckCounts ? ": TOO MANY" : ", unchecked");
	if (!good && sCheckCounts)
		sFailures++;
}


static uint8*
map_memory(size_t size, int flags = 0)
{
	void* address = mmap(NULL, size, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS | flags, -1, 0);
	if (address == MAP_FAILED) {
		fprintf(stderr, "FAIL mmap: %s\n", strerror(errno));
		exit(1);
	}
	return (uint8*)address;
}


static void
write_pages(uint8* base, size_t pages, size_t step, uint8 value)
{
	for (size_t i = 0; i < pages; i += step)
		base[i * B_PAGE_SIZE + i % B_PAGE_SIZE] = value;
}


//!	Whether each page has \a stepValue, if it is one of each \a step, or \a value.
static bool
check_pages(const uint8* base, size_t pages, size_t step, uint8 stepValue,
	uint8 value)
{
	for (size_t i = 0; i < pages; i++) {
		if (base[i * B_PAGE_SIZE + i % B_PAGE_SIZE]
				!= (i % step == 0 ? stepValue : value)) {
			fprintf(stderr, "page %zu: found %u\n", i,
				base[i * B_PAGE_SIZE + i % B_PAGE_SIZE]);
			return false;
		}
	}
	return true;
}


static bool
wait_for(pid_t child)
{
	int status;
	return waitpid(child, &status, 0) == child && WIFEXITED(status)
		&& WEXITSTATUS(status) == 0;
}


static void
test_after_fork()
{
	uint8* base = map_memory(kSize);
	write_pages(base, kPages, 1, 1);

	pid_t child = fork();
	if (child == 0) {
		uint32 faults = page_faults();
		bool good = check_pages(base, kPages, 1, 1, 1);
		report("child reads after a fork()", page_faults() - faults, kPages,
			kPages / 4);
		_exit(good && sFailures == 0 ? 0 : 1);
	}
	CHECK(wait_for(child));

	uint32 faults = page_faults();
	write_pages(base, kPages, 1, 2);
	report("parent writes after its child has ended", page_faults() - faults,
		kPages, kPages / 4);
	CHECK(check_pages(base, kPages, 1, 2, 2));

	// new memory, in an area that has a source cache since the fork()
	uint8* fresh = map_memory(kSize);
	fresh[0] = 1;
	child = fork();
	if (child == 0) {
		faults = page_faults();
		write_pages(fresh, kPages, 1, 3);
		report("child fills memory after a fork()", page_faults() - faults,
			kPages, kPages / 4);
		_exit(check_pages(fresh, kPages, 1, 3, 3) && sFailures == 0 ? 0 : 1);
	}
	CHECK(wait_for(child));
	CHECK(check_pages(fresh, kPages, kPages, 1, 0));

	munmap(fresh, kSize);
	munmap(base, kSize);
}


static void
test_isolation()
{
	uint8* base = map_memory(kSize);
	write_pages(base, kPages, 1, 1);

	int toChild[2];
	int toParent[2];
	if (pipe(toChild) != 0 || pipe(toParent) != 0) {
		CHECK(!"pipe()");
		return;
	}

	pid_t child = fork();
	if (child == 0) {
		char byte;
		// each its own pages; both also read all, before and after
		bool good = check_pages(base, kPages, 1, 1, 1);
		write_pages(base, kPages, 5, 3);
		good &= write(toParent[1], "x", 1) == 1;
		good &= read(toChild[0], &byte, 1) == 1;
		good &= check_pages(base, kPages, 5, 3, 1);
		write_pages(base, kPages, 1, 4);
		good &= write(toParent[1], "x", 1) == 1;
		good &= read(toChild[0], &byte, 1) == 1;
		good &= check_pages(base, kPages, 1, 4, 4);
		_exit(good ? 0 : 1);
	}

	char byte;
	write_pages(base, kPages, 7, 2);
	CHECK(read(toParent[0], &byte, 1) == 1);
	CHECK(check_pages(base, kPages, 7, 2, 1));
	CHECK(write(toChild[1], "x", 1) == 1);
	CHECK(read(toParent[0], &byte, 1) == 1);
	CHECK(check_pages(base, kPages, 7, 2, 1));
	write_pages(base, kPages, 1, 5);
	CHECK(write(toChild[1], "x", 1) == 1);
	CHECK(wait_for(child));
	CHECK(check_pages(base, kPages, 1, 5, 5));

	for (int i = 0; i < 2; i++) {
		close(toChild[i]);
		close(toParent[i]);
	}
	munmap(base, kSize);
}


//!	A page made read-only on its own must stay that way.
static void
test_protection()
{
	uint8* base = map_memory(kSize);
	write_pages(base, kPages, 1, 1);
	CHECK(mprotect(base + 5 * B_PAGE_SIZE, B_PAGE_SIZE, PROT_READ) == 0);

	pid_t child = fork();
	if (child == 0)
		_exit(0);
	CHECK(wait_for(child));
	base[4 * B_PAGE_SIZE] = 2;

	child = fork();
	if (child == 0) {
		disable_debugger(1);
		signal(SIGSEGV, SIG_DFL);
		base[4 * B_PAGE_SIZE] = 3;
		base[5 * B_PAGE_SIZE] = 3;
		_exit(0);
	}
	int status;
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(!WIFEXITED(status) || WEXITSTATUS(status) != 0);
	munmap(base, kSize);
}


static void
test_large_pages()
{
#ifdef MADV_HUGEPAGE
	uint32 faults = 0;
	int misplaced = 0;
	uint8* mappings[8];
	for (int i = 0; i < 8; i++) {
		// something small in between, or they would all end up in a row
		map_memory(B_PAGE_SIZE * (i + 1));
		mappings[i] = map_memory(kSize);
		if (((addr_t)mappings[i] & (2 * 1024 * 1024 - 1)) != 0)
			misplaced++;
		if (madvise(mappings[i], kSize, MADV_HUGEPAGE) != 0) {
			printf("no large pages here: %s\n", strerror(errno));
			return;
		}
	}
	printf("mappings not at a 2 MiB boundary: %d of 8\n", misplaced);
	CHECK(misplaced == 0);

	for (int i = 0; i < 8; i++) {
		uint32 before = page_faults();
		write_pages(mappings[i], kPages, 1, 1);
		faults += page_faults() - before;
		CHECK(check_pages(mappings[i], kPages, 1, 1, 1));
		munmap(mappings[i], kSize);
	}
	// Without 2 MiB of adjacent free memory it is a window of 16 pages for each
	// fault; there may be none left once the system has been short of memory.
	report("8 mappings that asked for large pages", faults, 8 * kPages,
		8 * kPages / 8);

	// one that starts at an odd page: the large pages in it still work
	// (the best of three: right after the start of the system, other programs
	// have hundreds of faults meanwhile)
	uint32 best = UINT32_MAX;
	for (int i = 0; i < 3; i++) {
		uint8* base = map_memory(kSize);
		uint8* odd = base + 5 * B_PAGE_SIZE;
		munmap(base, 5 * B_PAGE_SIZE);
		madvise(odd, kSize - 5 * B_PAGE_SIZE, MADV_HUGEPAGE);
		uint32 before = page_faults();
		write_pages(odd, kPages - 5, 1, 1);
		best = min_c(best, page_faults() - before);
		CHECK(check_pages(odd, kPages - 5, 1, 1, 1));
		munmap(odd, kSize - 5 * B_PAGE_SIZE);
	}
	report("one that starts at an odd page", best, kPages - 5, kPages / 8);
#endif
}


int
main()
{
	alarm(120);
	setvbuf(stdout, NULL, _IOLBF, 0);

	system_info info;
	get_system_info(&info);
	const uint64 freePages = info.max_pages - info.used_pages;
	if (freePages < info.max_pages / 4
		|| freePages * B_PAGE_SIZE < 24 * (uint64)kSize) {
		printf("little free memory (%" B_PRIu64 " MiB), faults are only "
			"counted\n", freePages * B_PAGE_SIZE >> 20);
		sCheckCounts = false;
	}

	test_after_fork();
	test_isolation();
	test_protection();
	test_large_pages();

	printf(sFailures == 0 ? "ok\n" : "%d FAILED\n", sFailures);
	return sFailures == 0 ? 0 : 1;
}
