/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Whether fsync() and sync() write everything there is to write.

	fsync() only looks at the parts of a file whose pages may be modified. The
	kernel has to know about all of them: pages changed by write(), but also
	those changed through a mapping, which only the page tables know about,
	and those someone else is just writing back.

	Every page of the test's file has a number that only grows. Some threads
	increase the numbers, with write(), through a shared mapping, and through
	mappings that are made read-only or go away right afterwards, and note what
	they have written. Others note these notes, call fsync() (one of them:
	sync()), and then read the pages from the device the volume is on, past all
	caches: a number there that is smaller than the noted one is a change that
	fsync() has lost.

	To find the pages on the device it is searched for them, so the volume
	should be small, or the file near its start (a new volume): a test that
	needs to read too much gives up.

	Usage: fsync_durability_test [seconds [directory [MiB of the file
		[GiB to search]]]]
*/


#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <OS.h>
#include <fs_info.h>


static const size_t kPageSize = B_PAGE_SIZE;
static const uint32 kPagesPerCheck = 64;
static const bigtime_t kStallLimit = 60 * 1000 * 1000;

struct page_header {
	uint64	magic;
	uint64	page;
	uint64	number;
};

static char sPath[B_PATH_NAME_LENGTH];
static uint64 sMagic;
static size_t sPageCount;
static int sFD = -1;
static int sDevice = -1;
static uint8* sMapping;
static uint64* sWritten;
	// per page: the number that is written for sure
static off_t* sPosition;
	// per page: where it is on the device

static int sPhase;
static volatile bool sStop = false;
static int32 sErrors = 0;
static int64 sWrites[3];
static int64 sSyncs = 0;
static int64 sChecks = 0;


static uint32
next_random(uint32& state)
{
	state = state * 1664525 + 1013904223;
	return state >> 8;
}


static void
note_error(const char* what)
{
	fprintf(stderr, "error: %s: %s\n", what, strerror(errno));
	atomic_add(&sErrors, 1);
	sStop = true;
}


/*!	Each writer has the pages whose index modulo 3 is its own index. */
static size_t
random_page(uint32& state, int writer)
{
	return next_random(state) % (sPageCount / 3) * 3 + writer;
}


static void
pause_sometimes(uint32& state)
{
	// Without breaks everything is modified all the time.
	if (next_random(state) % 16 == 0)
		snooze(next_random(state) % 3000);
}


static void*
write_thread(void* _index)
{
	const int index = (int)(addr_t)_index;
	uint32 random = 1 + index;
	while (!sStop) {
		const size_t page = random_page(random, index);
		const uint64 number = sWritten[page] + 1;
		ssize_t written;
		do {
			// (waiting for the page writer can be interrupted)
			written = pwrite(sFD, &number, sizeof(number), page * kPageSize
				+ offsetof(page_header, number));
		} while (written < 0 && errno == EINTR);
		if (written != sizeof(number)) {
			note_error("pwrite");
			break;
		}
		atomic_set64((int64*)&sWritten[page], number);
		atomic_add64(&sWrites[0], 1);
		pause_sometimes(random);
	}
	return NULL;
}


static void*
mapping_thread(void*)
{
	uint32 random = 2;
	while (!sStop) {
		const size_t page = random_page(random, 1);
		const uint64 number = sWritten[page] + 1;
		page_header* header = (page_header*)(sMapping + page * kPageSize);
		atomic_set64((int64*)&header->number, number);
		atomic_set64((int64*)&sWritten[page], number);
		atomic_add64(&sWrites[1], 1);
		pause_sometimes(random);
	}
	return NULL;
}


/*!	Changes pages through mappings that don't last. */
static void*
short_mapping_thread(void*)
{
	static const size_t kPages = 48;

	uint32 random = 3;
	while (!sStop) {
		const size_t first = next_random(random) % (sPageCount - kPages);
		const bool writableLater = sPhase == 3 && next_random(random) % 2 == 0;
		uint8* mapping = (uint8*)mmap(NULL, kPages * kPageSize,
			writableLater ? PROT_READ : PROT_READ | PROT_WRITE, MAP_SHARED,
			sFD, first * kPageSize);
		if (mapping == MAP_FAILED) {
			note_error("mmap");
			break;
		}
		if (writableLater && mprotect(mapping, kPages * kPageSize,
				PROT_READ | PROT_WRITE) != 0) {
			note_error("mprotect to writable");
			break;
		}

		size_t pages[kPages];
		uint32 count = 0;
		for (size_t i = 0; i < kPages; i++) {
			if ((first + i) % 3 != 2 || next_random(random) % 2 != 0)
				continue;
			page_header* header = (page_header*)(mapping + i * kPageSize);
			atomic_set64((int64*)&header->number, sWritten[first + i] + 1);
			pages[count++] = first + i;
		}

		const uint32 how = next_random(random) % 3;
		if (how == 0) {
			// known only when the mapping is gone
			munmap(mapping, kPages * kPageSize);
		} else if (how == 1
			&& mprotect(mapping, kPages * kPageSize, PROT_READ) != 0) {
			note_error("mprotect to read-only");
			break;
		}

		for (uint32 i = 0; i < count; i++)
			atomic_add64((int64*)&sWritten[pages[i]], 1);
		atomic_add64(&sWrites[2], count);

		if (how != 0) {
			snooze(next_random(random) % 2000);
			munmap(mapping, kPages * kPageSize);
		}
		pause_sometimes(random);
	}
	return NULL;
}


