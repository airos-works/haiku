/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


/*!	AF_UNIX sockets and buffers that can only be copied in part.

	A send whose second part cannot be read must fail for sockets that keep
	message boundaries, and leave nothing behind: the next message arrives
	whole, and without a file descriptor that was attached to the failed one.
	A receive whose second part cannot be written takes one message or none.
	For stream sockets, a short count is correct, and has to match the data.
*/


#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/uio.h>


static const size_t kPart = 700;
	// not a divisor of the buffer size, so that messages wrap around in it
static const int kRounds = 300;

static int sFailures;
static char* sUnmapped;
static char sPattern[2 * kPart];


static bool
check(bool ok, const char* format, ...)
{
	if (ok)
		return true;

	if (++sFailures <= 20) {
		va_list args;
		va_start(args, format);
		printf("FAILED: ");
		vprintf(format, args);
		printf("\n");
		va_end(args);
	}
	return false;
}


static void
fill(char* buffer, size_t size, int seed)
{
	for (size_t i = 0; i < size; i++)
		buffer[i] = (char)(seed * 31 + i * 7);
}


/*!	Sends \a first and \a second as one message, \a fd is attached unless it
	is -1.
*/
static ssize_t
send_parts(int socket, const void* first, const void* second, int fd,
	size_t part = kPart)
{
	iovec vecs[2] = {{(void*)first, part}, {(void*)second, part}};
	char control[CMSG_SPACE(sizeof(int))];
	memset(control, 0, sizeof(control));

	msghdr header;
	memset(&header, 0, sizeof(header));
	header.msg_iov = vecs;
	header.msg_iovlen = 2;
	if (fd >= 0) {
		header.msg_control = control;
		header.msg_controllen = sizeof(control);
		cmsghdr* message = CMSG_FIRSTHDR(&header);
		message->cmsg_level = SOL_SOCKET;
		message->cmsg_type = SCM_RIGHTS;
		message->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(message), &fd, sizeof(int));
	}
	return sendmsg(socket, &header, MSG_DONTWAIT);
}


/*!	Receives into \a first and \a second. Returns the descriptor that came with
	it in \a _fd, or -1.
*/
static ssize_t
receive_parts(int socket, void* first, void* second, int& _fd,
	size_t part = kPart)
{
	iovec vecs[2] = {{first, part}, {second, part}};
	char control[CMSG_SPACE(sizeof(int))];
	memset(control, 0, sizeof(control));

	msghdr header;
	memset(&header, 0, sizeof(header));
	header.msg_iov = vecs;
	header.msg_iovlen = 2;
	header.msg_control = control;
	header.msg_controllen = sizeof(control);

	_fd = -1;
	ssize_t size = recvmsg(socket, &header, MSG_DONTWAIT);
	if (size < 0)
		return size;

	cmsghdr* message = header.msg_controllen > 0 ? CMSG_FIRSTHDR(&header) : NULL;
	if (message != NULL && message->cmsg_type == SCM_RIGHTS)
		memcpy(&_fd, CMSG_DATA(message), sizeof(int));
	return size;
}


/*!	Whether the read end \a fd of a pipe tells that its write end is closed
	everywhere.
*/
static bool
write_end_is_closed(int fd)
{
	char byte;
	return read(fd, &byte, 1) == 0;
}


static bool
make_pipe(int* fds)
{
	return pipe(fds) == 0 && fcntl(fds[0], F_SETFL, O_NONBLOCK) == 0;
}


static void
expect_message(int socket, const char* name, int seed)
{
	char buffer[2 * kPart];
	char expected[2 * kPart];
	fill(expected, sizeof(expected), seed);
	memset(buffer, 0, sizeof(buffer));

	int fd;
	ssize_t size = receive_parts(socket, buffer, buffer + kPart, fd);
	check(size == (ssize_t)sizeof(buffer), "%s: message %d: received %zd (%s)",
		name, seed, size, size < 0 ? strerror(errno) : "-");
	check(memcmp(buffer, expected, sizeof(buffer)) == 0,
		"%s: message %d: other data than sent", name, seed);
	check(fd < 0, "%s: message %d: came with a descriptor", name, seed);
	if (fd >= 0)
		close(fd);
}


