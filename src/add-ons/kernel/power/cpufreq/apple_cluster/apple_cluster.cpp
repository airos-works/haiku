/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	CPU frequency scaling of Apple Silicon Macs (M1 family): each cluster
	of cores (4 efficiency, 4 performance cores on the M1) has one P-state
	for all its cores, set through a register of the cluster's controller
	("apple,t8103-cluster-cpufreq"). The device tree gives every CPU its
	cluster and the cluster's operating points: a frequency and the P-state
	number ("opp-level") that selects it.

	Written after OpenBSD's aplcpu(4) (sys/arch/arm64/dev/aplcpu.c, ISC) and
	m1n1's src/cpufreq.c (MIT): the command register (the wanted P-state, a
	"set" bit, a "busy" bit) and the status register (the P-state the
	cluster is in).

	Nothing here has run on hardware yet, and it changes how fast the
	machine's cores run: the module refuses to load unless the kernel
	settings (/boot/home/config/settings/kernel/drivers/kernel) say

		apple_cpufreq true

	Without that everything is as before: no cpufreq module, the clusters
	stay in the P-states the boot loader (m1n1) left them in.

	How careful it is:
	- Only P-states of the device tree's tables are ever written, and no
	  "turbo-mode" point (those are not for all cores of a cluster at once).
	- A cluster never runs faster than it did when the module loaded,
	  unless the kernel settings name a limit: "apple_cpufreq_max_mhz 2988"
	  allows the points up to that frequency (still no turbo-mode ones).
	  m1n1 starts the M1's efficiency cores at their fastest point
	  (2064 MHz) but the performance cores at 1956 MHz of 3204: lifting the
	  limit is a gain in speed, and in heat.
	- Anything unexpected while loading (a CPU without a cluster, a table
	  that does not make sense, a cluster in a P-state the table does not
	  have, a busy bit that stays) and the module does not load.
	- A P-state is only written when the cluster is not busy with the last
	  one; the request is then simply taken up again by the next one.

	The scheduler asks each CPU for more or less performance as that CPU's
	load changes (cpufreq.h). A cluster runs at what its most demanding
	core asks for; a core that idles asks for nothing, and a kernel daemon
	brings a cluster down whose cores all idle (the scheduler only asks
	when it switches threads). Requests come with interrupts off from the
	scheduler: nothing here blocks or prints; "apple_cpufreq_trace true"
	has the daemon print every ten seconds what the clusters did, and the
	kernel debugger command "apple_cpufreq" shows it at any time.
*/


#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <cpufreq.h>
#include <driver_settings.h>

#include <arch_cpu.h>
#include <cpu.h>
#include <debug.h>
#include <smp.h>
#include <util/AutoLock.h>

#include "cluster_opp.h"

extern "C" {
#include <libfdt.h>
}


#define APPLE_CLUSTER_MODULE_NAME	CPUFREQ_MODULES_PREFIX "/apple_cluster/v1"

// the cluster controller's registers, 64 bits each
#define DVFS_CMD				0x20
#define  DVFS_CMD_BUSY			(1u << 31)
#define  DVFS_CMD_SET			(1u << 25)
#define  DVFS_CMD_PS2_MASK		(0xfu << 12)
#define  DVFS_CMD_PS2_SHIFT		12
#define  DVFS_CMD_PS1_MASK		(0x1fu << 0)
#define  DVFS_CMD_PS1_SHIFT		0
#define DVFS_STATUS				0x50
#define  DVFS_T8103_STATUS_CUR_PS_MASK	(0xfu << 4)
#define  DVFS_T8103_STATUS_CUR_PS_SHIFT	4
#define DVFS_REGISTERS_SIZE		0x58

#define POSITION_SHIFT			APPLE_CPUFREQ_POSITION_SHIFT
#define POSITION_ONE			APPLE_CPUFREQ_POSITION_ONE

// A cluster's P-state rises at most this often, and falls more slowly: a
// switch takes the hardware up to 60 us ("clock-latency-ns"), and a core
// that is busy again a moment later should not find its cluster slow.
static const bigtime_t kMinimalRiseInterval = 1000;
static const bigtime_t kMinimalFallInterval = 20000;


extern void* gFDT;


struct Cluster {
	apple_cpufreq_cluster	info;
	area_id					area;
	volatile uint8*			registers;

	spinlock				lock;
	int32					current;
		// index of the point last written (or found)
	int32					ceiling;
		// the fastest point used
	bool					write_second_field;
	bigtime_t				last_change;

	int32					boot_point;
	uint64					boot_command;