static void*
sync_thread(void* _index)
{
	const int index = (int)(addr_t)_index;
	uint32 random = 100 + index;
	uint8* buffer = (uint8*)memalign(kPageSize, kPageSize);
	uint64* checked = (uint64*)calloc(sPageCount, sizeof(uint64));
	if (buffer == NULL || checked == NULL) {
		note_error("malloc");
		return NULL;
	}

	while (!sStop) {
		// what has been written since we checked last
		size_t pages[kPagesPerCheck];
		uint64 numbers[kPagesPerCheck];
		uint32 count = 0;
		const size_t start = next_random(random) % sPageCount;
		for (size_t i = 0; i < sPageCount && count < kPagesPerCheck; i++) {
			const size_t page = (start + i) % sPageCount;
			const uint64 number = atomic_get64((int64*)&sWritten[page]);
			if (number == checked[page])
				continue;
			pages[count] = page;
			numbers[count++] = number;
			checked[page] = number;
		}

		if (index == 0)
			sync();
		else if (fsync(sFD) != 0) {
			note_error("fsync");
			break;
		}
		atomic_add64(&sSyncs, 1);

		for (uint32 i = 0; i < count; i++) {
			if (pread(sDevice, buffer, kPageSize, sPosition[pages[i]])
					!= (ssize_t)kPageSize) {
				note_error("reading the device");
				break;
			}

			const page_header* header = (page_header*)buffer;
			if (header->magic != sMagic || header->page != pages[i]) {
				fprintf(stderr, "error: page %zu is not where it was\n",
					pages[i]);
				atomic_add(&sErrors, 1);
				sStop = true;
				break;
			}
			if (header->number < numbers[i]) {
				const char* how = "write()";
				if (pages[i] % 3 == 1 && (sPhase == 1 || sPhase == 3))
					how = "a mapping";
				else if (pages[i] % 3 == 2 && sPhase >= 2)
					how = "a short-lived mapping";
				fprintf(stderr, "error: %s lost a change: page %zu, written "
					"with %s, is %" B_PRIu64 " on disk instead of %" B_PRIu64
					"\n", index == 0 ? "sync()" : "fsync()", pages[i],
					how, header->number, numbers[i]);
				if (atomic_add(&sErrors, 1) > 10)
					sStop = true;
			}
			atomic_add64(&sChecks, 1);
		}

		if (next_random(random) % 4 == 0)
			snooze(next_random(random) % 20000);
	}

	free(buffer);
	free(checked);
	return NULL;
}


/*!	Finds the file's pages on the device. */
static bool
find_pages(off_t limit)
{
	static const size_t kBufferSize = 4 * 1024 * 1024;
	uint8* buffer = (uint8*)memalign(kPageSize, kBufferSize);
	if (buffer == NULL)
		return false;

	size_t found = 0;
	for (off_t position = 0; position < limit && found < sPageCount;) {
		const ssize_t bytesRead = pread(sDevice, buffer, kBufferSize, position);
		if (bytesRead <= 0)
			break;

		// (a volume's blocks may be smaller than a page, and pages not start
		// at a multiple of their size)
		for (ssize_t offset = 0; offset + (ssize_t)sizeof(page_header)
				<= bytesRead; offset += 1024) {
			const page_header* header = (page_header*)(buffer + offset);
			if (header->magic == sMagic && header->page < sPageCount
				&& sPosition[header->page] < 0) {
				sPosition[header->page] = position + offset;
				found++;
			}
		}
		position += bytesRead;
	}

	free(buffer);
	printf("found %zu of %zu pages on the device\n", found, sPageCount);
	return found == sPageCount;
}


static void
remove_file()
{
	unlink(sPath);
}