static void
test_messages(int type, const char* name)
{
	int sockets[2];
	if (socketpair(AF_UNIX, type, 0, sockets) != 0) {
		check(false, "%s: socketpair(): %s", name, strerror(errno));
		return;
	}

	int before = sFailures;
	char buffer[2 * kPart];
	for (int i = 0; i < kRounds && sFailures == before; i++) {
		// a send that fails in the second part, with a descriptor
		int pipes[2];
		if (!check(make_pipe(pipes), "pipe(): %s", strerror(errno)))
			break;
		errno = 0;
		ssize_t size = send_parts(sockets[0], sPattern, sUnmapped, pipes[1]);
		check(size < 0 && errno == EFAULT,
			"%s: send with an unreadable part: %zd (%s)", name, size,
			strerror(errno));
		close(pipes[1]);
		check(write_end_is_closed(pipes[0]),
			"%s: descriptor of a failed send is still open", name);
		close(pipes[0]);

		size = recv(sockets[1], buffer, sizeof(buffer),
			MSG_DONTWAIT | MSG_PEEK);
		check(size < 0 && (errno == EWOULDBLOCK || errno == EAGAIN),
			"%s: a failed send left %zd bytes (%s)", name, size,
			strerror(errno));

		// the next message arrives whole
		fill(buffer, sizeof(buffer), i);
		size = send_parts(sockets[0], buffer, buffer + kPart, -1);
		check(size == (ssize_t)sizeof(buffer), "%s: send: %zd", name, size);
		expect_message(sockets[1], name, i);

		// A receive that fails in the second part, of a message with a
		// descriptor. Another message follows.
		if (!check(make_pipe(pipes), "pipe(): %s", strerror(errno)))
			break;
		send_parts(sockets[0], buffer, buffer + kPart, pipes[1]);
		close(pipes[1]);
		fill(buffer, sizeof(buffer), i + 1);
		send_parts(sockets[0], buffer, buffer + kPart, -1);

		int fd;
		size = receive_parts(sockets[1], buffer, sUnmapped, fd);
		check(size < 0 && errno == EFAULT,
			"%s: receive with an unwritable part: %zd (%s)", name, size,
			strerror(errno));
		if (fd >= 0)
			close(fd);

		// either the first message is still there, or only the second
		size = receive_parts(sockets[1], buffer, buffer + kPart, fd);
		char expected[2 * kPart];
		fill(expected, sizeof(expected), i);
		check(size == (ssize_t)sizeof(buffer),
			"%s: after a failed receive: %zd", name, size);
		if (memcmp(buffer, expected, sizeof(buffer)) == 0) {
			check(fd >= 0, "%s: descriptor got lost in a failed receive",
				name);
			expect_message(sockets[1], name, i + 1);
		} else {
			fill(expected, sizeof(expected), i + 1);
			check(memcmp(buffer, expected, sizeof(buffer)) == 0,
				"%s: after a failed receive: other data than sent", name);
			check(fd < 0, "%s: descriptor came with the next message", name);
		}
		if (fd >= 0)
			close(fd);
		check(write_end_is_closed(pipes[0]),
			"%s: descriptor of a failed receive is still open", name);
		close(pipes[0]);

		// A receive with too little room gets the descriptor, and cuts the
		// message.
		if (!check(make_pipe(pipes), "pipe(): %s", strerror(errno)))
			break;
		fill(buffer, sizeof(buffer), i);
		send_parts(sockets[0], buffer, buffer + kPart, pipes[1]);
		close(pipes[1]);
		send_parts(sockets[0], buffer, buffer + kPart, -1);
		size = recv(sockets[1], buffer, 10, MSG_DONTWAIT);
		check(size == 10, "%s: short receive: %zd", name, size);
		check(write_end_is_closed(pipes[0]),
			"%s: descriptor of a cut message is still open", name);
		close(pipes[0]);
		expect_message(sockets[1], name, i);
	}

	close(sockets[0]);
	close(sockets[1]);
	printf("%s: %s\n", name, sFailures == before ? "ok" : "FAILED");
}


template<size_t Part>
static void
test_stream()
{
	int sockets[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) {
		check(false, "stream: socketpair(): %s", strerror(errno));
		return;
	}

	int before = sFailures;
	char buffer[4 * Part];
	char expected[2 * Part];
	for (int i = 0; i < kRounds && sFailures == before; i++) {
		int pipes[2];
		if (!check(make_pipe(pipes), "pipe(): %s", strerror(errno)))
			break;

		// nothing can be read: an error, and the descriptor is released
		ssize_t size = send_parts(sockets[0], sUnmapped, buffer, pipes[1], Part);
		check(size < 0 && errno == EFAULT,
			"stream: send of an unreadable buffer: %zd", size);

		// a part can be read: what was sent is what arrives
		fill(expected, sizeof(expected), i);
		size = send_parts(sockets[0], expected, sUnmapped, pipes[1], Part);
		check(size == (ssize_t)Part, "stream: send of a readable part: %zd",
			size);
		close(pipes[1]);
		size = send(sockets[0], expected + Part, Part, MSG_DONTWAIT);
		check(size == (ssize_t)Part, "stream: send: %zd", size);

		// receive the first part with a buffer that is only partly there
		int fd;
		size = receive_parts(sockets[1], buffer, sUnmapped, fd, Part);
		if (!check(size == (ssize_t)Part, "stream: received %zd", size))
			break;
		check(fd >= 0, "stream: descriptor got lost");
		if (fd >= 0)
			close(fd);
		check(write_end_is_closed(pipes[0]),
			"stream: descriptor is still open");
		close(pipes[0]);

		size = recv(sockets[1], buffer + Part, sizeof(buffer) - Part,
			MSG_DONTWAIT);
		check(size == (ssize_t)Part, "stream: received %zd of the rest", size);
		check(memcmp(buffer, expected, sizeof(expected)) == 0,
			"stream: other data than sent");
	}

	close(sockets[0]);
	close(sockets[1]);
	printf("stream (%zu bytes): %s\n", Part, sFailures == before ? "ok" : "FAILED");
}


int
main()
{
	alarm(60);

	size_t size = 16 * 4096;
	void* address = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1,
		0);
	if (address == MAP_FAILED) {
		printf("mmap(): %s\n", strerror(errno));
		return 1;
	}
	sUnmapped = (char*)address;

	test_messages(SOCK_DGRAM, "datagram");
	test_messages(SOCK_SEQPACKET, "seqpacket");
	test_stream<kPart>();
	// Commit a whole 16 KiB copy and a partial one before the fault.
	test_stream<16384 + 4096>();

	printf("%s\n", sFailures == 0 ? "PASSED" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
