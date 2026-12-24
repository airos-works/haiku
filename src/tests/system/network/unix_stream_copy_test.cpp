/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Moves a lot of data through AF_UNIX stream sockets with several readers and
	writers at once, in pieces that are larger and smaller than the socket's
	buffer, and checks that nothing is lost, repeated or changed. Also shuts
	sockets down and closes them while both sides are busy; nobody may hang
	then.
	Prints what it checked; returns 0 if everything was right.
*/


#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>


static const unsigned kDeadline = 300;
	// seconds for everything

static int sFailures;


static void
report(bool ok, const char* what)
{
	printf("%s: %s\n", ok ? "ok" : "FAILED", what);
	fflush(stdout);
	if (!ok)
		sFailures++;
}


static void
timed_out(int)
{
	static const char kMessage[] = "FAILED: it hangs\n";
	write(STDOUT_FILENO, kMessage, sizeof(kMessage) - 1);
	_exit(1);
}


// #pragma mark - one writer, one reader


struct Stream {
	int		fd;
	size_t	total;
	size_t	maxPiece;
	bool	nonBlocking;
	size_t	done;
	bool	intact;
};


static inline unsigned char
pattern(size_t offset)
{
	return offset ^ (offset >> 8) ^ (offset >> 16);
}


static void*
write_stream(void* data)
{
	Stream* stream = (Stream*)data;
	unsigned char* buffer = (unsigned char*)malloc(stream->maxPiece);
	unsigned seed = 1;

	while (stream->done < stream->total) {
		size_t size = 1 + rand_r(&seed) % stream->maxPiece;
		if (size > stream->total - stream->done)
			size = stream->total - stream->done;
		for (size_t i = 0; i < size; i++)
			buffer[i] = pattern(stream->done + i);

		ssize_t written = send(stream->fd, buffer, size,
			MSG_NOSIGNAL | (stream->nonBlocking ? MSG_DONTWAIT : 0));
		if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			pollfd fd = { stream->fd, POLLOUT, 0 };
			poll(&fd, 1, -1);
		} else if (written <= 0)
			break;
		else
			stream->done += written;
	}

	free(buffer);
	shutdown(stream->fd, SHUT_WR);
	return NULL;
}


static void*
read_stream(void* data)
{
	Stream* stream = (Stream*)data;
	unsigned char* buffer = (unsigned char*)malloc(stream->maxPiece);
	unsigned seed = 2;
	stream->intact = true;

	while (true) {
		const size_t size = 1 + rand_r(&seed) % stream->maxPiece;
		const bool peek = rand_r(&seed) % 16 == 0;
		ssize_t bytes = recv(stream->fd, buffer, size,
			(stream->nonBlocking ? MSG_DONTWAIT : 0) | (peek ? MSG_PEEK : 0));
		if (bytes < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			pollfd fd = { stream->fd, POLLIN, 0 };
			poll(&fd, 1, -1);
			continue;
		}
		if (bytes <= 0)
			break;

		for (ssize_t i = 0; i < bytes; i++) {
			if (buffer[i] != pattern(stream->done + i))
				stream->intact = false;
		}
		if (!peek)
			stream->done += bytes;
	}

	free(buffer);
	return NULL;
}


static void
test_stream(size_t total, size_t maxPiece, bool nonBlocking)
{
	int fds[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
		report(false, "socketpair()");
		return;
	}

	Stream out = { fds[0], total, maxPiece, nonBlocking, 0, false };
	Stream in = { fds[1], total, maxPiece, nonBlocking, 0, false };
	pthread_t writer, reader;
	pthread_create(&writer, NULL, &write_stream, &out);
	pthread_create(&reader, NULL, &read_stream, &in);
	pthread_join(writer, NULL);
	pthread_join(reader, NULL);
	close(fds[0]);
	close(fds[1]);

	char text[128];
	snprintf(text, sizeof(text), "%zu bytes in pieces of up to %zu%s", total,
		maxPiece, nonBlocking ? ", non-blocking" : "");
	report(out.done == total && in.done == total && in.intact, text);
}


// #pragma mark - several of each


static const int kWriters = 4;
static const int kReaders = 3;
static const size_t kRecordSize = 100000;
	// more than the socket's buffer
static const int kRecords = 100;

