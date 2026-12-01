/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "cluster_opp.h"

#include <string.h>

extern "C" {
#include <libfdt.h>
}


static bool
has_compatible(const void* fdt, int node, const char* compatible)
{
	return fdt_node_check_compatible(fdt, node, compatible) == 0;
}


static uint64_t
read_cells(const fdt32_t* cells, int count)
{
	uint64_t value = 0;
	for (int i = 0; i < count; i++)
		value = (value << 32) | fdt32_to_cpu(cells[i]);
	return value;
}


static int
cell_count(const void* fdt, int node, const char* property, int defaultCount)
{
	int length;
	const fdt32_t* cells = (const fdt32_t*)fdt_getprop(fdt, node, property,
		&length);
	if (cells == NULL || length != 4)
		return defaultCount;
	return fdt32_to_cpu(*cells);
}


/*!	The table of operating points at \a table into \a cluster, slowest
	first. Returns what is wrong with it, or NULL.
*/
static const char*
read_points(const void* fdt, int table, apple_cpufreq_cluster* cluster)
{
	if (!has_compatible(fdt, table, "operating-points-v2"))
		return "a CPU's operating points are no operating-points-v2 table";

	cluster->point_count = 0;
	int entry;
	fdt_for_each_subnode(entry, fdt, table) {
		int length;
		const char* status = (const char*)fdt_getprop(fdt, entry, "status",
			&length);
		if (status != NULL && strcmp(status, "okay") != 0
			&& strcmp(status, "ok") != 0) {
			continue;
		}

		// (64 bits that are only aligned as cells are)
		const fdt32_t* hertz = (const fdt32_t*)fdt_getprop(fdt, entry,
			"opp-hz", &length);
		if (hertz == NULL || length != 8)
			return "an operating point without opp-hz";
		const fdt32_t* level = (const fdt32_t*)fdt_getprop(fdt, entry,
			"opp-level", &length);
		if (level == NULL || length != 4)
			return "an operating point without opp-level";
		if (cluster->point_count == APPLE_CPUFREQ_MAX_POINTS)
			return "too many operating points";

		apple_cpufreq_point point;
		point.hertz = read_cells(hertz, 2);
		point.level = fdt32_to_cpu(*level);
		point.turbo = fdt_getprop(fdt, entry, "turbo-mode", NULL) != NULL;

		// keep them sorted, slowest first
		int at = cluster->point_count;
		while (at > 0 && cluster->points[at - 1].hertz > point.hertz) {
			cluster->points[at] = cluster->points[at - 1];
			at--;
		}
		cluster->points[at] = point;
		cluster->point_count++;
	}

	if (cluster->point_count < 2)
		return "fewer than two operating points";

	// A faster point has a higher level, and a level is the P-state number
	// the cluster's register takes: 1 to 15 on these chips.
	for (int i = 0; i < cluster->point_count; i++) {
		const apple_cpufreq_point& point = cluster->points[i];
		if (point.level < 1 || point.level > 15)
			return "an operating point's level is not from 1 to 15";
		if (point.hertz < 100000000 || point.hertz > UINT64_C(6000000000))
			return "an operating point's frequency is out of any range";
		if (i > 0 && (point.hertz == cluster->points[i - 1].hertz
				|| point.level <= cluster->points[i - 1].level)) {
			return "operating points whose levels do not rise with their "
				"frequencies";
		}
		if (i > 0 && cluster->points[i - 1].turbo && !point.turbo)
			return "a turbo-mode operating point below a normal one";
	}
	if (cluster->points[0].turbo)
		return "only turbo-mode operating points";

	return NULL;
}


