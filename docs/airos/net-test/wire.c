/*
 * A slow link and the machine behind it, for one QEMU guest.
 *
 *	wire CONFIG RATE_MBIT DELAY_MS -- COMMAND ARGS...
 *
 * Runs COMMAND, which starts QEMU, with one end of a datagram socket pair as
 * file descriptor 9:
 *	-netdev dgram,id=w,local.type=fd,local.str=9 -device virtio-net-pci,netdev=w
 * The socket has next to no buffer and is emptied at RATE_MBIT, so frames wait
 * in the guest's transmit ring, as they do in front of a real slow link.
 * The peer is 10.9.1.2. It answers ARP, ping and UDP packets to port 7, and
 * accepts TCP connections to any port and throws away what they send.
 * CONFIG is a file with "RATE_MBIT DELAY_MS" which may be changed meanwhile.
 * It ends when QEMU does.
 *
 * Build: gcc -O2 -o wire wire.c
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum { FIN = 1, SYN = 2, RST = 4, ACK = 16 };
enum { ETHER = 14, IP = 20, TCP = 20 };

struct frame {
	int64_t due;
	int length;
	uint8_t data[1600];
};

struct connection {
	int used;
	uint8_t address[4];
	uint16_t port, peerPort;
	uint32_t next, sequence;	/* what we expect, what we send */
	int pending;				/* segments not acknowledged yet */
	int hasTimestamp;
	uint32_t timestamp;
	int64_t bytes, start;
};

static const uint8_t kMAC[6] = { 2, 9, 9, 9, 9, 2 };
static const uint8_t kAddress[4] = { 10, 9, 1, 2 };

static int sSocket;
static double sRate, sDelay;
static struct frame sQueue[65536];
static uint16_t sHead, sTail;
static struct connection sConnections[256];
static uint8_t sGuestMAC[6];

static int64_t
now(void)
{
	struct timespec time;
	clock_gettime(CLOCK_MONOTONIC, &time);
	return time.tv_sec * 1000000000LL + time.tv_nsec;
}

static uint16_t get16(const uint8_t* p) { return p[0] << 8 | p[1]; }
static uint32_t get32(const uint8_t* p)
	{ return (uint32_t)get16(p) << 16 | get16(p + 2); }
