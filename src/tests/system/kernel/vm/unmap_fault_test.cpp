/*
 * Copyright 2027, air/OS.
 * Distributed under the terms of the MIT License.
 */

// Fault in fresh pages while a second thread releases a large mapping.
// Compare the longest page fault with the duration of the unmap. Timing
// depends on CPU and host load, so only memory checks determine success.

#include <OS.h>

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>


static const size_t kSize = 64 * 1024 * 1024;
static const int kRounds = 11;


struct Test {
	volatile uint8* pages;
	int32 running;
	bigtime_t longest;
};


static int32
fault(void* cookie)
{
	Test& test = *(Test*)cookie;
	size_t offset = 0;
	test.longest = 0;
	atomic_set(&test.running, 1);
	while (atomic_get(&test.running) && offset < kSize) {
		bigtime_t start = system_time();
		test.pages[offset] = 1;
		test.longest = std::max(test.longest, system_time() - start);
		offset += B_PAGE_SIZE;
	}
	for (size_t i = 0; i < offset; i += B_PAGE_SIZE) {
		if (test.pages[i] != 1)
			return B_ERROR;
	}
	return B_OK;
}


static bool
test_unmap(bool area)
{
	bigtime_t faults[kRounds];
	bigtime_t times[kRounds];
	for (int i = 0; i < kRounds; i++) {
		void* address = NULL;
		area_id id = -1;
		if (area) {
			id = create_area("large", &address, B_ANY_ADDRESS, kSize, B_NO_LOCK,
				B_READ_AREA | B_WRITE_AREA);
			if (id < B_OK)
				return false;
		} else {
			address = mmap(NULL, kSize, PROT_READ | PROT_WRITE,
				MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
			if (address == MAP_FAILED)
				return false;
		}
		for (size_t offset = 0; offset < kSize; offset += B_PAGE_SIZE)
			((volatile uint8*)address)[offset] = 42;

		Test test = {};
		void* other = mmap(NULL, kSize, PROT_READ | PROT_WRITE,
			MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
		if (other == MAP_FAILED)
			return false;
		test.pages = (uint8*)other;
		thread_id thread = spawn_thread(fault, "fault", B_NORMAL_PRIORITY, &test);
		if (thread < B_OK || resume_thread(thread) != B_OK)
			return false;
		while (!atomic_get(&test.running))
			snooze(50);

		bigtime_t start = system_time();
		bool ok = area ? delete_area(id) == B_OK : munmap(address, kSize) == 0;
		times[i] = system_time() - start;
		atomic_set(&test.running, 0);

		status_t result;
		if (wait_for_thread(thread, &result) != B_OK || result != B_OK || !ok)
			return false;
		faults[i] = test.longest;
		if (munmap(other, kSize) != 0)
			return false;
	}

	std::sort(faults, faults + kRounds);
	std::sort(times, times + kRounds);
	printf("%s, 64 MiB: median %" B_PRIdBIGTIME " us, longest fault per round"
		" median %" B_PRIdBIGTIME " us, max %" B_PRIdBIGTIME " us\n",
		area ? "delete_area" : "munmap", times[kRounds / 2],
		faults[kRounds / 2], faults[kRounds - 1]);
	return true;
}


struct Reuse {
	void* address;
	int32 ready;
};


static int32
reuse(void* cookie)
{
	Reuse& test = *(Reuse*)cookie;
	atomic_set(&test.ready, 1);
	bigtime_t deadline = system_time() + 5000000;
	while (area_for(test.address) >= 0) {
		if (system_time() >= deadline)
			return B_TIMED_OUT;
		snooze(50);
	}

	// Try to take the same range as soon as its old area disappears.
	void* address = test.address;
	area_id id = create_area("replacement", &address, B_EXACT_ADDRESS, kSize,
		B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	if (id < 0 || address != test.address)
		return B_ERROR;
	for (size_t offset = 0; offset < kSize; offset += B_PAGE_SIZE) {
		if (((volatile uint8*)address)[offset] != 0)
			return B_ERROR;
		((volatile uint8*)address)[offset] = 7;
	}
	for (size_t offset = 0; offset < kSize; offset += B_PAGE_SIZE) {
		if (((volatile uint8*)address)[offset] != 7)
			return B_ERROR;
	}
	return delete_area(id);
}


static bool
test_reuse()
{
	Reuse test = {};
	test.address = mmap(NULL, kSize, PROT_READ | PROT_WRITE,
		MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
	if (test.address == MAP_FAILED)
		return false;
	for (size_t i = 0; i < kSize; i += B_PAGE_SIZE)
		((volatile uint8*)test.address)[i] = 42;
	thread_id thread = spawn_thread(reuse, "reuse", B_NORMAL_PRIORITY, &test);
	if (thread < 0 || resume_thread(thread) != B_OK)
		return false;
	while (!atomic_get(&test.ready))
		snooze(50);
	bool ok = munmap(test.address, kSize) == 0;
	status_t result;
	return wait_for_thread(thread, &result) == B_OK && result == B_OK && ok;
}


// A partial last batch with holes in its page tables must not affect
// neighbouring areas, even when they use entries in those same tables.
static bool
test_edges()
{
	const size_t size = 2051 * B_PAGE_SIZE;
	const size_t total = size + 2 * B_PAGE_SIZE;
	const int flags = MAP_ANONYMOUS | MAP_PRIVATE;
	const int protection = PROT_READ | PROT_WRITE;
	uint8* base = (uint8*)mmap(NULL, total, protection, flags, -1, 0);
	if (base == MAP_FAILED)
		return false;

	volatile uint8* left = base;
	volatile uint8* right = base + total - B_PAGE_SIZE;
	*left = 17;
	*right = 93;
	uint8* middle = base + B_PAGE_SIZE;
	if (munmap(middle, size) != 0)
		return false;

	for (int round = 0; round < 3; round++) {
		if (mmap(middle, size, protection, flags | MAP_FIXED, -1, 0) != middle)
			return false;
		for (size_t i = 0; i < size / B_PAGE_SIZE; i++) {
			if (i % 3 == 1)
				continue;
			volatile uint8* page = middle + i * B_PAGE_SIZE;
			if (*page != 0)
				return false;
			*page = 42;
		}
		if (munmap(middle, size) != 0 || *left != 17 || *right != 93)
			return false;
	}
	return munmap(base, total) == 0;
}


int
main()
{
	bool ok = test_unmap(false) && test_unmap(true) && test_reuse()
		&& test_edges();
	printf("%s\n", ok ? "PASSED" : "FAILED");
	return ok ? 0 : 1;
}
