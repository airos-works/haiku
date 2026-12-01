/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_CLUSTER_OPP_H
#define APPLE_CLUSTER_OPP_H


/*!	What the device tree says of the CPU clusters of an Apple Silicon Mac
	and the speeds they may run at: read apart from the module, so that it
	can be tried on a build machine (test/).
*/


#include <stddef.h>
#include <stdint.h>


#define APPLE_CPUFREQ_MAX_CLUSTERS	4
#define APPLE_CPUFREQ_MAX_POINTS	24
#define APPLE_CPUFREQ_MAX_CPUS		32

struct apple_cpufreq_point {
	uint64_t	hertz;
	uint32_t	level;
		// the cluster's P-state number for it ("opp-level")
	bool		turbo;
		// "turbo-mode": not for all cores of the cluster at once
};

struct apple_cpufreq_cluster {
	int			node;
		// the cluster's controller ("apple,cluster-cpufreq")
	uint64_t	register_base;
	uint64_t	register_size;
	apple_cpufreq_point	points[APPLE_CPUFREQ_MAX_POINTS];
		// slowest first
	int			point_count;
	uint64_t	cpus[APPLE_CPUFREQ_MAX_CPUS];
		// the "reg" of every CPU of the cluster (its MPIDR's affinity)
	int			cpu_count;
};


/*!	Fills in \a clusters from the device tree \a fdt and returns how many
	there are, or a negative value if anything is not as expected, in which
	case \a problem (if not NULL) says what. Every CPU node has to name a
	cluster controller that is compatible with the M1's
	("apple,t8103-cluster-cpufreq": the layout of its status register) and a
	table of operating points; a table has to have its points' frequencies
	and levels rise together, levels from 1 to 15, each once.
*/
int apple_cpufreq_read_clusters(const void* fdt,
	apple_cpufreq_cluster* clusters, int maxClusters, const char** problem);

/*!	The cluster of the CPU with the affinity \a mpidr, or -1. */
int apple_cpufreq_cluster_of(const apple_cpufreq_cluster* clusters, int count,
	uint64_t mpidr);

/*!	The index of the point of \a cluster with the P-state \a level, or -1. */
int apple_cpufreq_point_of_level(const apple_cpufreq_cluster* cluster,
	uint32_t level);

/*!	The fastest point of \a cluster that is no "turbo-mode" point and no
	faster than \a maxHertz (0: no such limit); the slowest point if all are
	faster.
*/
int apple_cpufreq_fastest_point(const apple_cpufreq_cluster* cluster,
	uint64_t maxHertz);


// What a CPU wants is a position in its cluster's table in 1/1024 points,
// so that small requests add up.
#define APPLE_CPUFREQ_POSITION_SHIFT	10
#define APPLE_CPUFREQ_POSITION_ONE		(1 << APPLE_CPUFREQ_POSITION_SHIFT)
#define APPLE_CPUFREQ_SCALE_MAX			1000
	// kCPUPerformanceScaleMax of cpufreq.h

/*!	The scheduler asks for \a delta of APPLE_CPUFREQ_SCALE_MAX more: that
	part of the way from \a position up to \a top, and always some of it.
*/
static inline int32_t
apple_cpufreq_raise(int32_t position, int32_t top, int delta)
{
	if (delta <= 0)
		return position;
	int32_t step = (int32_t)((int64_t)(top - position) * delta
		/ APPLE_CPUFREQ_SCALE_MAX);
	if (step < APPLE_CPUFREQ_POSITION_ONE / 16)
		step = APPLE_CPUFREQ_POSITION_ONE / 16;
	position += step;
	return position > top ? top : position;
}

/*!	And for \a delta less: that part of the way down to the slowest point. */
static inline int32_t
apple_cpufreq_lower(int32_t position, int delta)
{
	if (delta <= 0)
		return position;
	int32_t step = (int32_t)((int64_t)position * delta
		/ APPLE_CPUFREQ_SCALE_MAX);
	if (step < APPLE_CPUFREQ_POSITION_ONE / 16)
		step = APPLE_CPUFREQ_POSITION_ONE / 16;
	position -= step;
	return position < 0 ? 0 : position;
}

//!	The point a position stands for: the nearest one.
static inline int32_t
apple_cpufreq_point_of_position(int32_t position)
{
	return (position + APPLE_CPUFREQ_POSITION_ONE / 2)
		>> APPLE_CPUFREQ_POSITION_SHIFT;
}


#endif	// APPLE_CLUSTER_OPP_H
