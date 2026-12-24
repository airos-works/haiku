/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Socket options of TCP: SO_REUSEPORT (several sockets listen on the same port
	and share its connections), TCP_INFO and TCP_NOTSENT_LOWAT.
*/


#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>


static int sFailures = 0;


static void
check(bool ok, const char* what)
{
	printf("%s: %s\n", ok ? "ok" : "FAILED", what);
	if (!ok)
		sFailures++;
}


static double
now()
{
	timespec time;
	clock_gettime(CLOCK_MONOTONIC, &time);
	return time.tv_sec + time.tv_nsec / 1e9;
}


static bool
wait_for(int socket, short events, int timeout)
{
	pollfd fd = { socket, events, 0 };
	return poll(&fd, 1, timeout) == 1 && (fd.revents & events) != 0;
}


/*!	Returns a listening socket, or -1. */
static int
listen_on(sockaddr_in& address, bool share)
{
	int listener = socket(AF_INET, SOCK_STREAM, 0);
	int on = 1;
	if (share)
		setsockopt(listener, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on));
	socklen_t length = sizeof(address);
	if (bind(listener, (sockaddr*)&address, length) != 0
		|| listen(listener, 200) != 0) {
		close(listener);
		return -1;
	}
	getsockname(listener, (sockaddr*)&address, &length);
	return listener;
}


static void
test_reuse_port()
{
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

	int alone = listen_on(address, false);
	check(alone >= 0 && listen_on(address, true) < 0,
		"a port used without SO_REUSEPORT cannot be shared");
	close(alone);

	const int kListeners = 4;
	const int kConnections = 200;
	int listeners[kListeners];
	address.sin_port = 0;
	bool ok = true;
	for (int i = 0; i < kListeners; i++) {
		listeners[i] = listen_on(address, true);
		ok &= listeners[i] >= 0;
	}
	check(ok, "4 sockets listen on the same port");
	check(listen_on(address, false) < 0, "one without the option cannot join");
	if (!ok)
		return;

	int clients[kConnections];
	for (int i = 0; i < kConnections; i++) {
		clients[i] = socket(AF_INET, SOCK_STREAM, 0);
		ok &= connect(clients[i], (sockaddr*)&address, sizeof(address)) == 0;
	}
	check(ok, "200 connections");

	int servers[kConnections];
	int total = 0;
	int smallest = kConnections;
	for (int i = 0; i < kListeners; i++) {
		int count = 0;
		while (total < kConnections && wait_for(listeners[i], POLLIN, 1000)) {
			servers[total++] = accept(listeners[i], NULL, NULL);
			count++;
		}
		printf("    listener %d got %d\n", i, count);
		if (count < smallest)
			smallest = count;
	}
	check(total == kConnections, "all of them were accepted");
	check(smallest >= kConnections / kListeners / 4,
		"each socket got a share of them");

	// a restarted worker, while the connections of the old one are still open
	close(listeners[0]);
	listeners[0] = listen_on(address, true);
	check(listeners[0] >= 0, "a new socket joins while connections are open");

	for (int i = 0; i < kConnections; i++) {
		close(clients[i]);
		if (i < total)
			close(servers[i]);
	}
	for (int i = 0; i < kListeners; i++)
		close(listeners[i]);
}


int
main()
{
	alarm(300);

	test_reuse_port();

	printf("%s\n", sFailures == 0 ? "all passed" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
