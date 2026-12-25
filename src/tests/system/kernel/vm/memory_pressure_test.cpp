/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Uses more memory than there is, from several programs at once, and checks
	that every page comes back from swap with what was written to it: random
	and sequential access, fork() with both sides writing, a file written,
	mapped and read back, and areas that come and go meanwhile.

	memory_pressure_test [-m <MiB>] [-t <seconds>] [-d <directory>]

	-m	how much memory to use, by default a quarter more than there is free.
		Needs that much swap space; without any, only free memory is used.
	-t	how long, 60 seconds by default
	-d	where to put the file, /tmp by default

	Fails when a page has the wrong contents, or a program made no progress for
	two minutes. Prints the longest time each needed for one step, and what it
	did in it.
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

#include <algorithm>

#include <OS.h>


static const int kMemoryWorkers = 4;
static const size_t kWordStep = 71;
	// must not hit the last word of a page, which has another value
static const int kWorkers = kMemoryWorkers + 3;
static const bigtime_t kStallLimit = 120 * 1000000LL;

struct worker_state {
	const char*	volatile	name;
	volatile int64			steps;
	volatile bigtime_t		longest;
	volatile bigtime_t		stepStart;
	const char*	volatile	step;
	const char*	volatile	longestStep;
};

static worker_state* sStates;
static worker_state* sState;
static bigtime_t sEnd;
static const char* sDirectory = "/tmp";


/*!	All steps are short, one call or up to 64 pages (256 kB), so that the times
	of the programs can be compared.
*/
static void
begin_step(const char* step)
{
	bigtime_t now = system_time();
	if (sState->steps > 0 && now - sState->stepStart > sState->longest) {
		sState->longest = now - sState->stepStart;
		sState->longestStep = sState->step;
	}
	sState->stepStart = now;
	sState->step = step;
	sState->steps++;
}


static void
fail(const char* what, size_t page, uint64 expected, uint64 found)
{
	fprintf(stderr, "FAIL %s: %s: page %zu: expected %#llx, found %#llx\n",
		sState->name, what, page, (unsigned long long)expected,
		(unsigned long long)found);
	_exit(1);
}


static void*
map_memory(size_t size, int flags = MAP_PRIVATE)
{
	void* address = mmap(NULL, size, PROT_READ | PROT_WRITE,
		flags | MAP_ANONYMOUS, -1, 0);
	if (address == MAP_FAILED) {
		fprintf(stderr, "FAIL mmap(%zu): %s\n", size, strerror(errno));
		_exit(1);
	}
	return address;
}


static uint64
page_value(size_t page, uint32 generation, uint32 salt)
{
	return (((uint64)page << 32) | (generation ^ salt)) * 0x9e3779b97f4a7c15ull;
}


//!	Writes a page's value to its first, last and a few other words.
static void
fill_page(uint8* base, size_t page, uint32 generation, uint32 salt)
{
	uint64* words = (uint64*)(base + page * B_PAGE_SIZE);
	const uint64 value = page_value(page, generation, salt);
	for (size_t i = 0; i < B_PAGE_SIZE / 8; i += kWordStep)
		words[i] = value + i;
	words[B_PAGE_SIZE / 8 - 1] = ~value;
}


static void
check_page(const char* what, const uint8* base, size_t page, uint32 generation,
	uint32 salt)
{
	const uint64* words = (const uint64*)(base + page * B_PAGE_SIZE);
	const uint64 value = page_value(page, generation, salt);
	for (size_t i = 0; i < B_PAGE_SIZE / 8; i += kWordStep) {
		if (words[i] != value + i)
			fail(what, page, value + i, words[i]);
	}
	if (words[B_PAGE_SIZE / 8 - 1] != ~value)
		fail(what, page, ~value, words[B_PAGE_SIZE / 8 - 1]);
}


