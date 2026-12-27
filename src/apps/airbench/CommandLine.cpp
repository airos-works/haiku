/*
 * Distributed under the terms of the MIT License.
 */
#include "Bench.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static int
usage(int status)
{
	fprintf(status == 0 ? stdout : stderr,
		"Usage: airbench [--quick] [--threads 1..32] [--test ID] [--json]\n"
		"       airbench --list\n");
	return status;
}


int
main(int argc, char** argv)
{
	BenchRun run;
	int only = -1;
	bool json = false;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--quick") == 0)
			run.quick = true;
		else if (strcmp(argv[i], "--json") == 0)
			json = true;
		else if (strcmp(argv[i], "--help") == 0)
			return usage(0);
		else if (strcmp(argv[i], "--list") == 0) {
			for (int j = 0; j < kCount; j++)
				printf("%-12s %s\n", kWorkloads[j].id, kWorkloads[j].name);
			return 0;
		} else if (strcmp(argv[i], "--threads") == 0 && i + 1 < argc) {
			char* end;
			long count = strtol(argv[++i], &end, 10);
			if (*end != 0 || count < 1 || count > 32)
				return usage(2);
			run.workers = count;
		} else if (strcmp(argv[i], "--test") == 0 && i + 1 < argc) {
			i++;
			only = 0;
			while (only < kCount && strcmp(argv[i], kWorkloads[only].id) != 0)
				only++;
			if (only == kCount)
				return usage(2);
		} else
			return usage(2);
	}

	if (Measure(run, only) != B_OK) {
		int failed = only >= 0 ? only : (int)run.results.size();
		fprintf(stderr, "airBench failed at %s\n", kWorkloads[failed].id);
		return 1;
	}
	if (json)
		fputs(run.JSON().c_str(), stdout);
	else {
		printf("airBench 1   %s   %s   %u CPUs   %u workers   %s\n",
			run.arch.c_str(), run.cpu.c_str(), run.cpus, run.workers, run.revision.c_str());
		printf("%-26s %12s %12s   %s\n", "Workload", "Median", "MAD", "Unit");
		for (const Result& r : run.results) {
			const Workload& w = kWorkloads[r.index];
			printf("%-26s %12.3f %12.3f   %s\n", w.name, r.median, r.mad, w.unit);
		}
	}
	return fflush(stdout) == 0 && !ferror(stdout) ? 0 : 1;
}
