/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	A server that is started again while connections of the one before are
	still open: with SO_REUSEADDR, bind() has to allow it, unless somebody
	listens on the port. It was refused until the last of them was gone.
*/


#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>


static bool sPassed = true;


static void
check(bool passed, const char* what)
{
	int error = errno;
	printf("%s: %s", passed ? "ok" : "FAILED", what);
	if (!passed) {
		printf(" (last error: %s)", strerror(error));
		sPassed = false;
	}
	printf("\n");
}


/*!	A listening socket on \a address, whose port is set on the first call. */
static int
start_server(sockaddr_in& address, bool reuse)
{
	int server = socket(AF_INET, SOCK_STREAM, 0);
	int one = 1;
	if (reuse)
		setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	socklen_t length = sizeof(address);
	if (bind(server, (sockaddr*)&address, length) != 0
		|| listen(server, 8) != 0) {
		int error = errno;
		close(server);
		errno = error;
		return -1;
	}
	getsockname(server, (sockaddr*)&address, &length);
	return server;
}


static bool
connect_to(int server, const sockaddr_in& address, int& client, int& accepted)
{
	sockaddr_in peer = address;
	peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	client = socket(AF_INET, SOCK_STREAM, 0);
	if (connect(client, (sockaddr*)&peer, sizeof(peer)) != 0)
		return false;
	accepted = accept(server, NULL, NULL);
	return accepted >= 0;
}


static bool
transfer(int from, int to)
{
	char byte = 0;
	return write(from, "x", 1) == 1 && read(to, &byte, 1) == 1 && byte == 'x';
}


static void
test(in_addr_t local, const char* name)
{
	printf("server on %s\n", name);

	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(local);

	int first = start_server(address, true);
	int client, accepted;
	if (first < 0 || !connect_to(first, address, client, accepted)) {
		check(false, "first server");
		return;
	}

	check(start_server(address, true) < 0 && errno == EADDRINUSE,
		"no second server while the first one listens");

	close(first);
	check(start_server(address, false) < 0 && errno == EADDRINUSE,
		"no second server without SO_REUSEADDR");

	int second = start_server(address, true);
	check(second >= 0, "second server while the old connection is open");
	if (second < 0)
		return;

	int newClient, newAccepted;
	check(connect_to(second, address, newClient, newAccepted)
		&& transfer(newClient, newAccepted), "new connection");
	check(transfer(client, accepted) && transfer(accepted, client),
		"the old connection still works");

	// the old connection is closing, but its client doesn't
	close(second);
	close(accepted);
	int third = start_server(address, true);
	check(third >= 0, "third server while the old connection is closing");

	close(third);
	close(client);
	close(newClient);
	close(newAccepted);
}


int
main()
{
	alarm(60);

	test(INADDR_ANY, "all addresses");
	test(INADDR_LOOPBACK, "127.0.0.1");

	// a port that is used by a connection which has not agreed to share it
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	int server = start_server(address, false);
	int client, accepted;
	if (server >= 0 && connect_to(server, address, client, accepted)) {
		close(server);
		check(start_server(address, true) < 0 && errno == EADDRINUSE,
			"no server on the port of a connection without SO_REUSEADDR");
		address.sin_addr.s_addr = htonl(INADDR_ANY);
		check(start_server(address, false) < 0 && errno == EADDRINUSE,
			"wildcard bind conflicts with the active connection");
		close(client);
		char byte;
		check(read(accepted, &byte, 1) == 0, "client closed the connection");
		close(accepted);
		server = start_server(address, false);
		check(server >= 0, "wildcard server can restart after both ends close");
		if (server >= 0)
			close(server);
	} else
		check(false, "server without SO_REUSEADDR");

	printf("%s\n", sPassed ? "all passed" : "FAILED");
	return sPassed ? 0 : 1;
}
