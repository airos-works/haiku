/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Children of posix_spawn() that are killed before their program runs.
	- Threads start programs, while another one kills every child it sees. Each
	  posix_spawn() must return, and each child it returned must be there for
	  waitpid().
	- Children are killed while a file action waits. The system must have its
	  memory back afterwards.

	Usage: posix_spawn_killed_test [seconds]
*/


#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


extern char** environ;

static const int kThreads = 6;
static const int kWaitingChildren = 100;
static const int64 kMaxLostPages = 5000;
	// about half of what the arguments of the waiting children need

static bigtime_t sEnd;
static int32 sSpawned;
static int32 sKilled;
static int32 sFailures;
static char sFifo[64];
static char sLargeArgument[200000];


static void
failed(const char* what, int error)
{
	if (atomic_add(&sFailures, 1) < 20)
		printf("FAILED: %s: %s\n", what, strerror(error));
}


static int
wait_for(pid_t child)
{
	int status = -1;
	pid_t result;
	while ((result = waitpid(child, &status, 0)) < 0 && errno == EINTR)
		;
	if (result != child)
		failed("waitpid", result < 0 ? errno : 0);
	return status;
}


static int
spawn(pid_t& child, const char* file, char* argument)
{
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_addopen(&actions, 5, file, O_RDONLY, 0);
	char* args[] = {(char*)"true", argument, NULL};
	const int error = posix_spawn(&child, "/bin/true", &actions, NULL, args,
		environ);
	posix_spawn_file_actions_destroy(&actions);
	return error;
}


static status_t
spawner(void*)
{
	while (system_time() < sEnd) {
		pid_t child;
		const int error = spawn(child, "/dev/null", NULL);
		if (error != 0) {
			failed("posix_spawn", error);
			continue;
		}
		atomic_add(&sSpawned, 1);
		if (wait_for(child) != 0)
			atomic_add(&sKilled, 1);
	}
	return B_OK;
}


static status_t
killer(void*)
{
	while (system_time() < sEnd) {
		int32 cookie = 0;
		team_info info;
		while (get_next_team_info(&cookie, &info) == B_OK) {
			if (info.parent == getpid() && info.team != getpid())
				kill(info.team, SIGKILL);
		}
	}
	return B_OK;
}


static status_t
waiting_spawner(void* data)
{
	return spawn(*(pid_t*)data, sFifo, sLargeArgument);
}


static int64
used_pages()
{
	system_info info;
	get_system_info(&info);
	return info.used_pages;
}


static void
kill_waiting_children()
{
	for (int i = 0; i < kWaitingChildren; i++) {
		pid_t child = -1;
		thread_id thread = spawn_thread(waiting_spawner, "waiting spawner",
			B_NORMAL_PRIORITY, &child);
		resume_thread(thread);

		const bigtime_t giveUp = system_time() + 10000000;
		bool found = false;
		while (!found && system_time() < giveUp) {
			snooze(1000);
			int32 cookie = 0;
			team_info info;
			while (get_next_team_info(&cookie, &info) == B_OK) {
				if (info.parent == getpid() && info.team != getpid()) {
					// let it get to its file action
					snooze(2000);
					kill(info.team, SIGKILL);
					found = true;
					break;
				}
			}
		}
		if (!found)
			failed("there is no child", 0);

		status_t error;
		while (wait_for_thread(thread, &error) == B_INTERRUPTED)
			;
		if (error != B_OK) {
			failed("posix_spawn", error);
			continue;
		}
		if (!WIFSIGNALED(wait_for(child)))
			failed("the child was not killed", 0);
	}
}


int
main(int argc, char** argv)
{
	const int seconds = argc > 1 ? atoi(argv[1]) : 5;
	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(seconds + 120);

	sEnd = system_time() + seconds * 1000000LL;
	thread_id threads[kThreads + 1];
	for (int i = 0; i <= kThreads; i++) {
		threads[i] = spawn_thread(i < kThreads ? spawner : killer,
			i < kThreads ? "spawner" : "killer", B_NORMAL_PRIORITY, NULL);
		resume_thread(threads[i]);
	}
	for (int i = 0; i <= kThreads; i++) {
		status_t result;
		while (wait_for_thread(threads[i], &result) == B_INTERRUPTED)
			;
	}
	printf("%" B_PRId32 " programs started, %" B_PRId32 " killed\n", sSpawned,
		sKilled);
	if (sKilled == 0)
		failed("none was killed", 0);

	snprintf(sFifo, sizeof(sFifo), "/tmp/spawn_killed_%" B_PRId32, getpid());
	if (mkfifo(sFifo, 0600) != 0)
		failed("mkfifo", errno);
	memset(sLargeArgument, 'a', sizeof(sLargeArgument) - 1);

	// the first ones fill the caches of the kernel
	kill_waiting_children();
	const int64 before = used_pages();
	kill_waiting_children();
	const int64 lost = used_pages() - before;
	unlink(sFifo);
	printf("%d children killed while they wait: %" B_PRId64 " pages more in "
		"use\n", kWaitingChildren, lost);
	if (lost > kMaxLostPages)
		failed("memory is missing", 0);

	int status;
	if (waitpid(-1, &status, WNOHANG) != -1 || errno != ECHILD)
		failed("there is a child left", 0);

	printf("%s\n", sFailures == 0 ? "PASSED" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
