/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	What starting a program costs a program that uses much memory: the time of
	the call, and that for writing to all of its memory afterwards, with the
	page faults of the system during both. This only measures.

	Usage: posix_spawn_cost_test [MB of memory [rounds]]
*/


#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>

#include <OS.h>


enum { NOTHING, SPAWN, SPAWN_ACTIONS, POPEN, SYSTEM, FORK, WAYS };
static const char* const kNames[] = {"(nothing)", "posix_spawn()",
	"posix_spawn(), file action", "popen()", "system()", "fork(), exec()"};
static const int kMaxRounds = 101;


static bool
start(int way, bigtime_t& _callTime)
{
	char* args[] = {(char*)"true", NULL};
	pid_t child = -1;
	int error = 0;
	const bigtime_t startTime = system_time();
	switch (way) {
		case SPAWN:
			error = posix_spawn(&child, "/bin/true", NULL, NULL, args, environ);
			break;
		case SPAWN_ACTIONS:
		{
			posix_spawn_file_actions_t actions;
			if (posix_spawn_file_actions_init(&actions) != 0)
				return false;
			error = posix_spawn_file_actions_adddup2(&actions, 1, 2);
			if (error == 0) {
				error = posix_spawn(&child, "/bin/true", &actions, NULL, args,
					environ);
			}
			posix_spawn_file_actions_destroy(&actions);
			break;
		}
		case POPEN:
		{
			FILE* file = popen("exec true", "r");
			_callTime = system_time() - startTime;
			return file != NULL && pclose(file) == 0;
		}
		case SYSTEM:
			error = system("exec true");
			break;
		case FORK:
			child = fork();
			if (child == 0) {
				execv("/bin/true", args);
				_exit(1);
			}
			break;
	}
	_callTime = system_time() - startTime;
	int status;
	if (way == NOTHING || way == SYSTEM)
		return error == 0;
	return error == 0 && child > 0 && waitpid(child, &status, 0) == child
		&& status == 0;
}


static int64
page_faults()
{
	system_info info;
	get_system_info(&info);
	return info.page_faults;
}


int
main(int argc, char** argv)
{
	const int megabytes = argc > 1 ? atoi(argv[1]) : 256;
	const int rounds = std::min(argc > 2 ? atoi(argv[2]) : 11, kMaxRounds);
	if (megabytes < 0 || (size_t)megabytes > SIZE_MAX / (1024 * 1024)
		|| rounds <= 0) {
		return 1;
	}
	const size_t size = (size_t)megabytes * 1024 * 1024;
	char* memory = NULL;
	if (size > 0) {
		memory = (char*)mmap(NULL, size, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (memory == MAP_FAILED) {
			printf("no memory\n");
			return 1;
		}
		memset(memory, 1, size);
	}

	static bigtime_t callTimes[WAYS][kMaxRounds];
	static bigtime_t writeTimes[WAYS][kMaxRounds];
	static int64 faults[WAYS][kMaxRounds];
	for (int round = 0; round < rounds; round++) {
		for (int way = 0; way < WAYS; way++) {
			const int64 faultsBefore = page_faults();
			if (!start(way, callTimes[way][round])) {
				fprintf(stderr, "%s failed\n", kNames[way]);
				return 1;
			}
			const bigtime_t startTime = system_time();
			for (size_t i = 0; i < size; i += B_PAGE_SIZE)
				memory[i]++;
			writeTimes[way][round] = system_time() - startTime;
			faults[way][round] = page_faults() - faultsBefore;
		}
	}

	printf("%zu MB, median (least, most) of %d\n", size / 1024 / 1024, rounds);
	for (int way = 0; way < WAYS; way++) {
		std::sort(callTimes[way], callTimes[way] + rounds);
		std::sort(writeTimes[way], writeTimes[way] + rounds);
		std::sort(faults[way], faults[way] + rounds);
		printf("%-27s call %6" B_PRId64 " us (%" B_PRId64 ", %" B_PRId64
			"), writing %7" B_PRId64 " us (%" B_PRId64 ", %" B_PRId64
			"), %6" B_PRId64 " faults\n", kNames[way],
			callTimes[way][rounds / 2], callTimes[way][0],
			callTimes[way][rounds - 1], writeTimes[way][rounds / 2],
			writeTimes[way][0], writeTimes[way][rounds - 1],
			faults[way][rounds / 2]);
	}
	return 0;
}