	// what it did, for the trace and the debugger command
	int64					changes;
	int64					busy;
	bigtime_t				time_in_point[APPLE_CPUFREQ_MAX_POINTS];
};

STATIC_ASSERT(APPLE_CPUFREQ_SCALE_MAX == kCPUPerformanceScaleMax);


struct CPUState {
	int32		cluster;
	int32		wanted;
		// position in the cluster's table, see POSITION_SHIFT
	thread_id	idle_thread;
		// the CPU's idle thread, or -1 if it could not be made out
} CACHE_LINE_ALIGN;


static Cluster sClusters[APPLE_CPUFREQ_MAX_CLUSTERS];
static int32 sClusterCount;
static CPUState* sCPUs;
static int32 sCPUCount;
static bool sTrace;
static bool sDaemonRegistered;


static inline uint64
read64(Cluster* cluster, uint32 offset)
{
	return *(volatile uint64*)(cluster->registers + offset);
}


static inline void
write64(Cluster* cluster, uint32 offset, uint64 value)
{
	*(volatile uint64*)(cluster->registers + offset) = value;
	memory_full_barrier();
}


static inline uint32
megahertz(const Cluster* cluster, int32 point)
{
	return (uint32)(cluster->info.points[point].hertz / 1000000);
}


/*!	Whether \a cpu runs its idle thread right now. (By the thread's ID:
	the Thread a CPU's running_thread points to may be gone.)
*/
static inline bool
cpu_is_idle(int32 cpu)
{
	return sCPUs[cpu].idle_thread >= 0
		&& atomic_get(&gCPU[cpu].running_thread_id) == sCPUs[cpu].idle_thread;
}


/*!	Brings \a cluster to what its most demanding CPU wants. A CPU that
	idles wants nothing, whatever it last asked for; \a self, the CPU the
	scheduler is asking for (it may be about to leave or enter its idle
	thread), always counts. Interrupts are off.
*/
static void
update_cluster(Cluster* cluster, int32 clusterIndex, int32 self)
{
	int32 wanted = 0;
	for (int32 i = 0; i < sCPUCount; i++) {
		if (sCPUs[i].cluster != clusterIndex || gCPU[i].disabled)
			continue;
		if (i != self && cpu_is_idle(i))
			continue;
		int32 position = atomic_get(&sCPUs[i].wanted);
		if (position > wanted)
			wanted = position;
	}
	int32 target = apple_cpufreq_point_of_position(wanted);
	if (target > cluster->ceiling)
		target = cluster->ceiling;

	SpinLocker locker(cluster->lock);
	if (target == cluster->current)
		return;

	bigtime_t now = system_time();
	if (now - cluster->last_change < (target > cluster->current
			? kMinimalRiseInterval : kMinimalFallInterval)) {
		return;
	}

	uint64 command = read64(cluster, DVFS_CMD);
	if ((command & DVFS_CMD_BUSY) != 0) {
		// still at the last one: the next request tries again
		cluster->busy++;
		return;
	}

	uint32 level = cluster->info.points[target].level;
	command &= ~(uint64)DVFS_CMD_PS1_MASK;
	command |= level << DVFS_CMD_PS1_SHIFT;
	if (cluster->write_second_field) {
		command &= ~(uint64)DVFS_CMD_PS2_MASK;
		command |= level << DVFS_CMD_PS2_SHIFT;
	}
	command |= DVFS_CMD_SET;
	write64(cluster, DVFS_CMD, command);

	cluster->time_in_point[cluster->current] += now - cluster->last_change;
	cluster->current = target;
	cluster->last_change = now;
	cluster->changes++;
}


static void
apple_cluster_set_scheduler_mode(scheduler_mode mode)
{
	// Nothing differs between the modes: the turbo-mode points, which a
	// low latency mode could want, are never used.
}


static status_t
apple_cluster_increase_performance(int delta)
{
	InterruptsLocker _;
	int32 self = smp_get_current_cpu();
	CPUState* cpu = &sCPUs[self];
	if (cpu->cluster < 0)
		return B_OK;
	Cluster* cluster = &sClusters[cpu->cluster];

	if (delta > 0) {
		atomic_set(&cpu->wanted, apple_cpufreq_raise(atomic_get(&cpu->wanted),
			cluster->ceiling << POSITION_SHIFT, delta));
	}

	update_cluster(cluster, cpu->cluster, self);
	return B_OK;
}


