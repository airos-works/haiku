/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	What happens to data a program has written when it closes the connection
	before the peer has read it all. Two connections on 127.0.0.1 are filled and
	closed at the same time:
	- The peer of the first one reads slowly, for much longer than two minutes.
	  It has to get everything.
	- The peer of the second one reads nothing. After two minutes, the
	  connection gives up and tells the peer so with a reset.

	This takes about four minutes.
*/


#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <OS.h>


static const size_t kSize = 512 * 1024;
static const bigtime_t kReadTime = 200 * 1000000LL;
static bool sPassed = true;


static void
fail(const char* what)
{
	printf("FAILED: %s: %s\n", what, strerror(errno));
	exit(1);
}


/*!	Connects, writes kSize bytes, and closes the connection again. Returns the
	peer's socket.
*/
static int
connect_write_close(int listener, const sockaddr_in& address)
{
	int size = 1024 * 1024;
	int client = socket(AF_INET, SOCK_STREAM, 0);
	if (client < 0
		|| setsockopt(client, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)) != 0
		|| connect(client, (sockaddr*)&address, sizeof(address)) != 0)
		fail("connect");
	int peer = accept(listener, NULL, NULL);
	if (peer < 0)
		fail("accept");
	timeval timeout = { 10, 0 };
	setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

	static uint32 data[kSize / sizeof(uint32)];
	for (size_t i = 0; i < kSize / sizeof(uint32); i++)
		data[i] = i;
	if (write(client, data, kSize) != (ssize_t)kSize)
		fail("write");
	close(client);
	return peer;
}


/*!	Reads up to \a size bytes, and checks them. */
static ssize_t
read_some(int peer, size_t offset, size_t size)
{
	static uint8 buffer[65536];
	ssize_t bytes = read(peer, buffer, min_c(size, sizeof(buffer)));
	for (ssize_t i = 0; i < bytes; i++) {
		const uint32 value = (offset + i) / sizeof(uint32);
		if (buffer[i] != ((const uint8*)&value)[(offset + i) % sizeof(uint32)]) {
			errno = B_BAD_DATA;
			return -1;
		}
	}
	return bytes;
}


int
main()
{
	alarm(400);
	setvbuf(stdout, NULL, _IOLBF, 0);

	int listener = socket(AF_INET, SOCK_STREAM, 0);
	int size = 32 * 1024;
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t length = sizeof(address);
	setsockopt(listener, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
	if (bind(listener, (sockaddr*)&address, length) != 0
		|| listen(listener, 4) != 0)
		fail("listen");
	getsockname(listener, (sockaddr*)&address, &length);

	int slow = connect_write_close(listener, address);
	int stopped = connect_write_close(listener, address);
	const bigtime_t start = system_time();

	// evenly spread over kReadTime
	size_t received = 0;
	ssize_t bytes = 0;
	while (received < kSize) {
		const size_t due = min_c(kSize,
			(size_t)((system_time() - start) * kSize / kReadTime));
		if (due < received + 8192 && due < kSize) {
			snooze(200000);
			continue;
		}
		bytes = read_some(slow, received, due - received);
		if (bytes <= 0)
			break;
		received += bytes;
	}
	int error = bytes < 0 ? errno : 0;
	if (received == kSize) {
		bytes = read_some(slow, received, 1);
		error = bytes < 0 ? errno : 0;
	}
	printf("slow peer: %zu of %zu bytes in %lld s, then %s\n", received, kSize,
		(long long)((system_time() - start) / 1000000),
		bytes == 0 ? "the end" : bytes > 0 ? "more data" : strerror(error));
	if (received != kSize || bytes != 0) {
		printf("FAILED: it has to get everything, and the end\n");
		sPassed = false;
	}

	// The second connection had two minutes, and some more to be sure. It is
	// gone now, so nothing can be sent to it.
	while (system_time() - start < 210 * 1000000LL)
		snooze(500000);
	if (send(stopped, "x", 1, MSG_NOSIGNAL) == 1) {
		printf("FAILED: the stopped peer was not told\n");
		sPassed = false;
	}
	received = 0;
	while ((bytes = read_some(stopped, received, kSize)) > 0)
		received += bytes;
	error = bytes < 0 ? errno : 0;
	printf("stopped peer: %zu of %zu bytes after %lld s, then %s\n", received,
		kSize, (long long)((system_time() - start) / 1000000),
		bytes == 0 ? "the end" : strerror(error));
	if (received == 0 || bytes == 0 || error != ECONNRESET) {
		printf("FAILED: it has to get what had arrived, and then the reset\n");
		sPassed = false;
	}

	printf("%s\n", sPassed ? "all passed" : "FAILED");
	return sPassed ? 0 : 1;
}
