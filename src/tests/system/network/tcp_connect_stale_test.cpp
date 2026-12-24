/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	connect() from an address and port that the server still has a connection
	for: in TIME_WAIT with its socket still open or already closed, half closed
	(FIN-WAIT-2), and reset. The server answers the SYN with an ACK for the old
	connection; the client has to reset that one and try again, and the server
	has to let the new one in. The client's socket was left dead instead: a
	blocking connect() hung for 75 s, a non-blocking one for ever.
*/


#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>


enum old_state {
	TIME_WAIT_OPEN,
	TIME_WAIT_CLOSED,
	HALF_CLOSED,
	RESET_OPEN,
	OLD_STATE_COUNT
};

static const char* const kNames[] = {
	"TIME_WAIT, socket open", "TIME_WAIT, socket closed",
	"FIN-WAIT-2, client gone", "reset, socket open"
};


static double
now()
{
	timespec time;
	clock_gettime(CLOCK_MONOTONIC, &time);
	return time.tv_sec + time.tv_nsec / 1e9;
}


static void
fail(const char* what)
{
	printf("FAILED: %s: %s\n", what, strerror(errno));
	exit(1);
}


static void
wait_for(int socket, short events)
{
	pollfd fd = { socket, events, 0 };
	if (poll(&fd, 1, 5000) != 1)
		fail("timeout waiting for the other end");
}


/*!	A socket bound to \a local, which is set on the first call. */
static int
client_socket(sockaddr_in& local)
{
	int client = socket(AF_INET, SOCK_STREAM, 0);
	int one = 1;
	setsockopt(client, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (client < 0 || bind(client, (sockaddr*)&local, sizeof(local)) != 0)
		fail("bind client");
	socklen_t length = sizeof(local);
	getsockname(client, (sockaddr*)&local, &length);
	return client;
}


static bool
test(old_state state, bool blocking)
{
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sockaddr_in local = address;

	int listener = socket(AF_INET, SOCK_STREAM, 0);
	socklen_t length = sizeof(address);
	if (listener < 0 || bind(listener, (sockaddr*)&address, length) != 0
		|| listen(listener, 8) != 0)
		fail("listen");
	getsockname(listener, (sockaddr*)&address, &length);

	// the old connection
	int client = client_socket(local);
	if (connect(client, (sockaddr*)&address, sizeof(address)) != 0)
		fail("first connect");
	int server = accept(listener, NULL, NULL);
	if (server < 0)
		fail("accept");

	char byte;
	linger reset = { 1, 0 };
	switch (state) {
		case TIME_WAIT_OPEN:
		case TIME_WAIT_CLOSED:
			shutdown(server, SHUT_WR);
			wait_for(client, POLLIN);
			close(client);
			wait_for(server, POLLIN);
			if (read(server, &byte, 1) != 0)
				fail("end of the old connection");
			if (state == TIME_WAIT_CLOSED)
				close(server);
			break;
		case HALF_CLOSED:
			// The client ends without the server learning of it: this needs a
			// lost packet, which loopback does not have. A server that never
			// gets the client's FIN looks the same.
			shutdown(server, SHUT_WR);
			wait_for(client, POLLIN);
			setsockopt(client, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
			close(client);
			break;
		default:
			setsockopt(client, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
			close(client);
			wait_for(server, POLLIN);
			break;
	}
	usleep(20000);

	// the new one from the same port
	client = client_socket(local);
	double start = now();
	int error = 0;
	if (blocking) {
		timeval timeout = { 5, 0 };
		setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
		if (connect(client, (sockaddr*)&address, sizeof(address)) != 0)
			error = errno;
	} else {
		fcntl(client, F_SETFL, O_NONBLOCK);
		if (connect(client, (sockaddr*)&address, sizeof(address)) != 0)
			error = errno;
		if (error == EINPROGRESS) {
			pollfd fd = { client, POLLOUT, 0 };
			if (poll(&fd, 1, 5000) == 1) {
				length = sizeof(error);
				getsockopt(client, SOL_SOCKET, SO_ERROR, &error, &length);
			} else
				error = ETIMEDOUT;
		}
	}
	double duration = now() - start;

	bool passed = error == 0 && duration < 0.9;
	if (passed) {
		wait_for(listener, POLLIN);
		int second = accept(listener, NULL, NULL);
		if (second < 0 || write(client, "x", 1) != 1)
			passed = false;
		else {
			wait_for(second, POLLIN);
			passed = read(second, &byte, 1) == 1 && byte == 'x';
		}
		close(second);
	}

	printf("%s: %s, %s connect(): %s after %.3f s\n",
		passed ? "ok" : "FAILED", kNames[state],
		blocking ? "blocking" : "non-blocking",
		error == 0 ? "connected" : strerror(error), duration);

	close(client);
	if (state != TIME_WAIT_CLOSED)
		close(server);
	close(listener);
	return passed;
}


int
main()
{
	alarm(60);

	bool passed = true;
	for (int state = 0; state < OLD_STATE_COUNT; state++) {
		passed &= test((old_state)state, true);
		passed &= test((old_state)state, false);
	}

	printf("%s\n", passed ? "all passed" : "FAILED");
	return passed ? 0 : 1;
}