int
apple_cpufreq_read_clusters(const void* fdt, apple_cpufreq_cluster* clusters,
	int maxClusters, const char** _problem)
{
	const char* dummy;
	const char*& problem = _problem != NULL ? *_problem : dummy;
	problem = NULL;

	if (fdt == NULL || fdt_check_header(fdt) != 0) {
		problem = "no device tree";
		return -1;
	}
	int cpus = fdt_path_offset(fdt, "/cpus");
	if (cpus < 0) {
		problem = "no /cpus in the device tree";
		return -1;
	}
	int addressCells = cell_count(fdt, cpus, "#address-cells", 1);
	if (addressCells != 1 && addressCells != 2) {
		problem = "unexpected #address-cells of /cpus";
		return -1;
	}

	int count = 0;
	int cpuCount = 0;
	int cpu;
	fdt_for_each_subnode(cpu, fdt, cpus) {
		int length;
		const char* type = (const char*)fdt_getprop(fdt, cpu, "device_type",
			&length);
		if (type == NULL || strcmp(type, "cpu") != 0)
			continue;
		cpuCount++;

		const fdt32_t* reg = (const fdt32_t*)fdt_getprop(fdt, cpu, "reg",
			&length);
		if (reg == NULL || length != addressCells * 4) {
			problem = "a CPU without reg";
			return -1;
		}
		uint64_t mpidr = read_cells(reg, addressCells);

		// the cluster's controller ("#performance-domain-cells" is 0)
		const fdt32_t* domain = (const fdt32_t*)fdt_getprop(fdt, cpu,
			"performance-domains", &length);
		if (domain == NULL || length != 4) {
			problem = "a CPU without (or with more than one cell of) "
				"performance-domains";
			return -1;
		}
		int controller = fdt_node_offset_by_phandle(fdt,
			fdt32_to_cpu(*domain));
		if (controller < 0) {
			problem = "a CPU's performance domain is not in the device tree";
			return -1;
		}

		int index = -1;
		for (int i = 0; i < count; i++) {
			if (clusters[i].node == controller)
				index = i;
		}

		const fdt32_t* table = (const fdt32_t*)fdt_getprop(fdt, cpu,
			"operating-points-v2", &length);
		if (table == NULL || length != 4) {
			problem = "a CPU without operating-points-v2";
			return -1;
		}
		int tableNode = fdt_node_offset_by_phandle(fdt, fdt32_to_cpu(*table));
		if (tableNode < 0) {
			problem = "a CPU's operating points are not in the device tree";
			return -1;
		}

		if (index < 0) {
			if (count == maxClusters) {
				problem = "too many clusters";
				return -1;
			}
			apple_cpufreq_cluster* cluster = &clusters[count];
			memset(cluster, 0, sizeof(*cluster));
			cluster->node = controller;

			// The M1's register layout: the status register has the
			// current P-state in bits 4 to 7. The M2's controllers
			// (apple,t8112-cluster-cpufreq) do not claim to be compatible
			// with it, the M1 Pro's and Max's do.
			if (!has_compatible(fdt, controller,
					"apple,t8103-cluster-cpufreq")
				|| !has_compatible(fdt, controller, "apple,cluster-cpufreq")) {
				problem = "a cluster controller that is not compatible with "
					"apple,t8103-cluster-cpufreq";
				return -1;
			}
			if (cell_count(fdt, controller, "#performance-domain-cells", -1)
					!= 0) {
				problem = "a cluster controller with performance domain "
					"cells";
				return -1;
			}

			int parent = fdt_parent_offset(fdt, controller);
			int regAddressCells = parent >= 0
				? cell_count(fdt, parent, "#address-cells", 2) : 2;
			int regSizeCells = parent >= 0
				? cell_count(fdt, parent, "#size-cells", 1) : 1;
			const fdt32_t* controllerReg = (const fdt32_t*)fdt_getprop(fdt,
				controller, "reg", &length);
			if (controllerReg == NULL || regAddressCells < 1
				|| regAddressCells > 2 || regSizeCells < 1 || regSizeCells > 2
				|| length < (regAddressCells + regSizeCells) * 4) {
				problem = "a cluster controller without registers";
				return -1;
			}
			cluster->register_base = read_cells(controllerReg,
				regAddressCells);
			cluster->register_size = read_cells(
				controllerReg + regAddressCells, regSizeCells);

			problem = read_points(fdt, tableNode, cluster);
			if (problem != NULL)
				return -1;

			index = count++;
		} else {
			// every CPU of a cluster has the same table
			apple_cpufreq_cluster other;
			memset(&other, 0, sizeof(other));
			problem = read_points(fdt, tableNode, &other);
			if (problem != NULL)
				return -1;
			const apple_cpufreq_cluster& cluster = clusters[index];
			bool same = other.point_count == cluster.point_count;
			for (int i = 0; same && i < other.point_count; i++) {
				same = other.points[i].hertz == cluster.points[i].hertz
					&& other.points[i].level == cluster.points[i].level
					&& other.points[i].turbo == cluster.points[i].turbo;
			}
			if (!same) {
				problem = "CPUs of one cluster with different operating "
					"points";
				return -1;
			}
		}

		apple_cpufreq_cluster* cluster = &clusters[index];
		if (cluster->cpu_count == APPLE_CPUFREQ_MAX_CPUS) {
			problem = "too many CPUs in a cluster";
			return -1;
		}
		cluster->cpus[cluster->cpu_count++] = mpidr;
	}

	if (cpuCount == 0 || count == 0) {
		problem = "no CPUs in the device tree";
		return -1;
	}
	return count;
}


int
apple_cpufreq_cluster_of(const apple_cpufreq_cluster* clusters, int count,
	uint64_t mpidr)
{
	// the affinity fields of MPIDR_EL1: Aff3 in bits 32 to 39, Aff2 to Aff0
	// below
	const uint64_t affinityMask = UINT64_C(0x000000ff00ffffff);
	for (int i = 0; i < count; i++) {
		for (int j = 0; j < clusters[i].cpu_count; j++) {
			if ((clusters[i].cpus[j] & affinityMask) == (mpidr & affinityMask))
				return i;
		}
	}
	return -1;
}


int
apple_cpufreq_point_of_level(const apple_cpufreq_cluster* cluster,
	uint32_t level)
{
	for (int i = 0; i < cluster->point_count; i++) {
		if (cluster->points[i].level == level)
			return i;
	}
	return -1;
}


int
apple_cpufreq_fastest_point(const apple_cpufreq_cluster* cluster,
	uint64_t maxHertz)
{
	int fastest = 0;
	for (int i = 0; i < cluster->point_count; i++) {
		if (cluster->points[i].turbo)
			break;
		if (maxHertz != 0 && cluster->points[i].hertz > maxHertz)
			break;
		fastest = i;
	}
	return fastest;
}