static status_t
apple_cluster_decrease_performance(int delta)
{
	InterruptsLocker _;
	int32 self = smp_get_current_cpu();
	CPUState* cpu = &sCPUs[self];
	if (cpu->cluster < 0)
		return B_OK;
	Cluster* cluster = &sClusters[cpu->cluster];

	if (delta > 0) {
		atomic_set(&cpu->wanted,
			apple_cpufreq_lower(atomic_get(&cpu->wanted), delta));
	}

	update_cluster(cluster, cpu->cluster, self);
	return B_OK;
}


// #pragma mark - what it did


static void
print_clusters(void (*print)(const char*, ...))
{
	for (int32 i = 0; i < sClusterCount; i++) {
		Cluster* cluster = &sClusters[i];
		uint64 status = read64(cluster, DVFS_STATUS);
		uint64 command = read64(cluster, DVFS_CMD);
		print("apple cpufreq: cluster %" B_PRId32 ": %" B_PRIu32 " MHz (P-state "
			"%" B_PRIu32 "; the hardware: %" B_PRIu32 ", command %#" B_PRIx64
			"), limit %" B_PRIu32 " MHz, %" B_PRId64 " changes, %" B_PRId64
			" times busy\n", i, megahertz(cluster, cluster->current),
			cluster->info.points[cluster->current].level,
			(uint32)((status & DVFS_T8103_STATUS_CUR_PS_MASK)
				>> DVFS_T8103_STATUS_CUR_PS_SHIFT),
			command, megahertz(cluster, cluster->ceiling), cluster->changes,
			cluster->busy);

		bigtime_t now = system_time();
		for (int32 j = 0; j <= cluster->ceiling; j++) {
			bigtime_t time = cluster->time_in_point[j];
			if (j == cluster->current)
				time += now - cluster->last_change;
			if (time == 0)
				continue;
			print("apple cpufreq:   %4" B_PRIu32 " MHz: %" B_PRIdBIGTIME
				" ms\n", megahertz(cluster, j), time / 1000);
		}
	}
	for (int32 i = 0; i < sCPUCount; i++) {
		print("apple cpufreq: CPU %" B_PRId32 ": cluster %" B_PRId32
			", wants point %" B_PRId32 ".%02" B_PRId32 "%s%s\n", i,
			sCPUs[i].cluster, sCPUs[i].wanted >> POSITION_SHIFT,
			((sCPUs[i].wanted & (POSITION_ONE - 1)) * 100) >> POSITION_SHIFT,
			cpu_is_idle(i) ? " (idle)" : "",
			gCPU[i].disabled ? " (disabled)" : "");
	}
}


static void
dprintf_print(const char* format, ...)
{
	char buffer[256];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	dprintf("%s", buffer);
}


static void
kprintf_print(const char* format, ...)
{
	char buffer[256];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	kprintf("%s", buffer);
}


/*!	Every 200 ms: a cluster whose cores all idle got its last request from
	the core that went idle last, and stays where that left it. It is
	brought down here. Every 10 s the trace, if it is wanted.
*/
static void
cluster_daemon(void* data, int iteration)
{
	for (int32 i = 0; i < sClusterCount; i++) {
		InterruptsLocker _;
		update_cluster(&sClusters[i], i, -1);
	}

	static bigtime_t sLastTrace;
	if (sTrace && system_time() - sLastTrace >= 10000000) {
		sLastTrace = system_time();
		print_clusters(dprintf_print);
	}
}


static int
debug_apple_cpufreq(int argc, char** argv)
{
	print_clusters(kprintf_print);
	return 0;
}


// #pragma mark - module


static void
unmap_clusters()
{
	for (int32 i = 0; i < sClusterCount; i++) {
		if (sClusters[i].area >= 0)
			delete_area(sClusters[i].area);
		sClusters[i].area = -1;
	}
	sClusterCount = 0;
	delete[] sCPUs;
	sCPUs = NULL;
}