static void put16(uint8_t* p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
static void put32(uint8_t* p, uint32_t v)
	{ put16(p, v >> 16); put16(p + 2, v); }

static uint32_t
sum(const uint8_t* data, int length, uint32_t start)
{
	for (; length > 1; length -= 2, data += 2)
		start += get16(data);
	return length > 0 ? start + (data[0] << 8) : start;
}

static uint16_t
checksum(uint32_t sum)
{
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	return ~sum;
}

/* ---- towards the guest ---- */

static void
queue_frame(const uint8_t* data, int length)
{
	struct frame* frame = &sQueue[sTail++];
	frame->due = now() + (int64_t)(sDelay * 1e6);
	frame->length = length;
	memcpy(frame->data, data, length);
}

static void
send_due_frames(void)
{
	while (sHead != sTail && sQueue[sHead].due <= now()) {
		if (send(sSocket, sQueue[sHead].data, sQueue[sHead].length,
				MSG_DONTWAIT) < 0 && errno == EAGAIN)
			break;
		sHead++;
	}
}

static void
send_tcp(struct connection* c, int flags)
{
	uint8_t frame[128] = { 0 };
	uint8_t* ip = frame + ETHER;
	uint8_t* tcp = ip + IP;
	uint8_t* option = tcp + TCP;

	if (flags & SYN) {
		static const uint8_t kOptions[] = { 2, 4, 1460 >> 8, 1460 & 0xff,
			1, 3, 3, 8 };	/* MSS, window scale 8 */
		memcpy(option, kOptions, sizeof(kOptions));
		option += sizeof(kOptions);
	}
	if (c->hasTimestamp) {
		put32(option, 0x0101080a);
		put32(option + 4, now() / 1000000);
		put32(option + 8, c->timestamp);
		option += 12;
	}
	int length = option - tcp;

	memcpy(frame, sGuestMAC, 6);
	memcpy(frame + 6, kMAC, 6);
	put16(frame + 12, 0x0800);

	ip[0] = 0x45;
	put16(ip + 2, IP + length);
	ip[8] = 64;
	ip[9] = 6;
	memcpy(ip + 12, kAddress, 4);
	memcpy(ip + 16, c->address, 4);
	put16(ip + 10, checksum(sum(ip, IP, 0)));

	put16(tcp, c->peerPort);
	put16(tcp + 2, c->port);
	put32(tcp + 4, c->sequence);
	put32(tcp + 8, c->next);
	tcp[12] = (length / 4) << 4;
	tcp[13] = flags;
	put16(tcp + 14, flags & SYN ? 65535 : 32768);
	put16(tcp + 16, checksum(sum(tcp, length, sum(ip + 12, 8, 6 + length))));

	queue_frame(frame, ETHER + IP + length);
	c->pending = 0;
	if (flags & (SYN | FIN))
		c->sequence++;
}

/* ---- from the guest ---- */

static void
receive_tcp(const uint8_t* source, const uint8_t* tcp, int length)
{
	const int headerLength = (tcp[12] >> 4) * 4;
	const int flags = tcp[13];
	const uint32_t sequence = get32(tcp + 4);
	const int bytes = length - headerLength;

	struct connection* c = NULL;
	struct connection* unused = &sConnections[rand() % 256];
	for (int i = 0; i < 256; i++) {
		struct connection* other = &sConnections[i];
		if (!other->used)
			unused = other;
		else if (memcmp(other->address, source, 4) == 0
			&& other->port == get16(tcp) && other->peerPort == get16(tcp + 2))
			c = other;
	}

	int hasTimestamp = 0;
	uint32_t timestamp = 0;
	for (const uint8_t* o = tcp + TCP; o < tcp + headerLength && *o != 0;) {
		if (*o == 1) {
			o++;
			continue;
		}
		if (*o == 8) {
			hasTimestamp = 1;
			timestamp = get32(o + 2);
		}
		if (o[1] < 2)
			break;
		o += o[1];
	}

	if (flags & SYN) {
		c = c != NULL ? c : unused;
		memset(c, 0, sizeof(*c));
		c->used = 1;
		memcpy(c->address, source, 4);
		c->port = get16(tcp);
		c->peerPort = get16(tcp + 2);
		c->next = sequence + 1;
		c->sequence = 1000;
		c->hasTimestamp = hasTimestamp;
		c->timestamp = timestamp;
		c->start = now();
		send_tcp(c, SYN | ACK);
		return;
	}
	if (c == NULL)
		return;
	if (flags & RST) {
		c->used = 0;
		return;
	}
	if (bytes <= 0 && (flags & FIN) == 0)
		return;

	if (sequence != c->next) {
		printf("port %d: out of order by %d\n", c->peerPort,
			(int)(sequence - c->next));
		send_tcp(c, ACK);
		return;
	}

	c->timestamp = timestamp;
	c->next += bytes;
	c->bytes += bytes;
	if (flags & FIN) {
		c->next++;
		printf("port %d: %lld bytes, %.1f Mbit/s\n", c->peerPort,
			(long long)c->bytes, c->bytes * 8e3 / (now() - c->start));
		send_tcp(c, FIN | ACK);
	} else if (++c->pending >= 2)
		send_tcp(c, ACK);
}

static void
receive_frame(uint8_t* frame, int length)
{
	memcpy(sGuestMAC, frame + 6, 6);

	if (get16(frame + 12) == 0x0806 && length >= 42 && frame[21] == 1
		&& memcmp(frame + 38, kAddress, 4) == 0) {
		uint8_t reply[60] = { 0 };
		memcpy(reply, sGuestMAC, 6);
		memcpy(reply + 6, kMAC, 6);
		memcpy(reply + 12, frame + 12, 8);
		reply[21] = 2;
		memcpy(reply + 22, kMAC, 6);
		memcpy(reply + 28, kAddress, 4);
		memcpy(reply + 32, frame + 22, 10);
		queue_frame(reply, sizeof(reply));
		return;
	}

	uint8_t* ip = frame + ETHER;
	if (length < ETHER + IP + 8 || get16(frame + 12) != 0x0800
		|| memcmp(ip + 16, kAddress, 4) != 0)
		return;
	const int headerLength = (ip[0] & 15) * 4;
	const int totalLength = get16(ip + 2);
	uint8_t* data = ip + headerLength;
	if (totalLength > length - ETHER || totalLength < headerLength + 8)
		return;

	if (ip[9] == 6) {
		if (totalLength >= headerLength + TCP)
			receive_tcp(ip + 12, data, totalLength - headerLength);
		return;
	}

	/* send ping requests and UDP packets to port 7 back */
	if (ip[9] == 1 && data[0] == 8) {
		data[0] = 0;
		put16(data + 2, 0);
		put16(data + 2, checksum(sum(data, totalLength - headerLength, 0)));
	} else if (ip[9] == 17 && get16(data + 2) == 7) {
		memcpy(data + 2, data, 2);
		put16(data, 7);
		put16(data + 6, 0);
	} else
		return;
	memcpy(frame, sGuestMAC, 6);
	memcpy(frame + 6, kMAC, 6);
	memcpy(ip + 16, ip + 12, 4);
	memcpy(ip + 12, kAddress, 4);
	queue_frame(frame, ETHER + totalLength);
}

/* ---- main ---- */

static void
wait_until(int64_t time)
{
	struct timespec until = { time / 1000000000, time % 1000000000 };
	clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL);
}

