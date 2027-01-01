/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Many threads start programs, some of which don't exist, while others open
	and close files, map and unmap memory, and set environment variables. Each
	program must get its own arguments and exactly the files meant for it, and
	each thread its own child.

	Usage: posix_spawn_stress_test [seconds [threads]]
*/


#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>
#include <image.h>


static const int kMaxThreads = 64;

static char sProgram[B_PATH_NAME_LENGTH];
static bigtime_t sEnd;
static int32 sSpawned;
static int32 sNotFound;
static int32 sFailures;
static int32 sChildSignals;


static void
failed(const char* what, int error)
{
	if (atomic_add(&sFailures, 1) < 20)
		printf("FAILED: %s: %s\n", what, strerror(error));
}


static int
child(const char* token)
{
	// Only 0 to 2 may be open.
	int extra = 0;
	for (int fd = 3; fd < 400; fd++) {
		if (fcntl(fd, F_GETFD) != -1)
			extra++;
	}
	printf("%s %d %s", token, extra, getenv("SPAWN_TOKEN"));
	fflush(stdout);
	return 7;
}


static status_t
spawner(void* data)
{
	const int index = (int)(addr_t)data;
	for (int round = 0; system_time() < sEnd; round++) {
		int fds[2];
		if (pipe2(fds, O_CLOEXEC) != 0) {
			failed("pipe2", errno);
			return B_ERROR;
		}

		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
		posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
		posix_spawn_file_actions_adddup2(&actions, fds[1], 1);
		posix_spawnattr_t attributes;
		posix_spawnattr_init(&attributes);
		if (round % 3 == 0)
			posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);

		char token[64];
		snprintf(token, sizeof(token), "%d-%d", index, round);
		char variable[80];
		snprintf(variable, sizeof(variable), "SPAWN_TOKEN=%s", token);
		char* args[] = {sProgram, (char*)"--child", token, NULL};
		char* environment[] = {variable, NULL};

		const bool missing = round % 5 == 4;
		pid_t pid = -1;
		int error = posix_spawn(&pid, missing ? "/missing/program" : sProgram,
			&actions, &attributes, args, environment);
		posix_spawn_file_actions_destroy(&actions);
		posix_spawnattr_destroy(&attributes);
		close(fds[1]);

		if (missing) {
			if (error != ENOENT)
				failed("a missing program was started", error);
			atomic_add(&sNotFound, 1);
			close(fds[0]);
			continue;
		}
		if (error != 0) {
			failed("posix_spawn", error);
			close(fds[0]);
			continue;
		}

		char text[256];
		size_t length = 0;
		while (length < sizeof(text) - 1) {
			ssize_t bytes = read(fds[0], text + length,
				sizeof(text) - 1 - length);
			if (bytes < 0 && errno == EINTR)
				continue;
			if (bytes <= 0)
				break;
			length += bytes;
		}
		text[length] = '\0';
		close(fds[0]);

		char expected[256];
		snprintf(expected, sizeof(expected), "%s 0 %s", token, token);
		if (strcmp(text, expected) != 0) {
			printf("got \"%s\" instead of \"%s\"\n", text, expected);
			failed("wrong output", 0);
		}

		int status = -1;
		pid_t result;
		while ((result = waitpid(pid, &status, 0)) < 0 && errno == EINTR)
			;
		if (result != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 7) {
			printf("status %x\n", status);
			failed("waitpid", result < 0 ? errno : 0);
		}
		atomic_add(&sSpawned, 1);
	}
	return B_OK;
}


static status_t
opener(void*)
{
	while (system_time() < sEnd) {
		int fds[8];
		for (int i = 0; i < 8; i++)
			fds[i] = open("/bin/sh", O_RDONLY | O_CLOEXEC);
		for (int i = 0; i < 8; i++)
			close(fds[i]);
	}
	return B_OK;
}


static status_t
mapper(void*)
{
	while (system_time() < sEnd) {
		const size_t size = 16 * B_PAGE_SIZE;
		char* memory = (char*)mmap(NULL, size, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (memory == MAP_FAILED) {
			failed("mmap", errno);
			return B_ERROR;
		}
		memset(memory, 1, size);
		munmap(memory, size);
	}
	return B_OK;
}


static status_t
environment_setter(void*)
{
	for (int i = 0; system_time() < sEnd; i++) {
		char value[128];
		memset(value, 'a' + i % 26, sizeof(value));
		value[i % 127 + 1] = '\0';
		setenv("SPAWN_VARIABLE", value, 1);
		if (i % 7 == 0)
			unsetenv("SPAWN_VARIABLE");

		// and one with the environment that changes all the time
		if (i % 100 == 0) {
			char* args[] = {(char*)"true", NULL};
			pid_t pid;
			int error = posix_spawn(&pid, "/bin/true", NULL, NULL, args,
				environ);
			if (error != 0)
				failed("posix_spawn of true", error);
			else {
				int status;
				while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
					;
				if (status != 0)
					failed("true", 0);
			}
		}
	}
	return B_OK;
}


static void
child_signal(int)
{
	atomic_add(&sChildSignals, 1);
}


int
main(int argc, char** argv)
{
	if (argc > 2 && strcmp(argv[1], "--child") == 0)
		return child(argv[2]);

	const int seconds = argc > 1 ? atoi(argv[1]) : 10;
	const int threadCount = argc > 2 ? atoi(argv[2]) : 16;
	if (threadCount < 1 || threadCount > kMaxThreads)
		return 1;

	image_info image;
	int32 cookie = 0;
	while (get_next_image_info(0, &cookie, &image) == B_OK) {
		if (image.type == B_APP_IMAGE)
			strlcpy(sProgram, image.name, sizeof(sProgram));
	}

	// what this was started with is not our business
	for (int fd = 3; fd < 400; fd++)
		fcntl(fd, F_SETFD, FD_CLOEXEC);

	signal(SIGCHLD, child_signal);
	alarm(seconds + 60);

	sEnd = system_time() + seconds * 1000000LL;
	thread_id threads[kMaxThreads + 5];
	int count = 0;
	for (int i = 0; i < threadCount; i++) {
		threads[count++] = spawn_thread(spawner, "spawner", B_NORMAL_PRIORITY,
			(void*)(addr_t)i);
	}
	for (int i = 0; i < 2; i++) {
		threads[count++] = spawn_thread(opener, "opener", B_NORMAL_PRIORITY,
			NULL);
		threads[count++] = spawn_thread(mapper, "mapper", B_NORMAL_PRIORITY,
			NULL);
	}
	threads[count++] = spawn_thread(environment_setter, "setter",
		B_NORMAL_PRIORITY, NULL);
	for (int i = 0; i < count; i++)
		resume_thread(threads[i]);
	for (int i = 0; i < count; i++) {
		status_t result;
		while (wait_for_thread(threads[i], &result) == B_INTERRUPTED)
			;
	}

	int status;
	if (waitpid(-1, &status, WNOHANG) != -1 || errno != ECHILD)
		failed("there is a child left", 0);

	printf("%" B_PRId32 " programs started, %" B_PRId32 " not found, %" B_PRId32
		" SIGCHLD\n", sSpawned, sNotFound, sChildSignals);
	const bool good = sFailures == 0 && sSpawned > 0;
	printf("%s\n", good ? "PASSED" : "FAILED");
	return good ? 0 : 1;
}
