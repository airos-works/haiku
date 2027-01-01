/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


/*!	AF_UNIX stream sockets with several threads at both ends.

	Reader and writer of a connection copy at the same time. Whatever the sizes
	are, each byte has to arrive once, and those of one writer in their order,
	blocking or with poll(), while the size of the buffer changes, and when the
	connection is shut down in the middle of it. What is sent before the end
	arrives, and nothing after a reader has seen the end.

	usage: unix_stream_parallel_test [seconds per test]
*/


#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/uio.h>

#include <OS.h>


struct record {
	uint32_t	writer;
	uint32_t	check;
	uint64_t	number;
};

static const int kMaxThreads = 4;
static const size_t kMaxRecords = 20000;
	// 320000 bytes, more than any buffer holds

static int32 sFailures;


struct test_run {
	int				sockets[2];
	int				writers;
	int				readers;
	bool			nonBlocking;
	size_t			maxRecords;
	bool			shutdown;
		// the writers go on until the connection is shut down
	volatile bool	stop;
	int64			sent[kMaxThreads];
	int64			received[kMaxThreads][kMaxThreads];
		// by reader and writer
};

struct thread_args {
	test_run*		run;
	int				index;
};


static void
failed(const char* format, ...)
{
	if (atomic_add(&sFailures, 1) >= 20)
		return;

	va_list args;
	va_start(args, format);
	printf("FAILED: ");
	vprintf(format, args);
	printf("\n");
	fflush(stdout);
	va_end(args);
}


static uint32_t
check_sum(uint32_t writer, uint64_t number)
{
	return (uint32_t)(number * 2654435761u) ^ (writer * 40503 + 77);
}


static bool
wait_for(int socket, short events)
{
	pollfd info = {socket, events, 0};
	int result = poll(&info, 1, 20000);
	if (result == 0)
		failed("poll() did not return within 20 seconds");
	return result > 0;
}


static void*
writer(void* _args)
{
	thread_args* args = (thread_args*)_args;
	test_run* run = args->run;
	const int socket = run->sockets[0];
	unsigned int seed = args->index * 7 + 1;
	record* records = (record*)malloc(kMaxRecords * sizeof(record));
	uint64_t number = 0;

	while (run->shutdown || !run->stop) {
		// mostly large ones, some small ones
		size_t count = rand_r(&seed) % 4 == 0
			? 1 + rand_r(&seed) % 40 : 1 + rand_r(&seed) % run->maxRecords;
		for (size_t i = 0; i < count; i++) {
			records[i].writer = args->index;
			records[i].number = number + i;
			records[i].check = check_sum(args->index, number + i);
		}

		size_t size = count * sizeof(record);
		size_t offset = 0;
		while (offset < size) {
			size_t left = size - offset;
			size_t first = (rand_r(&seed) % (left / sizeof(record) + 1))
				* sizeof(record);
			iovec vecs[2] = {{(char*)records + offset, first},
				{(char*)records + offset + first, left - first}};
			msghdr header;
			memset(&header, 0, sizeof(header));
			header.msg_iov = vecs;
			header.msg_iovlen = 2;
			ssize_t sent = sendmsg(socket, &header,
				MSG_NOSIGNAL | (run->nonBlocking ? MSG_DONTWAIT : 0));
			if (sent < 0 && errno == EWOULDBLOCK && run->nonBlocking) {
				if (!wait_for(socket, POLLOUT))
					break;
				continue;
			}
			if (sent < 0 && errno == EPIPE && run->shutdown)
				break;
			if (sent <= 0 || sent % sizeof(record) != 0) {
				failed("sendmsg(): %zd, %s", sent, strerror(errno));
				break;
			}
			offset += sent;
		}

		number += offset / sizeof(record);
		if (offset < size)
			break;
	}

	run->sent[args->index] = number;
	free(records);
	return NULL;
}


static void*
reader(void* _args)
{
	thread_args* args = (thread_args*)_args;
	test_run* run = args->run;
	const int socket = run->sockets[1];
	unsigned int seed = args->index * 13 + 5;
	record* records = (record*)malloc(kMaxRecords * sizeof(record));
	int64 last[kMaxThreads];
	for (int i = 0; i < kMaxThreads; i++)
		last[i] = -1;

	while (true) {
		size_t size = (1 + rand_r(&seed) % run->maxRecords) * sizeof(record);
		ssize_t received = recv(socket, records, size,
			run->nonBlocking ? MSG_DONTWAIT : 0);
		if (received < 0 && errno == EWOULDBLOCK && run->nonBlocking) {
			if (!wait_for(socket, POLLIN))
				break;
			continue;
		}
		if (received == 0) {
			// nothing may follow (another reader can be in front of us)
			received = recv(socket, records, size, MSG_DONTWAIT);
			if (received > 0 || (received < 0 && errno != EWOULDBLOCK))
				failed("%zd bytes after the end", received);
			break;
		}
		if (received < 0 || received % sizeof(record) != 0) {
			failed("recv(): %zd, %s", received, strerror(errno));
			break;
		}

		for (size_t i = 0; i < received / sizeof(record); i++) {
			const record& current = records[i];
			if (current.writer >= (uint32_t)run->writers
				|| current.check
					!= check_sum(current.writer, current.number)) {
				failed("damaged data, record %zu of %zu", i,
					received / sizeof(record));
				free(records);
				return NULL;
			}
			// (each reader gets what it reads in the order it was written)
			if ((int64)current.number <= last[current.writer]
				|| (run->readers == 1 && (int64)current.number
					!= last[current.writer] + 1)) {
				failed("writer %u: %lld after %lld", current.writer,
					(long long)current.number,
					(long long)last[current.writer]);
				free(records);
				return NULL;
			}
			last[current.writer] = current.number;
			run->received[args->index][current.writer]++;
		}
	}

	free(records);
	return NULL;
}