//!	Reads and writes its share of the memory, in runs and at random.
static void
memory_worker(size_t size, uint32 salt)
{
	sState->name = "memory";
	unsigned seed = salt;
	const size_t pages = size / B_PAGE_SIZE;
	uint8* base = (uint8*)map_memory(size);
	uint8* generations = (uint8*)map_memory(pages);

	for (size_t page = 0; page < pages; page++) {
		if (page % 64 == 0)
			begin_step("first write");
		fill_page(base, page, 0, salt);
	}

	while (system_time() < sEnd) {
		const bool sequential = rand_r(&seed) % 2 == 0;
		const bool write = rand_r(&seed) % 2 == 0;
		size_t page = ((size_t)rand_r(&seed) * 31) % pages;
		const size_t count = sequential ? pages / 4 : 1024;
		for (size_t i = 0; i < count; i++) {
			if (i % 64 == 0) {
				begin_step("use");
				if (system_time() >= sEnd)
					break;
			}
			page = (sequential ? page + 1 : (size_t)rand_r(&seed) * 31) % pages;
			check_page("memory", base, page, generations[page], salt);
			if (write) {
				generations[page]++;
				fill_page(base, page, generations[page], salt);
			}
		}
	}

	for (size_t page = 0; page < pages; page++) {
		if (page % 64 == 0)
			begin_step("last pass");
		check_page("last pass", base, page, generations[page], salt);
	}
}


//!	fork()s; parent and child both write, and must not see each other's pages.
static void
fork_worker(size_t size)
{
	sState->name = "fork";
	const size_t pages = size / B_PAGE_SIZE;
	uint8* base = (uint8*)map_memory(size);
	for (size_t page = 0; page < pages; page++)
		fill_page(base, page, 0, 1);

	uint32 generation = 0;
	while (system_time() < sEnd) {
		begin_step("fork()");
		const bigtime_t forkTime = system_time();
		pid_t child = fork();
		if (child < 0) {
			// out of memory for it: not what is tested here
			snooze(100000);
			continue;
		}
		if (child == 0) {
			sState = &sStates[kWorkers];
			sState->name = "child";
			sState->step = "start";
			sState->stepStart = forkTime;
			for (size_t page = 0; page < pages; page++) {
				if (page % 64 == 0)
					begin_step("copy on write");
				check_page("child", base, page, generation, 1);
				if (page % 3 == 0)
					fill_page(base, page, 1000, 2);
			}
			for (size_t page = 0; page < pages; page++) {
				if (page % 64 == 0)
					begin_step("use after copy on write");
				check_page("child again", base, page,
					page % 3 == 0 ? 1000 : generation, page % 3 == 0 ? 2 : 1);
			}
			begin_step("end");
			_exit(0);
		}

		for (size_t page = 0; page < pages; page += 2) {
			if (page % 64 == 0)
				begin_step("copy on write");
			fill_page(base, page, generation + 1, 1);
		}

		// The child touches 40 MB meanwhile. That is no single step, and it
		// measures its own: only what comes after its last one counts here.
		begin_step("wait for the child");
		int status;
		if (waitpid(child, &status, 0) != child || !WIFEXITED(status)
			|| WEXITSTATUS(status) != 0) {
			fprintf(stderr, "FAIL fork: child returned %#x\n", status);
			_exit(1);
		}
		sState->stepStart
			= std::max((bigtime_t)sState->stepStart,
				(bigtime_t)sStates[kWorkers].stepStart);

		for (size_t page = 0; page < pages; page++) {
			if (page % 64 == 0)
				begin_step("use after fork()");
			check_page("parent", base, page,
				page % 2 == 0 ? generation + 1 : generation, 1);
			fill_page(base, page, generation + 1, 1);
		}
		generation++;
	}
}