int
main(int argc, char** argv)
{
	if (argc < 6) {
		fprintf(stderr, "usage: wire CONFIG RATE_MBIT DELAY_MS -- COMMAND...\n");
		return 1;
	}
	sRate = atof(argv[2]);
	sDelay = atof(argv[3]);
	FILE* file = fopen(argv[1], "w");
	if (file != NULL) {
		fprintf(file, "%s %s\n", argv[2], argv[3]);
		fclose(file);
	}

	int pair[2];
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) != 0)
		return 1;
	int size = 6000;
	setsockopt(pair[1], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
	size = 1 << 20;
	setsockopt(pair[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));

	/* COMMAND may leave QEMU running and return: this pipe is closed when the
	 * last of them has ended */
	int alive[2];
	if (pipe(alive) != 0)
		return 1;

	if (fork() == 0) {
		dup2(pair[1], 9);
		close(pair[0]);
		close(alive[0]);
		if (pair[1] != 9)
			close(pair[1]);
		execvp(argv[5], argv + 5);
		perror(argv[5]);
		_exit(127);
	}
	close(pair[1]);
	close(alive[1]);
	sSocket = pair[0];
	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_IGN);

	int64_t lineFree = 0, nextConfig = 0;
	while (1) {
		const int64_t time = now();
		if (time > nextConfig) {
			nextConfig = time + 100000000;
			double rate, delay;
			file = fopen(argv[1], "r");
			if (file != NULL) {
				if (fscanf(file, "%lf %lf", &rate, &delay) == 2 && rate > 0) {
					sRate = rate;
					sDelay = delay;
				}
				fclose(file);
			}
			fflush(stdout);
			struct pollfd end = { alive[0], 0, 0 };
			if (poll(&end, 1, 0) > 0)
				return 0;
		}

		send_due_frames();
		if (lineFree > time) {
			int64_t until = lineFree;
			if (sHead != sTail && sQueue[sHead].due < until)
				until = sQueue[sHead].due;
			if (until > time) {
				wait_until(until);
				continue;
			}
		}

		uint8_t frame[2048];
		const int length = recv(sSocket, frame, sizeof(frame), MSG_DONTWAIT);
		if (length < 0) {
			if (errno != EAGAIN)
				return 0;
			/* nothing more on the line: acknowledge what is left */
			for (int i = 0; i < 256; i++) {
				if (sConnections[i].used && sConnections[i].pending > 0)
					send_tcp(&sConnections[i], ACK);
			}
			send_due_frames();
			struct pollfd fd = { sSocket, POLLIN, 0 };
			struct timespec timeout = { 0, sHead != sTail ? 50000 : 1000000 };
			ppoll(&fd, 1, &timeout, NULL);
			continue;
		}
		if (length < ETHER)
			continue;

		/* 24 bytes of preamble, checksum and gap; the line can catch up with
		 * 200 us it was late */
		if (lineFree < time - 200000)
			lineFree = time - 200000;
		lineFree += (int64_t)((length + 24) * 8e3 / sRate);
		receive_frame(frame, length);
	}
}