static void
run_test(const char* name, int writers, int readers, bool nonBlocking,
	size_t maxRecords, bool shutDown, bigtime_t duration)
{
	int32 before = sFailures;
	int rounds = 0;
	int64 total = 0;
	bigtime_t end = system_time() + duration;

	do {
		test_run run;
		memset(&run, 0, sizeof(run));
		run.writers = writers;
		run.readers = readers;
		run.nonBlocking = nonBlocking;
		run.maxRecords = maxRecords;
		run.shutdown = shutDown;
		if (socketpair(AF_UNIX, SOCK_STREAM, 0, run.sockets) != 0) {
			failed("socketpair(): %s", strerror(errno));
			return;
		}

		// A multiple of the size of a record, so that none is ever divided: the
		// parts of what several threads send may be mixed.
		int size = 64 * 1024;
		setsockopt(run.sockets[1], SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));

		pthread_t threads[2 * kMaxThreads];
		thread_args args[2 * kMaxThreads];
		for (int i = 0; i < writers + readers; i++) {
			args[i].run = &run;
			args[i].index = i < writers ? i : i - writers;
			pthread_create(&threads[i], NULL, i < writers ? writer : reader,
				&args[i]);
		}

		if (shutDown) {
			// (once at the end where it is written, once where it is read)
			snooze(500 + rand() % 4000);
			shutdown(run.sockets[rounds % 2],
				rounds % 2 == 0 ? SHUT_WR : SHUT_RDWR);
		} else {
			while (system_time() < end) {
				size = (1 + rand() % 128) * 1024;
				setsockopt(run.sockets[1], SOL_SOCKET, SO_RCVBUF, &size,
					sizeof(size));
				snooze(1000);
			}
			run.stop = true;
		}

		for (int i = 0; i < writers; i++)
			pthread_join(threads[i], NULL);
		shutdown(run.sockets[0], SHUT_WR);
		for (int i = 0; i < readers; i++)
			pthread_join(threads[writers + i], NULL);

		// (a reader that shut down the connection may leave data behind)
		const bool all = !shutDown || rounds % 2 == 0;
		for (int i = 0; i < writers; i++) {
			int64 received = 0;
			for (int k = 0; k < readers; k++)
				received += run.received[k][i];
			total += received;
			if (all ? received != run.sent[i] : received > run.sent[i]) {
				failed("%s: writer %d sent %lld records, %lld arrived", name,
					i, (long long)run.sent[i], (long long)received);
			}
		}

		close(run.sockets[0]);
		close(run.sockets[1]);
		rounds++;
	} while (system_time() < end && sFailures == before);

	printf("%s: %s (%lld MB, %d connections)\n", name,
		sFailures == before ? "ok" : "FAILED",
		(long long)(total * sizeof(record) >> 20), rounds);
	fflush(stdout);
}


/*!	Nothing can be written after a shutdown, whatever is in the buffer, and
	poll() has to say so. Otherwise a program waits for ever.
*/
static void
test_poll_after_shutdown()
{
	int32 before = sFailures;
	for (int i = 0; i < 2; i++) {
		int sockets[2];
		if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) {
			failed("socketpair(): %s", strerror(errno));
			return;
		}

		char buffer[4096] = {};
		while (send(sockets[0], buffer, sizeof(buffer), MSG_DONTWAIT) > 0)
			;
		shutdown(sockets[i], i == 0 ? SHUT_WR : SHUT_RD);

		pollfd info = {sockets[0], POLLOUT, 0};
		if (poll(&info, 1, 2000) != 1) {
			failed("poll() waits for space after shutdown(%s)",
				i == 0 ? "SHUT_WR" : "SHUT_RD of the other side");
		}
		close(sockets[0]);
		close(sockets[1]);
	}
	printf("poll() after shutdown(): %s\n",
		sFailures == before ? "ok" : "FAILED");
}


int
main(int argc, char** argv)
{
	bigtime_t duration = argc > 1 ? atoi(argv[1]) * 1000000LL : 2000000;
	alarm(120 + 8 * (duration / 1000000));

	test_poll_after_shutdown();
	run_test("one to one", 1, 1, false, kMaxRecords, false, duration);
	run_test("small ones", 1, 1, false, 1000, false, duration);
	run_test("three to three", 3, 3, false, 3000, false, duration);
	run_test("with poll()", 1, 1, true, kMaxRecords, false, duration);
	run_test("three to three with poll()", 3, 3, true, 3000, false, duration);
	run_test("shutdown", 2, 1, false, 3000, true, duration);
	run_test("shutdown with poll()", 2, 2, true, 3000, true, duration);

	printf("%s\n", sFailures == 0 ? "PASSED" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