static int sPair[2];
static size_t sReceived;


static void*
write_records(void* id)
{
	unsigned char* buffer = (unsigned char*)malloc(kRecordSize);
	memset(buffer, (int)(uintptr_t)id, kRecordSize);
	for (int i = 0; i < kRecords; i++) {
		if (write(sPair[0], buffer, kRecordSize) != (ssize_t)kRecordSize) {
			free(buffer);
			return (void*)1;
		}
	}
	free(buffer);
	return NULL;
}


static void*
drain(void*)
{
	unsigned char* buffer = (unsigned char*)malloc(kRecordSize);
	ssize_t bytes;
	while ((bytes = read(sPair[1], buffer, kRecordSize)) > 0)
		__atomic_add_fetch(&sReceived, bytes, __ATOMIC_RELAXED);
	free(buffer);
	return NULL;
}


static void
test_writers()
{
	socketpair(AF_UNIX, SOCK_STREAM, 0, sPair);

	pthread_t writers[kWriters];
	for (int i = 0; i < kWriters; i++) {
		pthread_create(&writers[i], NULL, &write_records,
			(void*)(uintptr_t)(i + 1));
	}

	const size_t total = kWriters * kRecords * kRecordSize;
	unsigned char* buffer = (unsigned char*)malloc(kRecordSize);
	size_t received[256] = {};
	size_t done = 0;
	while (done < total) {
		ssize_t bytes = read(sPair[1], buffer, kRecordSize);
		if (bytes <= 0)
			break;
		for (ssize_t i = 0; i < bytes; i++)
			received[buffer[i]]++;
		done += bytes;
	}

	bool intact = done == total;
	for (int i = 0; i < kWriters; i++) {
		pthread_join(writers[i], NULL);
		if (received[i + 1] != kRecords * kRecordSize)
			intact = false;
	}
	free(buffer);
	close(sPair[0]);
	close(sPair[1]);
	report(intact, "everything several writers send arrives, once");
}


static void
test_readers()
{
	socketpair(AF_UNIX, SOCK_STREAM, 0, sPair);
	sReceived = 0;

	pthread_t writers[kWriters], readers[kReaders];
	for (int i = 0; i < kReaders; i++)
		pthread_create(&readers[i], NULL, &drain, NULL);
	for (int i = 0; i < kWriters; i++) {
		pthread_create(&writers[i], NULL, &write_records,
			(void*)(uintptr_t)(i + 1));
	}
	for (int i = 0; i < kWriters; i++)
		pthread_join(writers[i], NULL);
	shutdown(sPair[0], SHUT_WR);
	for (int i = 0; i < kReaders; i++)
		pthread_join(readers[i], NULL);
	close(sPair[0]);
	close(sPair[1]);
	report(sReceived == kWriters * kRecords * kRecordSize,
		"several readers get everything, once");
}


static void
test_interrupted(int how, const char* text)
{
	for (int i = 0; i < 200; i++) {
		socketpair(AF_UNIX, SOCK_STREAM, 0, sPair);
		pthread_t writer, reader;
		pthread_create(&writer, NULL, &write_records, (void*)1);
		pthread_create(&reader, NULL, &drain, NULL);
		usleep(i * 10);
		if (how < 0) {
			close(sPair[0]);
			close(sPair[1]);
		} else
			shutdown(sPair[i % 2], how);
		pthread_join(writer, NULL);
		pthread_join(reader, NULL);
		if (how >= 0) {
			close(sPair[0]);
			close(sPair[1]);
		}
	}
	report(true, text);
}


int
main()
{
	signal(SIGPIPE, SIG_IGN);
	signal(SIGALRM, &timed_out);
	alarm(kDeadline);

	test_stream(1000000, 100, false);
	test_stream(20000000, 6000, false);
	test_stream(50000000, 40000, false);
	test_stream(100000000, 300000, false);
	test_stream(20000000, 6000, true);
	test_stream(100000000, 300000, true);
	test_writers();
	test_readers();
	test_interrupted(SHUT_RDWR, "shutdown() while both sides are busy");
	test_interrupted(-1, "close() while both sides are busy");

	printf(sFailures == 0 ? "all passed\n" : "%d failed\n", sFailures);
	return sFailures == 0 ? 0 : 1;
}
