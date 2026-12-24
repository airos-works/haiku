/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Socket options of TCP: SO_REUSEPORT (several sockets listen on the same port
	and share its connections), TCP_INFO, TCP_NOTSENT_LOWAT and TCP_NOPUSH.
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


static bool
connected_pair(int& client, int& server)
{
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	int listener = listen_on(address, false);
	client = socket(AF_INET, SOCK_STREAM, 0);
	if (listener < 0
		|| connect(client, (sockaddr*)&address, sizeof(address)) != 0)
		return false;
	server = accept(listener, NULL, NULL);
	close(listener);
	return server >= 0;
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


static void
test_info(int client)
{
	tcp_info info;
	memset(&info, 0xff, sizeof(info));
	socklen_t length = sizeof(info);
	check(getsockopt(client, IPPROTO_TCP, TCP_INFO, &info, &length) == 0
			&& length == sizeof(info), "TCP_INFO");
	printf("    state %d, rtt %u us, cwnd %u, mss %u, retransmits %u\n",
		info.tcpi_state, (unsigned)info.tcpi_rtt, (unsigned)info.tcpi_snd_cwnd,
		(unsigned)info.tcpi_snd_mss, (unsigned)info.tcpi_total_retrans);
	check(info.tcpi_state == TCPI_STATE_ESTABLISHED && info.tcpi_snd_cwnd > 0
			&& info.tcpi_snd_mss > 0 && info.tcpi_rtt < 5000000,
		"  its values make sense");

	uint8_t state = 0;
	length = 1;
	check(getsockopt(client, IPPROTO_TCP, TCP_INFO, &state, &length) != 0,
		"  a buffer that is too small is refused");
}


static void
test_not_sent(int client, int server)
{
	fcntl(client, F_SETFL, O_NONBLOCK);
	int limit = 16384;
	setsockopt(client, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &limit, sizeof(limit));

	// The peer doesn't read: what doesn't fit into its window isn't sent.
	static char buffer[4096];
	size_t written = 0;
	double start = now();
	while (now() - start < 5 && wait_for(client, POLLOUT, 200)) {
		ssize_t bytes = write(client, buffer, sizeof(buffer));
		if (bytes > 0)
			written += bytes;
	}

	int queued = 0;
	socklen_t length = sizeof(queued);
	getsockopt(client, SOL_SOCKET, SO_SNDBUF, &queued, &length);
	printf("    %zu bytes written, send buffer %d\n", written, queued);
	check(!wait_for(client, POLLOUT, 0), "TCP_NOTSENT_LOWAT: not writable");

	// ... and it becomes writable again once the peer reads
	size_t total = 0;
	bool writable = false;
	fcntl(server, F_SETFL, O_NONBLOCK);
	while (total < written && wait_for(server, POLLIN, 2000)) {
		ssize_t bytes = read(server, buffer, sizeof(buffer));
		if (bytes <= 0)
			break;
		total += bytes;
		writable |= wait_for(client, POLLOUT, 0);
	}
	check(writable && total == written, "  writable again after reading");

	limit = 0;
	setsockopt(client, IPPROTO_TCP, TCP_NOTSENT_LOWAT, &limit, sizeof(limit));
}


static void
test_no_push(int client, int server)
{
	fcntl(client, F_SETFL, 0);
	fcntl(server, F_SETFL, 0);

	int on = 1;
	int off = 0;
	char buffer[64];
	check(setsockopt(client, IPPROTO_TCP, TCP_NOPUSH, &on, sizeof(on)) == 0,
		"TCP_NOPUSH");
	write(client, "one ", 4);
	write(client, "two ", 4);
	check(!wait_for(server, POLLIN, 100), "  small writes are held back");
	double start = now();
	setsockopt(client, IPPROTO_TCP, TCP_NOPUSH, &off, sizeof(off));
	check(wait_for(server, POLLIN, 500) && now() - start < 0.4
			&& read(server, buffer, sizeof(buffer)) == 8,
		"  and sent together when it is cleared");

	setsockopt(client, IPPROTO_TCP, TCP_NOPUSH, &on, sizeof(on));
	write(client, "late", 4);
	start = now();
	bool arrived = wait_for(server, POLLIN, 5000);
	printf("    after %.3f s\n", now() - start);
	check(arrived && read(server, buffer, sizeof(buffer)) == 4,
		"  and after a while if it is not");

	write(client, "last", 4);
	start = now();
	shutdown(client, SHUT_WR);
	check(wait_for(server, POLLIN, 500) && now() - start < 0.4
			&& read(server, buffer, sizeof(buffer)) == 4,
		"  and at once with shutdown()");
}


int
main()
{
	alarm(300);

	test_reuse_port();

	int client;
	int server;
	if (!connected_pair(client, server)) {
		check(false, "set up a connection");
		return 1;
	}
	test_info(client);
	test_not_sent(client, server);
	test_no_push(client, server);
	close(client);
	close(server);

	printf("%s\n", sFailures == 0 ? "all passed" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
