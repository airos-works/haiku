/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	A TCP connection whose reader is slow may not take much more kernel memory
	than its buffers are large, no matter how small the pieces are that the data
	come in; a buffer of its own for each of them took 3 KB per byte. All of the
	data has to arrive unchanged, whatever was merged on the way.

	usage: tcp_small_writes_test [seconds to keep the connection full]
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
#include <unistd.h>

#include <OS.h>


static const int64 kMaxMemory = 24 * 1024 * 1024;
	// both queues, with some room for whatever else runs


static int64
used_memory()
{
	system_info info;
	get_system_info(&info);
	return (int64)info.used_pages * B_PAGE_SIZE;
}


static uint8
pattern(uint32 offset)
{
	return (uint8)(offset ^ (offset >> 8) ^ (offset >> 16));
}


static bool
connected_pair(int& client, int& server)
{
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t length = sizeof(address);

	int listener = socket(AF_INET, SOCK_STREAM, 0);
	client = socket(AF_INET, SOCK_STREAM, 0);
	if (bind(listener, (sockaddr*)&address, length) != 0
		|| listen(listener, 1) != 0
		|| getsockname(listener, (sockaddr*)&address, &length) != 0
		|| connect(client, (sockaddr*)&address, length) != 0)
		return false;
	server = accept(listener, NULL, NULL);
	close(listener);
	return server >= 0;
}


/*!	Writes pieces of 1 to \a maxPiece bytes until nothing fits any more, then
	reads everything back.
*/
static bool
test(uint32 maxPiece, bool noDelay, unsigned hold)
{
	int client;
	int server;
	if (!connected_pair(client, server)) {
		printf("FAILED: setting up a connection: %s\n", strerror(errno));
		return false;
	}
	int on = 1;
	if (noDelay)
		setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
	fcntl(client, F_SETFL, O_NONBLOCK);

	const int64 before = used_memory();
	uint32 written = 0;
	uint32 writes = 0;
	int stalled = 0;
	uint32 seed = 1;
	uint8 buffer[4096];

	while (stalled < 20 && written < 8 * 1024 * 1024) {
		seed = seed * 1103515245 + 12345;
		const uint32 size = 1 + (seed >> 16) % maxPiece;
		for (uint32 i = 0; i < size; i++)
			buffer[i] = pattern(written + i);
		ssize_t bytes = write(client, buffer, size);
		if (bytes > 0) {
			written += bytes;
			writes++;
			stalled = 0;
		} else {
			stalled++;
			usleep(10000);
		}
	}

	// The packets that were on their way at the same time leave empty slabs
	// behind, which the kernel gives back after a while.
	int64 memory = used_memory() - before;
	for (int i = 0; i < 150 && memory >= kMaxMemory; i++) {
		usleep(100000);
		memory = used_memory() - before;
	}
	if (hold > 0)
		sleep(hold);

	uint32 total = 0;
	bool intact = true;
	shutdown(client, SHUT_WR);
	while (true) {
		pollfd fd = { server, POLLIN, 0 };
		if (poll(&fd, 1, 10000) != 1) {
			printf("FAILED: nothing to read for 10 s\n");
			break;
		}
		ssize_t bytes = read(server, buffer, 1 + total % sizeof(buffer));
		if (bytes <= 0)
			break;
		for (ssize_t i = 0; i < bytes; i++)
			intact &= buffer[i] == pattern(total + i);
		total += bytes;
	}
	close(client);
	close(server);

	const bool passed = intact && total == written && memory < kMaxMemory;
	printf("%s: pieces of 1 to %" B_PRIu32 " bytes%s: %" B_PRIu32 " writes, %"
		B_PRIu32 " bytes, %" B_PRIu32 " came back%s, %.1f MiB of memory\n",
		passed ? "ok" : "FAILED", maxPiece, noDelay ? ", no delay" : "", writes,
		written, total, intact ? "" : " CHANGED", memory / 1048576.0);
	return passed;
}


int
main(int argc, char** argv)
{
	alarm(120);

	const unsigned hold = argc > 1 ? atoi(argv[1]) : 0;
	const uint32 kSizes[] = { 1, 7, 100, 900, 3000 };
	bool passed = true;
	for (size_t i = 0; i < B_COUNT_OF(kSizes); i++) {
		passed &= test(kSizes[i], false, i == 0 ? hold : 0);
		passed &= test(kSizes[i], true, 0);
	}

	printf("%s\n", passed ? "all passed" : "FAILED");
	return passed ? 0 : 1;
}