//!	Writes a file, through write() and a mapping, and reads it back.
static void
file_worker(size_t size)
{
	sState->name = "file";
	const size_t pages = size / B_PAGE_SIZE;
	char path[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/memory_pressure_test-%d", sDirectory,
		(int)getpid());
	int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0600);
	if (fd < 0) {
		fprintf(stderr, "FAIL open %s: %s\n", path, strerror(errno));
		_exit(1);
	}
	unlink(path);

	uint8 buffer[16 * B_PAGE_SIZE];
	for (uint32 generation = 0; system_time() < sEnd; generation++) {
		for (size_t page = 0; page < pages; page += 16) {
			begin_step("write()");
			for (size_t i = 0; i < 16; i++) {
				// (the page number is that in the buffer)
				fill_page(buffer, i, generation, (uint32)(page + i) * 7);
			}
			ssize_t written = pwrite(fd, buffer, sizeof(buffer),
				(off_t)page * B_PAGE_SIZE);
			if (written != (ssize_t)sizeof(buffer)) {
				fprintf(stderr, "FAIL file: write returned %zd: %s\n", written,
					strerror(errno));
				_exit(1);
			}
		}
		if (generation % 2 == 0) {
			begin_step("fsync()");
			fsync(fd);
		}

		begin_step("mmap() of the file");
		uint8* mapped = (uint8*)mmap(NULL, size, PROT_READ | PROT_WRITE,
			MAP_SHARED, fd, 0);
		if (mapped == MAP_FAILED) {
			fprintf(stderr, "FAIL file: mmap: %s\n", strerror(errno));
			_exit(1);
		}
		for (size_t page = 0; page < pages; page++) {
			if (page % 64 == 0)
				begin_step("use the mapping");
			check_page("mapped file",
				mapped + (page - page % 16) * B_PAGE_SIZE, page % 16,
				generation, (uint32)page * 7);
			if (page % 5 == 0) {
				fill_page(mapped + (page - page % 16) * B_PAGE_SIZE, page % 16,
					generation + 5000, (uint32)page * 7);
			}
		}
		begin_step("munmap() of the file");
		munmap(mapped, size);

		for (size_t page = 0; page < pages; page += 16) {
			begin_step("read()");
			if (pread(fd, buffer, sizeof(buffer), (off_t)page * B_PAGE_SIZE)
					!= (ssize_t)sizeof(buffer)) {
				fprintf(stderr, "FAIL file: read: %s\n", strerror(errno));
				_exit(1);
			}
			for (size_t i = 0; i < 16; i++) {
				check_page("file", buffer, i, (page + i) % 5 == 0
					? generation + 5000 : generation, (uint32)(page + i) * 7);
			}
		}
	}
	close(fd);
}


//!	Maps, fills and frees memory all the time.
static void
churn_worker(size_t size)
{
	sState->name = "churn";
	unsigned seed = 5;
	const size_t pages = size / B_PAGE_SIZE;
	for (uint32 round = 0; system_time() < sEnd; round++) {
		begin_step("mmap()");
		uint8* base = (uint8*)map_memory(size);
		for (size_t page = 0; page < pages; page++) {
			if (page % 64 == 0)
				begin_step("write new memory");
			fill_page(base, page, round, 3);
		}

		const size_t first = rand_r(&seed) % (pages / 2);
		const bool isFree = rand_r(&seed) % 2 == 0;
		begin_step("madvise()");
		madvise(base + first * B_PAGE_SIZE, pages / 4 * B_PAGE_SIZE,
			isFree ? MADV_FREE : MADV_DONTNEED);
		for (size_t page = 0; page < pages; page++) {
			if (page % 64 == 0)
				begin_step("use new memory");
			if (page >= first && page < first + pages / 4) {
				const uint64 value = *(uint64*)(base + page * B_PAGE_SIZE);
				if (value != 0 && value != page_value(page, round, 3))
					fail("advised", page, 0, value);
				fill_page(base, page, round, 3);
			} else
				check_page("churn", base, page, round, 3);
		}
		begin_step("munmap()");
		munmap(base, size);
	}
}