int
main(int argc, char** argv)
{
	const int seconds = argc > 1 ? atoi(argv[1]) : 20;
	const char* directory = argc > 2 ? argv[2] : ".";
	const int megaBytes = argc > 3 ? atoi(argv[3]) : 64;
	const int searchLimit = argc > 4 ? atoi(argv[4]) : 16;
	setvbuf(stdout, NULL, _IOLBF, 0);

	fs_info info;
	if (fs_stat_dev(dev_for_path(directory), &info) != 0
		|| info.device_name[0] != '/') {
		printf("SKIPPED: %s is not on a disk\n", directory);
		return 0;
	}
	sDevice = open(info.device_name, O_RDONLY);
	if (sDevice < 0) {
		printf("SKIPPED: cannot open %s: %s\n", info.device_name,
			strerror(errno));
		return 0;
	}
	printf("volume \"%s\" on %s\n", info.volume_name, info.device_name);

	snprintf(sPath, sizeof(sPath), "%s/fsync_durability_test.%d", directory,
		(int)getpid());
	sFD = open(sPath, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (sFD < 0) {
		perror(sPath);
		return 1;
	}
	// (removed at the end only: sync() leaves out files that are removed)
	atexit(remove_file);

	sMagic = ((uint64)system_time() << 20 | getpid()) ^ 0x66735f7274657374ULL;
	sPageCount = (size_t)megaBytes * 1024 * 1024 / kPageSize;
	sWritten = (uint64*)calloc(sPageCount, sizeof(uint64));
	sPosition = (off_t*)malloc(sPageCount * sizeof(off_t));
	uint8* buffer = (uint8*)calloc(1, kPageSize);
	if (sWritten == NULL || sPosition == NULL || buffer == NULL) {
		perror("malloc");
		return 1;
	}
	for (size_t i = 0; i < sPageCount; i++) {
		sPosition[i] = -1;
		page_header* header = (page_header*)buffer;
		header->magic = sMagic;
		header->page = i;
		if (write(sFD, buffer, kPageSize) != (ssize_t)kPageSize) {
			perror("write");
			return 1;
		}
	}
	if (fsync(sFD) != 0) {
		perror("fsync");
		return 1;
	}
	if (!find_pages((off_t)searchLimit * 1024 * 1024 * 1024)) {
		printf("SKIPPED: the file is not in the first %d GiB, or not in "
			"blocks\n", searchLimit);
		return 0;
	}

	static const int kSyncThreads = 4;
	static const int kWriters = 3;

	// First with write() only: then the kernel knows which pages are modified.
	// Each kind of mapping alone comes next: what makes the kernel look at the
	// mappings for one of them would hide that it does not for another.
	static const char* const kPhases[] = { "write() only",
		"with a mapping that stays", "with short-lived mappings",
		"with all kinds of mappings" };

	for (sPhase = 0; sPhase < 4 && sErrors == 0; sPhase++) {
		const bool useMapping = sPhase == 1 || sPhase == 3;
		if (useMapping) {
			sMapping = (uint8*)mmap(NULL, sPageCount * kPageSize,
				PROT_READ | PROT_WRITE, MAP_SHARED, sFD, 0);
			if (sMapping == MAP_FAILED) {
				perror("mmap");
				return 1;
			}
		}

		sStop = false;
		pthread_t threads[kWriters + kSyncThreads];
		int count = 0;
		pthread_create(&threads[count++], NULL, write_thread, (void*)0);
		pthread_create(&threads[count++], NULL,
			useMapping ? mapping_thread : write_thread, (void*)1);
		pthread_create(&threads[count++], NULL,
			sPhase < 2 ? write_thread : short_mapping_thread, (void*)2);
		for (int i = 0; i < kSyncThreads; i++) {
			pthread_create(&threads[count++], NULL, sync_thread,
				(void*)(addr_t)i);
		}

		const bigtime_t end = system_time() + seconds * 1000000LL / 4;
		int64 lastSyncs = -1;
		bigtime_t lastProgress = system_time();
		while (!sStop && system_time() < end) {
			snooze(100000);
			const int64 syncs = atomic_get64(&sSyncs);
			if (syncs != lastSyncs) {
				lastSyncs = syncs;
				lastProgress = system_time();
			} else if (system_time() - lastProgress > kStallLimit) {
				fprintf(stderr, "FAILED: no fsync() finished for %d s\n",
					(int)(kStallLimit / 1000000));
				remove_file();
				_exit(1);
			}
		}
		sStop = true;
		alarm(60);
			// (in case one of them hangs)
		for (int i = 0; i < count; i++)
			pthread_join(threads[i], NULL);
		alarm(0);
		if (useMapping)
			munmap(sMapping, sPageCount * kPageSize);

		printf("%s: so far %" B_PRId64 " changes by write(), %" B_PRId64
			" through the mapping, %" B_PRId64 " through short-lived ones, %"
			B_PRId64 " syncs, %" B_PRId64 " pages checked\n",
			kPhases[sPhase], sWrites[0], sWrites[1], sWrites[2], sSyncs,
			sChecks);
	}

	if (sChecks == 0) {
		printf("FAILED: nothing was checked\n");
		return 1;
	}
	printf("%s\n", sErrors == 0 ? "PASSED" : "FAILED");
	return sErrors == 0 ? 0 : 1;
}
