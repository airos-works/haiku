/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */

/*!	#287: searches for contiguous page runs that fail, and how long the
	system's other page allocations wait for them meanwhile.

	Searcher threads ask for B_CONTIGUOUS areas of a size the memory
	cannot (or can hardly) give in one run, in a loop; a probe thread
	allocates and frees a small B_FULL_LOCK area every millisecond and
	measures how long that takes. A failed search walks the kernel's whole
	page array; while it held the free page queues' lock for all of it, the
	probe's allocations waited for the whole walk.

	page_run_search_test [seconds] [run MiB] [searchers]
	(searchers 0: the probe alone, as a baseline)

	Fragmenting the free memory first makes the searches fail (on the M1,
	"agx_tool fragment <MiB>" with the apple_agx lab switch).
*/


#include <OS.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static bigtime_t sEnd;
static size_t sRunSize;

struct searcher_stats {
	uint64		tries;
	uint64		failed;
	bigtime_t	total;
	bigtime_t	longest;
};

static const int kHistogramSlots = 6;
	// < 100 us, < 1 ms, < 10 ms, < 100 ms, < 1 s, more
static const bigtime_t kHistogramLimits[kHistogramSlots - 1]
	= { 100, 1000, 10000, 100000, 1000000 };

struct probe_stats {
	uint64		count;
	bigtime_t	total;
	bigtime_t	longest;
	uint64		histogram[kHistogramSlots];
};


static status_t
searcher(void* data)
{
	searcher_stats* stats = (searcher_stats*)data;
	while (system_time() < sEnd) {
		void* address;
		bigtime_t start = system_time();
		area_id area = create_area("page run search", &address,
			B_ANY_ADDRESS, sRunSize, B_CONTIGUOUS,
			B_READ_AREA | B_WRITE_AREA);
		bigtime_t took = system_time() - start;
		stats->tries++;
		stats->total += took;
		if (took > stats->longest)
			stats->longest = took;
		if (area < 0) {
			stats->failed++;
			snooze(1000);
		} else
			delete_area(area);
	}
	return B_OK;
}


static status_t
probe(void* data)
{
	probe_stats* stats = (probe_stats*)data;
	while (system_time() < sEnd) {
		void* address;
		bigtime_t start = system_time();
		area_id area = create_area("page run probe", &address, B_ANY_ADDRESS,
			256 * 1024, B_FULL_LOCK, B_READ_AREA | B_WRITE_AREA);
		if (area >= 0)
			delete_area(area);
		bigtime_t took = system_time() - start;
		stats->count++;
		stats->total += took;
		if (took > stats->longest)
			stats->longest = took;
		int slot = 0;
		while (slot < kHistogramSlots - 1 && took >= kHistogramLimits[slot])
			slot++;
		stats->histogram[slot]++;
		snooze(1000);
	}
	return B_OK;
}


int
main(int argc, char** argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 30;
	int runMiB = argc > 2 ? atoi(argv[2]) : 64;
	int searchers = argc > 3 ? atoi(argv[3]) : 2;
	if (seconds <= 0 || runMiB <= 0 || searchers < 0 || searchers > 64) {
		fprintf(stderr, "usage: %s [seconds] [run MiB] [searchers]\n",
			argv[0]);
		return 2;
	}

	sRunSize = (size_t)runMiB << 20;
	sEnd = system_time() + (bigtime_t)seconds * 1000000;

	searcher_stats searcherStats[64];
	memset(searcherStats, 0, sizeof(searcherStats));
	probe_stats probeStats;
	memset(&probeStats, 0, sizeof(probeStats));

	thread_id threads[65];
	int count = 0;
	threads[count++] = spawn_thread(probe, "page run probe",
		B_NORMAL_PRIORITY, &probeStats);
	for (int i = 0; i < searchers; i++) {
		threads[count++] = spawn_thread(searcher, "page run searcher",
			B_NORMAL_PRIORITY, &searcherStats[i]);
	}
	for (int i = 0; i < count; i++)
		resume_thread(threads[i]);
	for (int i = 0; i < count; i++) {
		status_t result;
		wait_for_thread(threads[i], &result);
	}

	searcher_stats all = {};
	for (int i = 0; i < searchers; i++) {
		all.tries += searcherStats[i].tries;
		all.failed += searcherStats[i].failed;
		all.total += searcherStats[i].total;
		if (searcherStats[i].longest > all.longest)
			all.longest = searcherStats[i].longest;
	}
	printf("searchers: %d x %d MiB runs: %llu tries, %llu failed, "
		"%lld us mean, %lld us longest\n", searchers, runMiB,
		(unsigned long long)all.tries, (unsigned long long)all.failed,
		all.tries > 0 ? (long long)(all.total / all.tries) : 0LL,
		(long long)all.longest);
	printf("probe: %llu allocations of 256 KiB, %lld us mean, %lld us "
		"longest; <100us %llu, <1ms %llu, <10ms %llu, <100ms %llu, <1s %llu, "
		">=1s %llu\n", (unsigned long long)probeStats.count,
		probeStats.count > 0
			? (long long)(probeStats.total / probeStats.count) : 0LL,
		(long long)probeStats.longest,
		(unsigned long long)probeStats.histogram[0],
		(unsigned long long)probeStats.histogram[1],
		(unsigned long long)probeStats.histogram[2],
		(unsigned long long)probeStats.histogram[3],
		(unsigned long long)probeStats.histogram[4],
		(unsigned long long)probeStats.histogram[5]);
	return 0;
}
