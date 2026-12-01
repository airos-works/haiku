/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Host test of the cpufreq module's hardware independent part
	(cluster_opp.cpp).

	opp_test steps
	opp_test tree <device tree blob> [<expectation> ...]
		prints the clusters; an expectation is
		<cluster>:<CPUs>:<points>:<slowest MHz>:<fastest MHz>:<fastest
		normal MHz>
	opp_test refuse <device tree blob> <part of the problem's text>
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

extern "C" {
#include <libfdt.h>
}

#include "cluster_opp.h"


static int sFailures;

#define CHECK(condition, ...) \
	do { \
		if (!(condition)) { \
			printf("FAILED: " __VA_ARGS__); \
			printf(" (%s)\n", #condition); \
			sFailures++; \
		} \
	} while (0)


static bool
load(const char* path, std::vector<char>& blob)
{
	FILE* file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		return false;
	}
	char buffer[65536];
	size_t got;
	while ((got = fread(buffer, 1, sizeof(buffer), file)) > 0)
		blob.insert(blob.end(), buffer, buffer + got);
	fclose(file);
	return true;
}


static int
test_steps()
{
	// from the slowest point to the top with the scheduler's largest
	// request, and with its smallest: always arrives, never overshoots
	const int32_t top = 14 << APPLE_CPUFREQ_POSITION_SHIFT;
	const int deltas[] = { 1, 10, 100, 202, 1000 };
	for (int delta : deltas) {
		int32_t position = 0;
		int steps = 0;
		while (position < top && steps < 100000) {
			int32_t next = apple_cpufreq_raise(position, top, delta);
			CHECK(next > position && next <= top, "raise by %d from %d", delta,
				position);
			position = next;
			steps++;
		}
		CHECK(position == top, "raise by %d ends at %d", delta, position);
		printf("up by %4d: %d requests to the top\n", delta, steps);
		CHECK(delta < 1000 || steps == 1, "a full request takes %d steps",
			steps);

		steps = 0;
		while (position > 0 && steps < 100000) {
			int32_t next = apple_cpufreq_lower(position, delta);
			CHECK(next < position && next >= 0, "lower by %d from %d", delta,
				position);
			position = next;
			steps++;
		}
		CHECK(position == 0, "lower by %d ends at %d", delta, position);
		printf("down by %4d: %d requests to the bottom\n", delta, steps);
	}

	// nothing asked, nothing changes; the ends hold
	CHECK(apple_cpufreq_raise(5000, top, 0) == 5000, "raise by 0");
	CHECK(apple_cpufreq_lower(5000, 0) == 5000, "lower by 0");
	CHECK(apple_cpufreq_raise(top, top, 1000) == top, "raise at the top");
	CHECK(apple_cpufreq_lower(0, 1000) == 0, "lower at the bottom");
	// a ceiling below the position (the limit was lowered): down to it
	CHECK(apple_cpufreq_raise(top, top / 2, 500) == top / 2,
		"raise above the top");

	// positions and points
	CHECK(apple_cpufreq_point_of_position(0) == 0, "point of 0");
	CHECK(apple_cpufreq_point_of_position(511) == 0, "point of 511");
	CHECK(apple_cpufreq_point_of_position(512) == 1, "point of 512");
	CHECK(apple_cpufreq_point_of_position(top) == 14, "point of the top");

	printf("steps: %s\n", sFailures == 0 ? "ok" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}


static int
test_tree(const char* path, int count, char** expectations)
{
	std::vector<char> blob;
	if (!load(path, blob))
		return 2;

	static apple_cpufreq_cluster clusters[APPLE_CPUFREQ_MAX_CLUSTERS];
	const char* problem = NULL;
	int clusterCount = apple_cpufreq_read_clusters(blob.data(), clusters,
		APPLE_CPUFREQ_MAX_CLUSTERS, &problem);
	if (clusterCount <= 0) {
		printf("FAILED: %s: %s\n", path, problem != NULL ? problem : "?");
		return 1;
	}

	for (int i = 0; i < clusterCount; i++) {
		const apple_cpufreq_cluster& cluster = clusters[i];
		int normal = apple_cpufreq_fastest_point(&cluster, 0);
		printf("cluster %d: %s at %#llx (%#llx bytes), %d CPUs (%#llx ...), "
			"%d points:", i, fdt_get_name(blob.data(), cluster.node, NULL),
			(unsigned long long)cluster.register_base,
			(unsigned long long)cluster.register_size, cluster.cpu_count,
			(unsigned long long)cluster.cpus[0], cluster.point_count);
		for (int j = 0; j < cluster.point_count; j++) {
			printf(" %llu%s=%u",
				(unsigned long long)cluster.points[j].hertz / 1000000,
				cluster.points[j].turbo ? "T" : "", cluster.points[j].level);
			CHECK(apple_cpufreq_point_of_level(&cluster,
				cluster.points[j].level) == j, "level of point %d", j);
			CHECK(j == 0 || (cluster.points[j].hertz
					> cluster.points[j - 1].hertz
				&& cluster.points[j].level > cluster.points[j - 1].level),
				"order at point %d", j);
		}
		printf("\n");

		CHECK(!cluster.points[normal].turbo, "fastest normal point is turbo");
		CHECK(normal + 1 == cluster.point_count
			|| cluster.points[normal + 1].turbo, "a faster normal point");
		CHECK(apple_cpufreq_point_of_level(&cluster, 0) == -1, "level 0");
		// a limit: the fastest point not above it, the slowest if none
		CHECK(apple_cpufreq_fastest_point(&cluster, 1) == 0, "limit 1 Hz");
		CHECK(apple_cpufreq_fastest_point(&cluster, cluster.points[1].hertz)
			== (normal >= 1 ? 1 : 0), "limit at the second point");
		CHECK(apple_cpufreq_fastest_point(&cluster,
			cluster.points[1].hertz - 1) == 0, "limit below the second point");
		CHECK(apple_cpufreq_fastest_point(&cluster, UINT64_MAX) == normal,
			"no limit to speak of");

		for (int j = 0; j < cluster.cpu_count; j++) {
			CHECK(apple_cpufreq_cluster_of(clusters, clusterCount,
				cluster.cpus[j]) == i, "cluster of CPU %#llx",
				(unsigned long long)cluster.cpus[j]);
			// with the bits an MPIDR has besides (bit 31, the uniprocessor
			// and multithreading bits)
			CHECK(apple_cpufreq_cluster_of(clusters, clusterCount,
				cluster.cpus[j] | 0x80000000ull) == i, "cluster of MPIDR");
		}

		for (int j = 0; j < count; j++) {
			int which, cpus, points;
			unsigned long long slowest, fastest, fastestNormal;
			if (sscanf(expectations[j], "%d:%d:%d:%llu:%llu:%llu", &which,
					&cpus, &points, &slowest, &fastest, &fastestNormal) != 6) {
				printf("FAILED: bad expectation %s\n", expectations[j]);
				sFailures++;
				continue;
			}
			if (which != i)
				continue;
			CHECK(cluster.cpu_count == cpus, "CPUs of cluster %d", i);
			CHECK(cluster.point_count == points, "points of cluster %d", i);
			CHECK(cluster.points[0].hertz == slowest * 1000000,
				"slowest point of cluster %d", i);
			CHECK(cluster.points[cluster.point_count - 1].hertz
				== fastest * 1000000, "fastest point of cluster %d", i);
			CHECK(cluster.points[normal].hertz == fastestNormal * 1000000,
				"fastest normal point of cluster %d", i);
		}
	}
	CHECK(count == 0 || count == clusterCount, "%d clusters", clusterCount);
	CHECK(apple_cpufreq_cluster_of(clusters, clusterCount, 0x7777) == -1,
		"a CPU that is not there");

	printf("tree %s: %s\n", path, sFailures == 0 ? "ok" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}


static int
test_refuse(const char* path, const char* expected)
{
	std::vector<char> blob;
	if (!load(path, blob))
		return 2;
	static apple_cpufreq_cluster clusters[APPLE_CPUFREQ_MAX_CLUSTERS];
	const char* problem = NULL;
	int count = apple_cpufreq_read_clusters(blob.data(), clusters,
		APPLE_CPUFREQ_MAX_CLUSTERS, &problem);
	if (count > 0 || problem == NULL || strstr(problem, expected) == NULL) {
		printf("FAILED: %s: %d clusters, \"%s\" instead of \"%s\"\n", path,
			count, problem != NULL ? problem : "", expected);
		return 1;
	}
	printf("refused: %s\n", problem);
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc == 2 && strcmp(argv[1], "steps") == 0)
		return test_steps();
	if (argc >= 3 && strcmp(argv[1], "tree") == 0)
		return test_tree(argv[2], argc - 3, argv + 3);
	if (argc == 4 && strcmp(argv[1], "refuse") == 0)
		return test_refuse(argv[2], argv[3]);
	fprintf(stderr, "usage: opp_test steps | tree <dtb> [...] | refuse <dtb> "
		"<text>\n");
	return 2;
}
