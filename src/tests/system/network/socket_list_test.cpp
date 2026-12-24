/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The list of all sockets, as netstat reads it. Each entry was looked for
	from the start of the list, so that reading it took 20 s with 20,000
	sockets, and nobody could open or close a socket meanwhile.
	Checks that all sockets that exist the whole time are listed, once each,
	while others come and go, and that the time grows with their number only.
*/


#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <OS.h>

#include <net_stat.h>
#include <syscalls.h>


static volatile bool sQuit;


static void*
open_and_close(void*)
{
	while (!sQuit) {
		int sockets[16];
		for (int i = 0; i < 16; i++)
			sockets[i] = socket(AF_INET, SOCK_DGRAM, 0);
		for (int i = 0; i < 16; i++)
			close(sockets[i]);
	}
	return NULL;
}


/*!	Reads the list \a rounds times, and returns the time per entry in us. */
static double
read_list(int expected, int rounds, bool& passed)
{
	team_id team = getpid();
	bigtime_t start = system_time();
	int64 entries = 0;

	for (int round = 0; round < rounds; round++) {
		uint32 cookie = 0;
		int count = 0;
		net_stat stat;
		while (_kern_get_next_socket_stat(-1, &cookie, &stat) == B_OK) {
			entries++;
			if (stat.owner == team && stat.type == SOCK_STREAM)
				count++;
		}
		if (count != expected) {
			printf("FAILED: %d of %d sockets listed\n", count, expected);
			passed = false;
			break;
		}
	}

	return (double)(system_time() - start) / entries;
}


int
main(int argc, char** argv)
{
	alarm(300);

	int few = 500;
	int many = argc > 1 ? atoi(argv[1]) : 8000;
	rlimit limit;
	getrlimit(RLIMIT_NOFILE, &limit);
	limit.rlim_cur = (rlim_t)many + 64;
	if (setrlimit(RLIMIT_NOFILE, &limit) != 0) {
		printf("FAILED: setrlimit: %s\n", strerror(errno));
		return 1;
	}

	bool passed = true;
	int count = 0;
	double times[2];
	for (int i = 0; i < 2; i++) {
		for (; count < (i == 0 ? few : many); count++) {
			if (socket(AF_INET, SOCK_STREAM, 0) < 0) {
				printf("FAILED: socket %d: %s\n", count, strerror(errno));
				return 1;
			}
		}
		times[i] = read_list(count, i == 0 ? 20 : 3, passed);
		printf("%d sockets: %.2f us each\n", count, times[i]);
	}
	if (times[1] > 4 * times[0] || times[1] > 50) {
		printf("FAILED: a socket takes longer when there are many\n");
		passed = false;
	}

	pthread_t threads[4];
	for (int i = 0; i < 4; i++)
		pthread_create(&threads[i], NULL, open_and_close, NULL);
	read_list(count, 10, passed);
	sQuit = true;
	for (int i = 0; i < 4; i++)
		pthread_join(threads[i], NULL);

	// one family only
	uint32 cookie = 0;
	net_stat stat;
	int listed = 0;
	while (_kern_get_next_socket_stat(AF_INET, &cookie, &stat) == B_OK) {
		if (stat.family != AF_INET) {
			printf("FAILED: asked for AF_INET, got family %d\n", stat.family);
			passed = false;
			break;
		}
		if (stat.owner == getpid())
			listed++;
	}
	if (listed != count) {
		printf("FAILED: %d of %d AF_INET sockets listed\n", listed, count);
		passed = false;
	}

	printf("%s\n", passed ? "all passed" : "FAILED");
	return passed ? 0 : 1;
}
