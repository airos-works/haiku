/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	connect() on a socket whose first connect() was refused. The second one
	used the route and the local address of the first: after an attempt on
	127.0.0.1, nothing else could be reached.

	Without arguments, the second address is one of this machine. With
	"ADDRESS PORT" it is that one, which should be on another machine.
*/


#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>


static bool
find_own_address(sockaddr_in& address)
{
	ifaddrs* list;
	if (getifaddrs(&list) != 0)
		return false;

	bool found = false;
	for (ifaddrs* entry = list; entry != NULL && !found;
			entry = entry->ifa_next) {
		if (entry->ifa_addr == NULL || entry->ifa_addr->sa_family != AF_INET
			|| (entry->ifa_flags & IFF_LOOPBACK) != 0)
			continue;
		address.sin_addr = ((sockaddr_in*)entry->ifa_addr)->sin_addr;
		found = address.sin_addr.s_addr != INADDR_ANY;
	}
	freeifaddrs(list);
	return found;
}


static void
fail(const char* what)
{
	printf("FAILED: %s: %s\n", what, strerror(errno));
	exit(1);
}


int
main(int argc, char** argv)
{
	alarm(60);

	sockaddr_in address = {};
	address.sin_family = AF_INET;
	socklen_t length = sizeof(address);

	if (argc == 3) {
		inet_pton(AF_INET, argv[1], &address.sin_addr);
		address.sin_port = htons(atoi(argv[2]));
	} else {
		if (!find_own_address(address)) {
			printf("skipped: no network address\n");
			return 0;
		}
		int server = socket(AF_INET, SOCK_STREAM, 0);
		if (bind(server, (sockaddr*)&address, length) != 0
			|| listen(server, 8) != 0)
			fail("listen");
		getsockname(server, (sockaddr*)&address, &length);
	}

	// a port of 127.0.0.1 nobody listens on
	sockaddr_in closed = {};
	closed.sin_family = AF_INET;
	closed.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	int unused = socket(AF_INET, SOCK_STREAM, 0);
	if (bind(unused, (sockaddr*)&closed, length) != 0)
		fail("bind");
	getsockname(unused, (sockaddr*)&closed, &length);

	int client = socket(AF_INET, SOCK_STREAM, 0);
	timeval timeout = { 5, 0 };
	setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
	if (connect(client, (sockaddr*)&closed, sizeof(closed)) == 0
		|| errno != ECONNREFUSED)
		fail("connect() to a closed port");
	if (connect(client, (sockaddr*)&address, sizeof(address)) != 0)
		fail("connect() to another address");

	sockaddr_in local = {};
	getsockname(client, (sockaddr*)&local, &length);
	printf("connected to %s", inet_ntoa(address.sin_addr));
	printf(" from %s\n", inet_ntoa(local.sin_addr));
	if (local.sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
		printf("FAILED: still has the local address of the first one\n");
		return 1;
	}

	// an address chosen with bind() stays
	int bound = socket(AF_INET, SOCK_STREAM, 0);
	sockaddr_in chosen = {};
	chosen.sin_family = AF_INET;
	chosen.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(bound, (sockaddr*)&chosen, sizeof(chosen)) != 0)
		fail("bind to 127.0.0.1");
	setsockopt(bound, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
	if (argc != 3 && connect(bound, (sockaddr*)&address, sizeof(address)) == 0) {
		getsockname(bound, (sockaddr*)&local, &length);
		if (local.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
			printf("FAILED: connect() changed an address set with bind()\n");
			return 1;
		}
	}

	// a socket whose connect() failed can still become a server
	for (int i = 0; i < 100; i++) {
		int server = socket(AF_INET, SOCK_STREAM, 0);
		sockaddr_in own = chosen;
		if (bind(server, (sockaddr*)&own, sizeof(own)) != 0)
			fail("bind the server");
		getsockname(server, (sockaddr*)&own, &length);
		if (connect(server, (sockaddr*)&closed, sizeof(closed)) == 0
			|| errno != ECONNREFUSED)
			fail("connect() of the server to a closed port");
		if (listen(server, 1) != 0)
			fail("listen() after a failed connect()");
		int other = socket(AF_INET, SOCK_STREAM, 0);
		if (connect(other, (sockaddr*)&own, sizeof(own)) != 0)
			fail("connect() to the server");
		int accepted = accept(server, NULL, NULL);
		if (accepted < 0)
			fail("accept");
		close(other);
		close(accepted);
		close(server);
	}

	printf("all passed\n");
	return 0;
}
