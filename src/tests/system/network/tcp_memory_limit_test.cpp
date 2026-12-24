/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The limit for the memory of all connections together. Many connections on
	127.0.0.1 are filled with as much as they take, while nobody reads. The
	memory they use must stay near an eighth of the machine's, a connection
	that is read has to go on meanwhile, and in the end all data has to arrive.

	tcp_memory_limit_test [CONNECTIONS [BUFFER_SIZE]]
*/


#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <OS.h>


static volatile bool sQuit;
static volatile bigtime_t sLongestWait;
static volatile int64 sTransferred;
static bool sPassed = true;


static void
fail(const char* what)
{
	printf("FAILED: %s: %s\n", what, strerror(errno));
	exit(1);
}


static int64
used_memory()
{
	system_info info;
	get_system_info(&info);
	return (int64)info.used_pages * B_PAGE_SIZE;
}


static void
connect_pair(int listener, const sockaddr_in& address, int* pair)
{
	pair[0] = socket(AF_INET, SOCK_STREAM, 0);
	if (pair[0] < 0
		|| connect(pair[0], (sockaddr*)&address, sizeof(address)) != 0)
		fail("connect");
	pair[1] = accept(listener, NULL, NULL);
	if (pair[1] < 0)
		fail("accept");
}


/*!	A connection that behaves: sends blocks, and reads each. */
static void*
ping_pong(void* _pair)
{
	int* pair = (int*)_pair;
	static char out[8192], in[8192];
	for (uint32 round = 0; !sQuit; round++) {
		bigtime_t start = system_time();
		memset(out, round, sizeof(out));
		if (write(pair[0], out, sizeof(out)) != (ssize_t)sizeof(out))
			fail("write to the connection that is read");
		size_t done = 0;
		while (done < sizeof(in)) {
			ssize_t bytes = read(pair[1], in + done, sizeof(in) - done);
			if (bytes <= 0)
				fail("read");
			done += bytes;
		}
		if (memcmp(in, out, sizeof(in)) != 0)
			fail("wrong data");
		sTransferred += done;
		bigtime_t time = system_time() - start;
		if (time > sLongestWait)
			sLongestWait = time;
		snooze(1000);
	}
	return NULL;
}


int
main(int argc, char** argv)
{
	alarm(300);

	int count = argc > 1 ? atoi(argv[1]) : 1000;
	int size = argc > 2 ? atoi(argv[2]) : 1024 * 1024;

	rlimit limit;
	getrlimit(RLIMIT_NOFILE, &limit);
	limit.rlim_cur = (rlim_t)count * 2 + 64;
	if (setrlimit(RLIMIT_NOFILE, &limit) != 0)
		fail("setrlimit");

	int listener = socket(AF_INET, SOCK_STREAM, 0);
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t length = sizeof(address);
	setsockopt(listener, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
	if (bind(listener, (sockaddr*)&address, length) != 0
		|| listen(listener, 64) != 0)
		fail("listen");
	getsockname(listener, (sockaddr*)&address, &length);

	int (*pairs)[2] = new int[count][2];
	int64* sent = new int64[count];
	for (int i = 0; i < count; i++) {
		connect_pair(listener, address, pairs[i]);
		setsockopt(pairs[i][0], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
		fcntl(pairs[i][0], F_SETFL, O_NONBLOCK);
		sent[i] = 0;
	}
	int good[2];
	connect_pair(listener, address, good);
	pthread_t thread;
	pthread_create(&thread, NULL, ping_pong, good);

	system_info info;
	get_system_info(&info);
	const int64 memory = (int64)info.max_pages * B_PAGE_SIZE;
	const int64 before = used_memory();

	static char block[65536];
	int64 total = 0;
	for (bool progress = true; progress;) {
		progress = false;
		for (int i = 0; i < count; i++) {
			ssize_t bytes = write(pairs[i][0], block, sizeof(block));
			if (bytes > 0) {
				sent[i] += bytes;
				total += bytes;
				progress = true;
			} else if (bytes < 0 && errno != EWOULDBLOCK)
				fail("write");
		}
		if (!progress) {
			// what is on its way still makes room
			snooze(200000);
			for (int i = 0; i < count && !progress; i++) {
				ssize_t bytes = write(pairs[i][0], block, sizeof(block));
				if (bytes > 0) {
					sent[i] += bytes;
					total += bytes;
					progress = true;
				}
			}
		}
	}
	snooze(1000000);

	const int64 used = used_memory() - before;
	printf("%d connections took %lld MB of data in %lld MB of memory; the "
		"machine has %lld MB\n", count, (long long)(total >> 20),
		(long long)(used >> 20), (long long)(memory >> 20));
	// every connection has a minimum: two queues of 64 KB
	if (used > memory / 8 + memory / 16 + count * 128 * 1024LL) {
		printf("FAILED: that is too much\n");
		sPassed = false;
	}

	// now they are read
	for (int i = 0; i < count; i++) {
		shutdown(pairs[i][0], SHUT_WR);
		timeval timeout = { 20, 0 };
		setsockopt(pairs[i][1], SOL_SOCKET, SO_RCVTIMEO, &timeout,
			sizeof(timeout));
		int64 received = 0;
		ssize_t bytes;
		while ((bytes = read(pairs[i][1], block, sizeof(block))) > 0)
			received += bytes;
		if (bytes < 0 || received != sent[i]) {
			printf("FAILED: connection %d: %lld of %lld bytes arrived: %s\n", i,
				(long long)received, (long long)sent[i],
				bytes < 0 ? strerror(errno) : "end");
			sPassed = false;
			break;
		}
		close(pairs[i][0]);
		close(pairs[i][1]);
	}

	sQuit = true;
	pthread_join(thread, NULL);
	printf("the connection that was read: %lld KB, longest wait %lld ms\n",
		(long long)(sTransferred >> 10), (long long)(sLongestWait / 1000));
	if (sLongestWait > 2000000) {
		printf("FAILED: it was held up\n");
		sPassed = false;
	}

	printf("%s\n", sPassed ? "all passed" : "FAILED");
	return sPassed ? 0 : 1;
}