int
main(int argc, char** argv)
{
	size_t total = 0;
	int seconds = 60;
	int option;
	while ((option = getopt(argc, argv, "m:t:d:")) != -1) {
		switch (option) {
			case 'm':
				total = (size_t)strtoul(optarg, NULL, 0) << 20;
				break;
			case 't':
				seconds = atoi(optarg);
				break;
			case 'd':
				sDirectory = optarg;
				break;
			default:
				fprintf(stderr, "usage: %s [-m <MiB>] [-t <seconds>] "
					"[-d <directory>]\n", argv[0]);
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
	if (total == 0) {
		total = freeMemory + freeMemory / 4;
		if (freeSwap < freeMemory / 2)
			total = freeMemory / 2;
	}
	printf("%zu MiB in %d seconds; free: %" B_PRIu64 " MiB, swap: %" B_PRIu64
		" MiB\n", total >> 20, seconds, freeMemory >> 20, freeSwap >> 20);

	const size_t kForkSize = 24 * 1024 * 1024;
	const size_t kFileSize = 64 * 1024 * 1024;
	const size_t kChurnSize = 16 * 1024 * 1024;
	if (total < 256 * 1024 * 1024) {
		printf("too little memory for this test\n");
		return 0;
	}
	const size_t share = (total - 2 * kForkSize - kFileSize - kChurnSize)
		/ kMemoryWorkers / B_PAGE_SIZE * B_PAGE_SIZE;

	sStates = (worker_state*)map_memory(B_PAGE_SIZE, MAP_SHARED);
	// don't have the page that is watched paged out itself
	mlock(sStates, B_PAGE_SIZE);
	sEnd = system_time() + seconds * 1000000LL;

	// (the last one is for the children of the fork worker)
	sStates[kWorkers].name = "child";
	sStates[kWorkers].step = sStates[kWorkers].longestStep = "";

	pid_t workers[kWorkers];
	for (int i = 0; i < kWorkers; i++) {
		sStates[i].name = "starting";
		sStates[i].step = sStates[i].longestStep = "";
		sStates[i].stepStart = system_time();
		workers[i] = fork();
		if (workers[i] < 0) {
			fprintf(stderr, "FAIL fork: %s\n", strerror(errno));
			for (int k = 0; k < i; k++)
				kill(workers[k], SIGKILL);
			return 1;
		}
		if (workers[i] == 0) {
			sState = &sStates[i];
			if (i < kMemoryWorkers)
				memory_worker(share, i + 10);
			else if (i == kMemoryWorkers)
				fork_worker(kForkSize);
			else if (i == kMemoryWorkers + 1)
				file_worker(kFileSize);
			else
				churn_worker(kChurnSize);
			_exit(0);
		}
	}

	int result = 0;
	int running = kWorkers;
	while (running > 0) {
		snooze(250000);
		for (int i = 0; i < kWorkers; i++) {
			if (workers[i] < 0)
				continue;

			int status;
			const bool ended = waitpid(workers[i], &status, WNOHANG)
				== workers[i];
			if (ended && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
				workers[i] = -1;
				running--;
				continue;
			}

			const bigtime_t since = system_time() - sStates[i].stepStart;
			if (ended) {
				fprintf(stderr, "FAIL worker \"%s\" ended with status %#x\n",
					(const char*)sStates[i].name, status);
				workers[i] = -1;
				running--;
			} else if (since > kStallLimit) {
				fprintf(stderr, "FAIL worker \"%s\" (team %d) made no progress "
					"for %" B_PRId64 " s\n", (const char*)sStates[i].name,
					(int)workers[i], since / 1000000);
			} else
				continue;

			result = 1;
			for (int k = 0; k < kWorkers; k++) {
				if (workers[k] >= 0)
					kill(workers[k], SIGKILL);
			}
			return result;
		}
	}

	for (int i = 0; i <= kWorkers; i++) {
		printf("%-8s %8" B_PRId64 " steps, longest %6" B_PRId64 " ms (%s)\n",
			(const char*)sStates[i].name, sStates[i].steps,
			sStates[i].longest / 1000,
			(const char*)sStates[i].longestStep);
	}
	get_system_info(&info);
	printf("swap used at the end: %" B_PRIu64 " MiB\n",
		(uint64)(info.max_swap_pages - info.free_swap_pages) * B_PAGE_SIZE
			>> 20);
	printf("ok\n");
	return result;
}
