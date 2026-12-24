/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	A program that has sent all it has to say (shutdown(SHUT_WR)) can still take
	its time to read the answer. The peer fills the receive buffer, and then
	sends a plain acknowledgement: it has read the last of what it was sent, and
	tells that it has room again. The connection has to survive this, and the
	whole answer has to arrive.
*/


#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <OS.h>


static const size_t kRequest = 60000;


static void
fail(const char* what)
{
	printf("FAILED: %s: %s\n", what, strerror(errno));
	exit(1);
}


int
main()
{
	alarm(60);

	int listener = socket(AF_INET, SOCK_STREAM, 0);
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t length = sizeof(address);
	if (bind(listener, (sockaddr*)&address, length) != 0
		|| listen(listener, 1) != 0)
		fail("listen");
	getsockname(listener, (sockaddr*)&address, &length);

	int client = socket(AF_INET, SOCK_STREAM, 0);
	int size = 32 * 1024;
	setsockopt(client, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
	if (connect(client, (sockaddr*)&address, sizeof(address)) != 0)
		fail("connect");
	int peer = accept(listener, NULL, NULL);
	if (peer < 0)
		fail("accept");
	timeval timeout = { 10, 0 };
	setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

	// the request, which is not read yet, and nothing after it
	static char data[128 * 1024];
	if (write(client, data, kRequest) != (ssize_t)kRequest)
		fail("write");
	if (shutdown(client, SHUT_WR) != 0)
		fail("shutdown");
	snooze(300000);

	// the answer: as much as fits
	fcntl(peer, F_SETFL, O_NONBLOCK);
	size_t sent = 0;
	for (int idle = 0; idle < 5;) {
		ssize_t bytes = write(peer, data, sizeof(data));
		if (bytes > 0) {
			sent += bytes;
			idle = 0;
		} else if (errno == EWOULDBLOCK) {
			idle++;
			snooze(100000);
		} else
			fail("write the answer");
	}

	// Reading the request opens the peer's window, which it tells with a plain
	// acknowledgement.
	size_t received = 0;
	while (received < kRequest) {
		ssize_t bytes = read(peer, data, sizeof(data));
		if (bytes <= 0)
			fail("read the request");
		received += bytes;
	}
	snooze(300000);
	close(peer);

	received = 0;
	ssize_t bytes;
	while ((bytes = read(client, data, sizeof(data))) > 0)
		received += bytes;
	if (bytes < 0)
		printf("read the answer: %s\n", strerror(errno));
	printf("%zu of %zu bytes of the answer arrived\n", received, sent);

	const bool passed = bytes == 0 && received == sent;
	printf("%s\n", passed ? "all passed" : "FAILED");
	return passed ? 0 : 1;
}
