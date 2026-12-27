/*
 * Distributed under the terms of the MIT License.
 */
#ifndef AIR_BENCH_H
#define AIR_BENCH_H

#include <OS.h>

#include <string>
#include <vector>


struct Workload {
	const char* id;
	const char* category;
	const char* name;
	const char* unit;
	bool lowerIsBetter;
};

extern const Workload kWorkloads[];
extern const int kCount;

struct Result {
	int index;
	std::vector<double> samples;
	double median;
	double mad;
};

struct BenchRun {
	BenchRun();
	std::string JSON() const;

	std::string arch, cpu, revision, kernel, filesystem;
	unsigned cpus, workers, memoryMiB, usedMiB;
	bool quick;
	bigtime_t uptime;
	time_t started;
	std::vector<Result> results;
};

// Called between batches. A false return stops the run.
typedef bool (*Progress)(void* cookie, int current, const BenchRun& run);

status_t Measure(BenchRun& run, int only = -1, Progress progress = NULL, void* cookie = NULL);

#endif
