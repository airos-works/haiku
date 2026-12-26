/*
 * Distributed under the terms of the MIT License.
 */

// Run with --bench for five samples after 30,000 short-lived threads.
// Times are in microseconds for the entire batch. No timing threshold.
#define FD_SETSIZE 8192

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>
#include <syscalls.h>


#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
			exit(1); \
		} \
	} while (false)


static status_t
noop(void*)
{
	return B_OK;
}


static void
run_thread(thread_id id)
{
	status_t result;
	CHECK(resume_thread(id) == B_OK);
	CHECK(wait_for_thread(id, &result) == B_OK && result == B_OK);
}


static void
check_threads(int count, int samples)
{
	thread_id ids[512];
	for (int i = 0; i < count; i++) {
		ids[i] = spawn_thread(noop, "listed", B_NORMAL_PRIORITY, NULL);
		CHECK(ids[i] > 0);
	}

	thread_info info;
	for (int sample = 0; sample < samples; sample++) {
		bigtime_t start = system_time();
		for (int j = 0; j < 100; j++) {
			int32 cookie = 0;
			CHECK(get_next_thread_info(getpid(), &cookie, &info) == B_OK);
			CHECK(info.thread == find_thread(NULL));
			for (int i = 0; i < count; i++) {
				CHECK(get_next_thread_info(getpid(), &cookie, &info) == B_OK);
				CHECK(info.thread == ids[i]);
			}
			CHECK(get_next_thread_info(getpid(), &cookie, &info) != B_OK);
		}
		printf("threads %" B_PRId64 "\n", system_time() - start);
	}

	// Move the hint with a second reader, then remove the hinted thread.
	int32 first = ids[0];
	int32 second = 0;
	CHECK(get_next_thread_info(getpid(), &second, &info) == B_OK);
	CHECK(get_next_thread_info(getpid(), &first, &info) == B_OK);
	CHECK(info.thread == ids[1]);
	run_thread(ids[1]);
	CHECK(get_next_thread_info(getpid(), &first, &info) == B_OK);
	CHECK(info.thread == ids[2]);
	CHECK(get_next_thread_info(getpid(), &second, &info) == B_OK);
	CHECK(info.thread == ids[0]);
	for (int i = 0; i < count; i++) {
		if (i != 1)
			run_thread(ids[i]);
	}
}


static void
check_teams()
{
	int32 cookie = 0;
	team_id last = 0;
	team_info info;
	bool found = false;
	while (get_next_team_info(&cookie, &info) == B_OK) {
		CHECK(info.team > last);
		last = info.team;
		if (info.team == getpid())
			found = true;
	}
	CHECK(found);
}


static void
check_descriptors(int reader, int writer, const char* self)
{
	int hole = dup(writer);
	CHECK(hole >= 0);
	CHECK(close(hole) == 0);
	CHECK(fcntl(writer, F_DUPFD_CLOEXEC, 300) == 300);
	CHECK(fcntl(300, F_GETFD) == FD_CLOEXEC);
	CHECK(dup(reader) == hole);
	CHECK(dup2(writer, 301) == 301);
	CHECK(_kern_close_range(301, 400, CLOSE_RANGE_CLOEXEC) == B_OK);
	CHECK(fcntl(301, F_GETFD) == FD_CLOEXEC);

	pid_t child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		execl(self, self, "--child", NULL);
		_exit(2);
	}
	int status;
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

	CHECK(_kern_close_range(300, 301, 0) == B_OK);
	CHECK(fcntl(300, F_GETFD) == -1 && errno == EBADF);
	CHECK(fcntl(301, F_GETFD) == -1 && errno == EBADF);
	CHECK(close(hole) == 0);

	struct rlimit limit = { 256, 8192 };
	CHECK(setrlimit(RLIMIT_NOFILE, &limit) == 0);
	limit.rlim_cur = 8192;
	CHECK(setrlimit(RLIMIT_NOFILE, &limit) == 0);
	CHECK(dup2(writer, 8190) == 8190);

	fd_set reads, writes;
	FD_ZERO(&reads);
	FD_ZERO(&writes);
	FD_SET(reader, &reads);
	FD_SET(8191, &reads); // outside nfds, even though in the same word
	FD_SET(8190, &writes);
	struct timeval timeout = { 0, 0 };
	CHECK(select(8191, &reads, &writes, NULL, &timeout) == 1);
	CHECK(!FD_ISSET(reader, &reads) && FD_ISSET(8190, &writes));

	FD_SET(8191, &reads);
	CHECK(select(8192, &reads, NULL, NULL, &timeout) == -1 && errno == EBADF);
	CHECK(write(writer, "x", 1) == 1);
	FD_ZERO(&reads);
	for (int i = 30; i < 64; i++) {
		CHECK(dup2(reader, i) == i);
		FD_SET(i, &reads);
	}
	CHECK(select(64, &reads, NULL, NULL, &timeout) == 34);
	for (int i = 30; i < 64; i++)
		CHECK(FD_ISSET(i, &reads));
	CHECK(_kern_close_range(30, 63, 0) == B_OK);
	CHECK(dup(writer) == hole);
	CHECK(close(hole) == 0);
}


static void
benchmark(int writer)
{
	for (int i = 0; i < 5; i++) {
		bigtime_t start = system_time();
		for (int j = 0; j < 200; j++)
			check_teams();
		printf("teams %" B_PRId64 "\n", system_time() - start);

		start = system_time();
		for (int j = 0; j < 2000; j++) {
			fd_set writes;
			FD_ZERO(&writes);
			FD_SET(8190, &writes);
			struct timeval timeout = { 0, 0 };
			CHECK(select(8191, NULL, &writes, NULL, &timeout) == 1);
			CHECK(FD_ISSET(8190, &writes));
		}
		printf("select %" B_PRId64 "\n", system_time() - start);

		start = system_time();
		for (int j = 0; j < 1000; j++)
			CHECK(_kern_close_range(128, 8189, 0) == B_OK);
		printf("close %" B_PRId64 "\n", system_time() - start);

		int fds[4096];
		start = system_time();
		for (int j = 0; j < 4096; j++) {
			fds[j] = dup(writer);
			CHECK(fds[j] >= 0);
		}
		printf("dup %" B_PRId64 "\n", system_time() - start);
		for (int j = 0; j < 4096; j++)
			CHECK(close(fds[j]) == 0);
	}
}


int
main(int argc, char** argv)
{
	if (argc == 2 && strcmp(argv[1], "--child") == 0) {
		CHECK(fcntl(300, F_GETFD) == -1 && errno == EBADF);
		CHECK(fcntl(301, F_GETFD) == -1 && errno == EBADF);
		return 0;
	}

	bool measure = argc == 2 && strcmp(argv[1], "--bench") == 0;
	if (measure) {
		for (int i = 0; i < 30000; i++)
			run_thread(spawn_thread(noop, "churn", B_NORMAL_PRIORITY, NULL));
	}

	struct rlimit limit = { 8192, 8192 };
	CHECK(setrlimit(RLIMIT_NOFILE, &limit) == 0);
	int pipeFDs[2];
	CHECK(pipe(pipeFDs) == 0);
	check_descriptors(pipeFDs[0], pipeFDs[1], argv[0]);
	check_teams();
	if (measure)
		benchmark(pipeFDs[1]);
	check_threads(measure ? 512 : 16, measure ? 5 : 1);
	puts("PASS");
	return 0;
}
