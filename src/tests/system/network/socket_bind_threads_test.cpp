/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


/*!	Several threads bind, connect and use the same socket.

	Of several bind() calls for one socket, one succeeds. connect(), listen()
	and the first sendto() bind the socket if needed, and work also if another
	thread is doing that at the moment. The socket has one address then, and
	what is sent there arrives.

	usage: socket_bind_threads_test [seconds]
*/


#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <OS.h>


enum operation {
	BIND,
	CONNECT,
	SEND,
	LISTEN,
	OPERATION_COUNT
};

static const int kThreads = 4;

static pthread_barrier_t sStart;
static pthread_barrier_t sEnd;
static int sFamily;
static int sSocket;
static sockaddr_storage sTarget;
static operation sOperations[kThreads];
static int sErrors[kThreads];
static volatile bool sQuit;
static int sFailures;


static socklen_t
loopback_address(int family, sockaddr_storage& _address)
{
	memset(&_address, 0, sizeof(_address));
	if (family == AF_INET6) {
		sockaddr_in6& address = (sockaddr_in6&)_address;
		address.sin6_len = sizeof(address);
		address.sin6_family = AF_INET6;
		address.sin6_addr = in6addr_loopback;
		return sizeof(address);
	}
	sockaddr_in& address = (sockaddr_in&)_address;
	address.sin_len = sizeof(address);
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	return sizeof(address);
}


static void*
worker(void* _index)
{
	const int index = (int)(addr_t)_index;
	unsigned int seed = index;
	while (true) {
		pthread_barrier_wait(&sStart);
		if (sQuit)
			return NULL;

		for (volatile int i = rand_r(&seed) % 500; i > 0; i--)
			;

		sockaddr_storage address;
		socklen_t length = loopback_address(sFamily, address);
		int result = -1;
		switch (sOperations[index]) {
			case BIND:
				result = bind(sSocket, (sockaddr*)&address, length);
				break;
			case CONNECT:
				result = connect(sSocket, (sockaddr*)&sTarget, length);
				break;
			case SEND:
				result = sendto(sSocket, "x", 1, 0, (sockaddr*)&sTarget,
					length) == 1 ? 0 : -1;
				break;
			case LISTEN:
				result = listen(sSocket, 5);
				break;
			default:
				break;
		}
		sErrors[index] = result == 0 ? 0 : errno;
		pthread_barrier_wait(&sEnd);
	}
}


static void
failed(int round, const char* message, int error)
{
	if (++sFailures > 20)
		return;
	printf("FAILED: round %d (%s): %s: %s; operations", round,
		sFamily == AF_INET6 ? "IPv6" : "IPv4", message, strerror(error));
	for (int i = 0; i < kThreads; i++)
		printf(" %d:%s", sOperations[i], strerror(sErrors[i]));
	printf("\n");
	fflush(stdout);
}


int
main(int argc, char** argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 5;
	alarm(seconds + 60);

	pthread_barrier_init(&sStart, NULL, kThreads + 1);
	pthread_barrier_init(&sEnd, NULL, kThreads + 1);
	pthread_t threads[kThreads];
	for (int i = 0; i < kThreads; i++)
		pthread_create(&threads[i], NULL, worker, (void*)(addr_t)i);

	// what the sockets are connected to, and send to
	int targets[2];
	sockaddr_storage targetAddresses[2];
	for (int i = 0; i < 2; i++) {
		int family = i == 0 ? AF_INET : AF_INET6;
		socklen_t length = loopback_address(family, targetAddresses[i]);
		targets[i] = socket(family, SOCK_DGRAM, 0);
		if (targets[i] < 0
			|| bind(targets[i], (sockaddr*)&targetAddresses[i], length) != 0
			|| getsockname(targets[i], (sockaddr*)&targetAddresses[i], &length)
				!= 0) {
			printf("FAILED: could not bind the target: %s\n", strerror(errno));
			return 1;
		}
	}

	bigtime_t end = system_time() + seconds * 1000000LL;
	int round = 0;
	for (; system_time() < end && sFailures < 20; round++) {
		const int which = rand() % 2;
		const bool stream = rand() % 4 == 0;
		sFamily = which == 0 ? AF_INET : AF_INET6;
		sTarget = targetAddresses[which];
		int binds = 0;
		for (int i = 0; i < kThreads; i++) {
			sOperations[i] = stream ? (rand() % 4 == 0 ? LISTEN : BIND)
				: (operation)(round % 3 == 0 ? BIND : rand() % LISTEN);
			if (sOperations[i] == BIND)
				binds++;
		}

		sSocket = socket(sFamily, stream ? SOCK_STREAM : SOCK_DGRAM, 0);
		if (sSocket < 0) {
			failed(round, "socket()", errno);
			break;
		}

		pthread_barrier_wait(&sStart);
		pthread_barrier_wait(&sEnd);

		// at most one bind() succeeds, and exactly one if nothing else was
		// there to bind the socket
		int bound = 0;
		bool connected = false;
		for (int i = 0; i < kThreads; i++) {
			if (sOperations[i] == BIND && sErrors[i] == 0)
				bound++;
			if (sOperations[i] == CONNECT)
				connected = true;
			// (sendto() with an address does not work once it is connected)
			if (sErrors[i] != 0 && sOperations[i] != BIND
				&& !(sOperations[i] == SEND && sErrors[i] == EISCONN)) {
				failed(round, "a call that had to work", sErrors[i]);
			}
		}
		if (bound > 1 || (binds == kThreads && bound != 1))
			failed(round, "other than one bind() succeeded", 0);

		sockaddr_storage address;
		socklen_t length = sizeof(address);
		if (getsockname(sSocket, (sockaddr*)&address, &length) != 0
			|| ((sockaddr_in&)address).sin_port == 0) {
			failed(round, "no address", errno);
		} else if (!stream && !connected) {
			timeval timeout = {5, 0};
			setsockopt(sSocket, SOL_SOCKET, SO_RCVTIMEO, &timeout,
				sizeof(timeout));
			sockaddr_storage destination;
			length = loopback_address(sFamily, destination);
			((sockaddr_in&)destination).sin_port
				= ((sockaddr_in&)address).sin_port;
			char byte;
			if (sendto(targets[which], "y", 1, 0, (sockaddr*)&destination,
					length) != 1
				|| recv(sSocket, &byte, 1, 0) != 1)
				failed(round, "sending to the socket", errno);
		}
		close(sSocket);

		// empty the queue of the target
		char byte;
		while (recv(targets[which], &byte, 1, MSG_DONTWAIT) >= 0)
			;
	}

	sQuit = true;
	pthread_barrier_wait(&sStart);
	for (int i = 0; i < kThreads; i++)
		pthread_join(threads[i], NULL);

	printf("%s: %d sockets\n", sFailures == 0 ? "PASSED" : "FAILED", round);
	return sFailures == 0 ? 0 : 1;
}
