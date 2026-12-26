/*
 * Distributed under the terms of the MIT License.
 */

// Regression tests for get_next_sem_info() and get_next_port_info().
// --bench also times ten complete listings at each size (microseconds).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
			exit(1); \
		} \
	} while (false)


static sem_id
next_sem(team_id team, int32& cookie)
{
	sem_info info;
	if (get_next_sem_info(team, &cookie, &info) != B_OK)
		return -1;
	CHECK(info.team == (team == B_CURRENT_TEAM ? getpid() : team));
	return info.sem;
}


static port_id
next_port(team_id team, int32& cookie)
{
	port_info info;
	if (get_next_port_info(team, &cookie, &info) != B_OK)
		return -1;
	CHECK(info.team == (team == B_CURRENT_TEAM ? getpid() : team));
	CHECK(info.capacity > 0);
	return info.port;
}


static void
check_positions()
{
	const int count = 32;
	sem_id sems[count];
	port_id ports[count];
	for (int i = 0; i < count; i++) {
		sems[i] = create_sem(0, "listed");
		ports[i] = create_port(1, "listed");
		CHECK(sems[i] >= 0 && ports[i] >= 0);
	}

	// Two independent cookies on different parts of the same list.
	int32 a = 0, b = 10, c = 0, d = 10;
	for (int i = 0; i < 20; i++) {
		CHECK(next_sem(B_CURRENT_TEAM, a) == sems[i]);
		CHECK(next_sem(getpid(), b) == sems[i + 10]);
		CHECK(next_port(B_CURRENT_TEAM, c) == ports[i]);
		CHECK(next_port(getpid(), d) == ports[i + 10]);
	}
	CHECK(a == 20 && b == 30 && c == 20 && d == 30);

	// An earlier entry disappears. The same ordinal now names a later item.
	CHECK(delete_sem(sems[1]) == B_OK);
	CHECK(close_port(ports[1]) == B_OK);
	CHECK(next_sem(getpid(), a) == sems[21]);
	CHECK(next_port(getpid(), c) == ports[21]);
	CHECK(delete_port(ports[1]) == B_OK);
	CHECK(delete_sem(sems[21]) == B_OK);
	CHECK(delete_port(ports[21]) == B_OK);
	CHECK(next_sem(getpid(), a) == sems[23]);
	CHECK(next_port(getpid(), c) == ports[23]);

	// Move cached entries to another team and back. Leave two to be
	// destroyed by team exit while they are still in the position caches.
	int pipes[2];
	CHECK(pipe(pipes) == 0);
	pid_t child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		close(pipes[1]);
		char ch;
		_exit(read(pipes[0], &ch, 1) == 0 ? 0 : 1);
	}

	close(pipes[0]);
	for (int i = 23; i <= 24; i++) {
		CHECK(set_sem_owner(sems[i], child) == B_OK);
		CHECK(set_port_owner(ports[i], child) == B_OK);
	}
	CHECK(next_sem(getpid(), a) == sems[26]);
	CHECK(next_port(getpid(), c) == ports[26]);
	a = c = 0;
	CHECK(next_sem(child, a) == sems[23]);
	CHECK(next_port(child, c) == ports[23]);
	CHECK(set_sem_owner(sems[23], getpid()) == B_OK);
	CHECK(set_port_owner(ports[23], getpid()) == B_OK);
	a = c = 0;
	CHECK(next_sem(child, a) == sems[24]);
	CHECK(next_port(child, c) == ports[24]);
	close(pipes[1]);
	int status;
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

	sem_info semInfo;
	port_info portInfo;
	CHECK(get_sem_info(sems[24], &semInfo) == B_BAD_SEM_ID);
	CHECK(get_port_info(ports[24], &portInfo) == B_BAD_PORT_ID);
	a = c = count - 4;
	CHECK(next_sem(getpid(), a) == sems[23]);
	CHECK(next_port(getpid(), c) == ports[23]);
	CHECK(next_sem(getpid(), a) < 0 && next_port(getpid(), c) < 0);
	for (int i = 0; i < count; i++) {
		if (i == 1 || i == 21 || i == 24)
			continue;
		CHECK(delete_sem(sems[i]) == B_OK);
		CHECK(delete_port(ports[i]) == B_OK);
	}
}


static void
list_objects(int count, int rounds)
{
	sem_id sems[2048];
	port_id ports[2048];
	for (int i = 0; i < count; i++) {
		sems[i] = create_sem(1, "benchmark");
		ports[i] = create_port(1, "benchmark");
		CHECK(sems[i] >= 0 && ports[i] >= 0);
	}

	team_id team = getpid();
	bigtime_t start = system_time();
	for (int i = 0; i < rounds; i++) {
		int32 cookie = 0;
		for (int j = 0; j < count; j++)
			CHECK(next_sem(team, cookie) == sems[j]);
		CHECK(next_sem(team, cookie) < 0 && cookie == count);
	}
	bigtime_t middle = system_time();
	for (int i = 0; i < rounds; i++) {
		int32 cookie = 0;
		for (int j = 0; j < count; j++)
			CHECK(next_port(team, cookie) == ports[j]);
		CHECK(next_port(team, cookie) < 0 && cookie == count);
	}
	printf("%d objects, %d rounds, sem %" B_PRId64 " us, port %" B_PRId64
		" us\n", count, rounds, middle - start, system_time() - middle);

	for (int i = 0; i < count; i++) {
		CHECK(delete_sem(sems[i]) == B_OK);
		CHECK(delete_port(ports[i]) == B_OK);
	}
}


int
main(int argc, char** argv)
{
	check_positions();
	list_objects(64, 1);
	if (argc == 2 && strcmp(argv[1], "--bench") == 0) {
		for (int n = 256; n <= 2048; n *= 2)
			list_objects(n, 10);
	}
	puts("PASS");
	return 0;
}