static status_t
init_apple_cluster()
{
	// nothing for any other machine, and nothing to say there
	if (gFDT == NULL || fdt_check_header(gFDT) != 0
		|| fdt_node_check_compatible(gFDT, 0, "apple,arm-platform") != 0) {
		return B_NOT_SUPPORTED;
	}

	void* settings = load_driver_settings("kernel");
	bool enabled = get_driver_boolean_parameter(settings, "apple_cpufreq",
		false, true);
	sTrace = get_driver_boolean_parameter(settings, "apple_cpufreq_trace",
		false, true);
	const char* value = get_driver_parameter(settings, "apple_cpufreq_max_mhz",
		"0", "0");
	uint64 maxHertz = strtoul(value, NULL, 10) * UINT64_C(1000000);
	unload_driver_settings(settings);
	if (!enabled) {
		dprintf("apple cpufreq: off (not yet tried on hardware; "
			"\"apple_cpufreq true\" in the kernel settings turns it on)\n");
		return B_NOT_ALLOWED;
	}

	apple_cpufreq_cluster* infos = new(std::nothrow)
		apple_cpufreq_cluster[APPLE_CPUFREQ_MAX_CLUSTERS];
	if (infos == NULL)
		return B_NO_MEMORY;
	const char* problem = NULL;
	int count = apple_cpufreq_read_clusters(gFDT, infos,
		APPLE_CPUFREQ_MAX_CLUSTERS, &problem);
	if (count <= 0) {
		dprintf("apple cpufreq: not used: %s\n",
			problem != NULL ? problem : "no clusters");
		delete[] infos;
		return B_BAD_DATA;
	}

	sCPUCount = smp_get_num_cpus();
	sCPUs = new(std::nothrow) CPUState[sCPUCount];
	if (sCPUs == NULL) {
		delete[] infos;
		return B_NO_MEMORY;
	}

	// every CPU has to be of a cluster
	status_t status = B_OK;
	for (int32 i = 0; i < sCPUCount; i++) {
		sCPUs[i].cluster = apple_cpufreq_cluster_of(infos, count,
			gCPU[i].arch.mpidr);
		sCPUs[i].wanted = 0;

		// The idle threads are the first threads there are, one for each
		// CPU in turn. If that should ever not hold, the CPU just never
		// counts as idle.
		thread_info info;
		char name[B_OS_NAME_LENGTH];
		snprintf(name, sizeof(name), "idle thread %" B_PRId32, i + 1);
		sCPUs[i].idle_thread = -1;
		if (get_thread_info(i + 1, &info) == B_OK
			&& strcmp(info.name, name) == 0
			&& info.priority == B_IDLE_PRIORITY) {
			sCPUs[i].idle_thread = i + 1;
		} else {
			dprintf("apple cpufreq: thread %" B_PRId32 " is not CPU %" B_PRId32
				"'s idle thread: that CPU always counts as busy\n", i + 1,
				i);
		}
		if (sCPUs[i].cluster < 0) {
			dprintf("apple cpufreq: not used: CPU %" B_PRId32 " (%#" B_PRIx64
				") is in no cluster of the device tree\n", i,
				gCPU[i].arch.mpidr);
			status = B_BAD_DATA;
		}
	}

	sClusterCount = count;
	for (int32 i = 0; i < count; i++) {
		sClusters[i].info = infos[i];
		sClusters[i].area = -1;
	}
	delete[] infos;

	for (int32 i = 0; i < sClusterCount && status == B_OK; i++) {
		Cluster* cluster = &sClusters[i];
		B_INITIALIZE_SPINLOCK(&cluster->lock);
		cluster->changes = 0;
		cluster->busy = 0;
		memset(cluster->time_in_point, 0, sizeof(cluster->time_in_point));

		if (cluster->info.register_size < DVFS_REGISTERS_SIZE) {
			dprintf("apple cpufreq: not used: cluster %" B_PRId32 " has %#"
				B_PRIx64 " bytes of registers\n", i,
				cluster->info.register_size);
			status = B_BAD_DATA;
			break;
		}
		void* address;
		phys_addr_t base = cluster->info.register_base;
		cluster->area = map_physical_memory("apple cluster cpufreq",
			base & ~(phys_addr_t)(B_PAGE_SIZE - 1), B_PAGE_SIZE,
			B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
			&address);
		if (cluster->area < 0) {
			status = cluster->area;
			break;
		}
		cluster->registers = (volatile uint8*)address
			+ (base & (B_PAGE_SIZE - 1));

		// Where the boot loader left the cluster. A command still at work
		// gets a moment; the P-state it is in has to be one of the table.
		uint64 command = read64(cluster, DVFS_CMD);
		for (int32 tries = 0; (command & DVFS_CMD_BUSY) != 0 && tries < 100;
				tries++) {
			snooze(100);
			command = read64(cluster, DVFS_CMD);
		}
		uint64 hardwareStatus = read64(cluster, DVFS_STATUS);
		uint32 currentLevel = (hardwareStatus & DVFS_T8103_STATUS_CUR_PS_MASK)
			>> DVFS_T8103_STATUS_CUR_PS_SHIFT;
		uint32 wantedLevel = (command & DVFS_CMD_PS1_MASK)
			>> DVFS_CMD_PS1_SHIFT;
		uint32 secondLevel = (command & DVFS_CMD_PS2_MASK)
			>> DVFS_CMD_PS2_SHIFT;
		int32 point = apple_cpufreq_point_of_level(&cluster->info,
			currentLevel);
		if ((command & DVFS_CMD_BUSY) != 0 || point < 0
			|| currentLevel != wantedLevel) {
			dprintf("apple cpufreq: not used: cluster %" B_PRId32 " at %#"
				B_PRIx64 " is %s (command %#" B_PRIx64 ", status %#" B_PRIx64
				")\n", i, cluster->info.register_base,
				(command & DVFS_CMD_BUSY) != 0 ? "busy"
					: point < 0 ? "in a P-state the device tree does not have"
					: "not in the P-state its command register asks for",
				command, hardwareStatus);
			status = B_BAD_DATA;
			break;
		}

		cluster->current = point;
		cluster->boot_point = point;
		cluster->boot_command = command;
		cluster->last_change = system_time();
		// the second P-state field is written if the boot loader had it
		// follow the first (m1n1 writes both on these chips, and clears
		// the second for kernels that leave it alone)
		cluster->write_second_field = secondLevel == wantedLevel;

		// never faster than found, unless the settings say how fast; and
		// never a turbo-mode point
		cluster->ceiling = point;
		if (maxHertz != 0) {
			cluster->ceiling = apple_cpufreq_fastest_point(&cluster->info,
				maxHertz);
		} else if (cluster->info.points[point].turbo) {
			cluster->ceiling = apple_cpufreq_fastest_point(&cluster->info, 0);
		}

		const apple_cpufreq_cluster& info = cluster->info;
		dprintf("apple cpufreq: cluster %" B_PRId32 " at %#" B_PRIx64 ": %d "
			"CPUs, %d points from %" B_PRIu32 " to %" B_PRIu32 " MHz, found "
			"at %" B_PRIu32 " MHz (P-state %" B_PRIu32 ", command %#" B_PRIx64
			", status %#" B_PRIx64 "), used up to %" B_PRIu32 " MHz%s\n", i,
			info.register_base, info.cpu_count, info.point_count,
			megahertz(cluster, 0), megahertz(cluster, info.point_count - 1),
			megahertz(cluster, point), currentLevel, command, hardwareStatus,
			megahertz(cluster, cluster->ceiling),
			cluster->write_second_field ? ", both P-state fields written"
				: "");
	}

	if (status != B_OK) {
		unmap_clusters();
		return status;
	}

	// every CPU starts by wanting what its cluster has (or may have)
	for (int32 i = 0; i < sCPUCount; i++) {
		Cluster* cluster = &sClusters[sCPUs[i].cluster];
		int32 point = cluster->current;
		if (point > cluster->ceiling)
			point = cluster->ceiling;
		sCPUs[i].wanted = point << POSITION_SHIFT;
	}

	add_debugger_command("apple_cpufreq", debug_apple_cpufreq,
		"The CPU clusters' P-states (Apple Silicon)");
	sDaemonRegistered = register_kernel_daemon(cluster_daemon, NULL, 2)
		== B_OK;
	return B_OK;
}


