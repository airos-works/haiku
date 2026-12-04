/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The processors' cycle and instruction counts of a program, a thread,
	a team or each CPU (the kernel's cpu_counters subsystem: Apple
	Silicon's performance monitor so far).

	pmcstat command [arguments]	runs the command, then prints what it and
								the teams it started counted
	pmcstat -p team | -t thread	prints what a team or thread counted while
								counting was on
	pmcstat -s seconds			counts that long, prints each CPU's figures
	pmcstat -i					says what there is
	pmcstat -1 | -0				switches counting on (for the -p and -t
								figures) or off again
*/


#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <OS.h>
#include <image.h>

#include <cpu_counters_defs.h>
#include <generic_syscall_defs.h>
#include <syscalls.h>


extern const char* __progname;


static status_t
counters_call(uint32 function, void* buffer, size_t size)
{
	return _kern_generic_syscall(CPU_COUNTERS_SYSCALLS, function, buffer,
		size);
}


static bool
available(cpu_counters_info& info)
{
	uint32 version = CPU_COUNTERS_VERSION;
	if (_kern_generic_syscall(CPU_COUNTERS_SYSCALLS, B_SYSCALL_INFO,
			&version, sizeof(version)) != B_OK
		|| counters_call(CPU_COUNTERS_GET_INFO, &info, sizeof(info))
			!= B_OK) {
		fprintf(stderr, "%s: this machine's processors have no performance "
			"counters the kernel knows\n", __progname);
		return false;
	}
	return true;
}


static void
print_number(const char* label, uint64 value)
{
	// thousands apart, to be read
	char digits[32];
	snprintf(digits, sizeof(digits), "%llu", (unsigned long long)value);
	char grouped[48];
	size_t length = strlen(digits);
	size_t out = 0;
	for (size_t i = 0; i < length; i++) {
		if (i > 0 && (length - i) % 3 == 0)
			grouped[out++] = ',';
		grouped[out++] = digits[i];
	}
	grouped[out] = '\0';
	printf("%22s  %s\n", grouped, label);
}


static void
print_counts(const cpu_counter_values& counts, bigtime_t cpuTime,
	bigtime_t elapsed)
{
	uint64 cycles = counts.values[CPU_COUNTER_CYCLES];
	uint64 instructions = counts.values[CPU_COUNTER_INSTRUCTIONS];
	uint64 eCycles = counts.values[CPU_COUNTER_EFFICIENCY_CYCLES];
	uint64 eInstructions = counts.values[CPU_COUNTER_EFFICIENCY_INSTRUCTIONS];

	print_number("cycles", cycles);
	print_number("instructions", instructions);
	if (cycles > 0)
		printf("%22.3f  instructions a cycle\n", (double)instructions / cycles);
	if (eCycles > 0 || eInstructions > 0) {
		uint64 pCycles = cycles - eCycles;
		uint64 pInstructions = instructions - eInstructions;
		printf("  performance cores: %llu cycles, %llu instructions",
			(unsigned long long)pCycles, (unsigned long long)pInstructions);
		if (pCycles > 0)
			printf(", %.3f a cycle", (double)pInstructions / pCycles);
		printf("\n  efficiency cores:  %llu cycles, %llu instructions",
			(unsigned long long)eCycles, (unsigned long long)eInstructions);
		if (eCycles > 0)
			printf(", %.3f a cycle", (double)eInstructions / eCycles);
		printf("\n");
	}
	if (cpuTime > 0) {
		printf("%22.3f  s processor time (%.2f GHz on average)\n",
			cpuTime / 1000000.0, cycles / (cpuTime * 1000.0));
	}
	if (elapsed > 0)
		printf("%22.3f  s elapsed\n", elapsed / 1000000.0);
}


static int
run_command(int argc, const char** argv)
{
	if (counters_call(CPU_COUNTERS_START, NULL, 0) != B_OK) {
		fprintf(stderr, "%s: could not start counting\n", __progname);
		return 1;
	}

	cpu_counters_request before;
	memset(&before, 0, sizeof(before));
	before.id = -1;
	counters_call(CPU_COUNTERS_GET_CHILDREN, &before, sizeof(before));
	team_usage_info usageBefore;
	get_team_usage_info(B_CURRENT_TEAM, B_TEAM_USAGE_CHILDREN, &usageBefore);

	bigtime_t start = system_time();
	thread_id thread = load_image(argc, argv, (const char**)environ);
	if (thread < 0) {
		fprintf(stderr, "%s: %s: %s\n", __progname, argv[0],
			strerror(thread));
		counters_call(CPU_COUNTERS_STOP, NULL, 0);
		return 1;
	}
	resume_thread(thread);
	status_t result = B_OK;
	status_t status;
	do {
		status = wait_for_thread(thread, &result);
	} while (status == B_INTERRUPTED);
	bigtime_t elapsed = system_time() - start;

	// the team is gone once its main thread is: wait_for_child() too
	cpu_counters_request after;
	memset(&after, 0, sizeof(after));
	after.id = -1;
	for (int i = 0; i < 100; i++) {
		counters_call(CPU_COUNTERS_GET_CHILDREN, &after, sizeof(after));
		if (memcmp(&after.counts, &before.counts, sizeof(after.counts)) != 0)
			break;
		snooze(1000);
	}
	team_usage_info usageAfter;
	get_team_usage_info(B_CURRENT_TEAM, B_TEAM_USAGE_CHILDREN, &usageAfter);
	counters_call(CPU_COUNTERS_STOP, NULL, 0);

	cpu_counter_values counts;
	for (int i = 0; i < CPU_COUNTER_COUNT; i++)
		counts.values[i] = after.counts.values[i] - before.counts.values[i];
	bigtime_t cpuTime = usageAfter.user_time + usageAfter.kernel_time
		- usageBefore.user_time - usageBefore.kernel_time;

	fflush(stdout);
	printf("%s:\n", argv[0]);
	print_counts(counts, cpuTime, elapsed);
	return status == B_OK ? (int)result : 1;
}


static int
print_one(bool team, int32 id)
{
	cpu_counters_request request;
	memset(&request, 0, sizeof(request));
	request.id = id;
	status_t status = counters_call(team ? CPU_COUNTERS_GET_TEAM
		: CPU_COUNTERS_GET_THREAD, &request, sizeof(request));
	if (status != B_OK) {
		fprintf(stderr, "%s: %s %" B_PRId32 ": %s\n", __progname,
			team ? "team" : "thread", id, strerror(status));
		return 1;
	}
	printf("%s %" B_PRId32 " (while counting was on):\n",
		team ? "team" : "thread", id);
	print_counts(request.counts, 0, 0);
	return 0;
}


static int
print_cpus(const cpu_counters_info& info, double seconds)
{
	uint32 count = info.cpu_count;
	cpu_counter_values* before = new cpu_counter_values[count];
	cpu_counter_values* after = new cpu_counter_values[count];
	cpu_counters_cpus request;

	if (counters_call(CPU_COUNTERS_START, NULL, 0) != B_OK)
		return 1;
	request.count = count;
	request.cpus = before;
	counters_call(CPU_COUNTERS_GET_CPUS, &request, sizeof(request));
	bigtime_t start = system_time();
	snooze((bigtime_t)(seconds * 1000000));
	request.count = count;
	request.cpus = after;
	counters_call(CPU_COUNTERS_GET_CPUS, &request, sizeof(request));
	bigtime_t elapsed = system_time() - start;
	// (the kind of each CPU is known once counting started)
	cpu_counters_info now;
	counters_call(CPU_COUNTERS_GET_INFO, &now, sizeof(now));
	counters_call(CPU_COUNTERS_STOP, NULL, 0);

	printf("%.3f s, each CPU's threads (idle threads too):\n",
		elapsed / 1000000.0);
	printf("CPU  kind              cycles        instructions   IPC   "
		"busy GHz\n");
	for (uint32 i = 0; i < count; i++) {
		uint64 cycles = after[i].values[CPU_COUNTER_CYCLES]
			- before[i].values[CPU_COUNTER_CYCLES];
		uint64 instructions = after[i].values[CPU_COUNTER_INSTRUCTIONS]
			- before[i].values[CPU_COUNTER_INSTRUCTIONS];
		bool efficiency = i < 32 && (now.efficiency_cpus & (1u << i)) != 0;
		printf("%3" B_PRIu32 "  %-11s %18llu %18llu %6.3f %8.3f\n", i,
			efficiency ? "efficiency" : "performance",
			(unsigned long long)cycles, (unsigned long long)instructions,
			cycles > 0 ? (double)instructions / cycles : 0.0,
			cycles / (elapsed * 1000.0));
	}
	printf("(\"busy GHz\": cycles over the time; a core in WFI counts "
		"none)\n");
	delete[] before;
	delete[] after;
	return 0;
}


static void
usage()
{
	fprintf(stderr, "usage: %s command [arguments]\n"
		"       %s -p team | -t thread\n"
		"       %s -s seconds\n"
		"       %s -i | -1 | -0\n"
		"The processors' cycle and instruction counts: of a command and the "
		"teams it\nstarts, of a team or a thread while counting is on (-1 "
		"switches it on,\n-0 off again), of each CPU over some seconds.\n",
		__progname, __progname, __progname, __progname);
}


int
main(int argc, const char** argv)
{
	if (argc < 2) {
		usage();
		return 1;
	}
	cpu_counters_info info;
	if (argv[1][0] != '-') {
		if (!available(info))
			return 1;
		return run_command(argc - 1, argv + 1);
	}

	const char* option = argv[1];
	if (strcmp(option, "-h") == 0 || strcmp(option, "--help") == 0) {
		usage();
		return 0;
	}
	if (!available(info))
		return 1;
	if (strcmp(option, "-i") == 0) {
		printf("%s: %" B_PRIu32 " CPUs, counting %s (%" B_PRIu32
			" users)\n", info.name, info.cpu_count,
			info.users > 0 ? "on" : "off", info.users);
		if (info.sampling) {
			printf("sampling for the profiler (profile -e): %" B_PRIu64
				" samples so far\n", info.overflows);
		}
		return 0;
	}
	if (strcmp(option, "-T") == 0 && argc >= 4) {
		// the lab's test of the overflow interrupt: -T preset spin [counter]
		cpu_counters_sampling_test test;
		memset(&test, 0, sizeof(test));
		test.preset = strtoull(argv[2], NULL, 0);
		test.spin = strtoull(argv[3], NULL, 0);
		test.counter = argc > 4 ? atoi(argv[4]) : 0;
		status_t status = counters_call(CPU_COUNTERS_TEST_SAMPLING, &test,
			sizeof(test));
		if (status != B_OK) {
			fprintf(stderr, "test: %s\n", strerror(status));
			return 1;
		}
		printf("PMCR0 armed %#llx after %#llx, PMSR after %#llx, counter "
			"armed %#llx after %#llx, interrupts %llu\n",
			(unsigned long long)test.control_armed,
			(unsigned long long)test.control_after,
			(unsigned long long)test.status_after,
			(unsigned long long)test.counter_armed,
			(unsigned long long)test.counter_after,
			(unsigned long long)test.interrupts);
		return 0;
	}
	if (strcmp(option, "-1") == 0)
		return counters_call(CPU_COUNTERS_START, NULL, 0) == B_OK ? 0 : 1;
	if (strcmp(option, "-0") == 0) {
		status_t status = counters_call(CPU_COUNTERS_STOP, NULL, 0);
		if (status != B_OK)
			fprintf(stderr, "%s: counting is off\n", __progname);
		return status == B_OK ? 0 : 1;
	}
	if ((strcmp(option, "-p") == 0 || strcmp(option, "-t") == 0) && argc == 3)
		return print_one(option[1] == 'p', strtol(argv[2], NULL, 0));
	if (strcmp(option, "-s") == 0 && argc == 3)
		return print_cpus(info, atof(argv[2]));
	usage();
	return 1;
}