static void
uninit_apple_cluster()
{
	if (sDaemonRegistered)
		unregister_kernel_daemon(cluster_daemon, NULL);
	sDaemonRegistered = false;
	remove_debugger_command("apple_cpufreq", debug_apple_cpufreq);

	// back to where the boot loader left the clusters
	for (int32 i = 0; i < sClusterCount; i++) {
		Cluster* cluster = &sClusters[i];
		InterruptsSpinLocker locker(cluster->lock);
		cluster->ceiling = cluster->boot_point;
		for (int32 tries = 0; tries < 1000
				&& (read64(cluster, DVFS_CMD) & DVFS_CMD_BUSY) != 0; tries++) {
			spin(10);
		}
		if ((read64(cluster, DVFS_CMD) & DVFS_CMD_BUSY) == 0) {
			write64(cluster, DVFS_CMD,
				(cluster->boot_command & ~(uint64)DVFS_CMD_BUSY)
					| DVFS_CMD_SET);
			cluster->current = cluster->boot_point;
		}
	}

	unmap_clusters();
}


static status_t
std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
			return init_apple_cluster();

		case B_MODULE_UNINIT:
			uninit_apple_cluster();
			return B_OK;
	}

	return B_ERROR;
}


static cpufreq_module_info sAppleClusterModule = {
	{
		APPLE_CLUSTER_MODULE_NAME,
		0,
		std_ops,
	},

	1.0f,

	apple_cluster_set_scheduler_mode,

	apple_cluster_increase_performance,
	apple_cluster_decrease_performance,
};


module_info* modules[] = {
	(module_info*)&sAppleClusterModule,
	NULL
};
