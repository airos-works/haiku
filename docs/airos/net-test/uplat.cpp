/*
 * uplat: how long does a small packet wait while an upload runs?
 *
 *	uplat ADDRESS STREAMS SECONDS
 *
 * Uploads with STREAMS TCP connections to the ports from 9001 on (any sink),
 * and sends a UDP packet to port 7 (echo) every 10 ms meanwhile. Prints the
 * throughput, the echo times and the CPU time per second. wire.c is a peer
 * for it. Build on Haiku: g++ -O2 -o uplat uplat.cpp -lnetwork
 */

#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <vector>

#include <OS.h>


static const int kMaxStreams = 64;

static const char* sAddress;
static volatile bool sQuit;
static int64 sSent[kMaxStreams];


static sockaddr_in
address_for(int port)
{
	sockaddr_in address = {};
	address.sin_len = sizeof(address);
	address.sin_family = AF_INET;
	address.sin_port = htons(port);
	inet_pton(AF_INET, sAddress, &address.sin_addr);
	return address;
}


static void*
upload(void* data)
{
	const long index = (long)data;
	const int fd = socket(AF_INET, SOCK_STREAM, 0);
	const sockaddr_in address = address_for(9001 + index);
	if (connect(fd, (const sockaddr*)&address, sizeof(address)) != 0) {
		printf("connect: %s\n", strerror(errno));
		close(fd);
		return NULL;
	}
	const timeval timeout = {1, 0};
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

	static const char kData[65536] = {};
	while (!sQuit) {
		const ssize_t bytes = write(fd, kData, sizeof(kData));
		if (bytes > 0)
			atomic_add64(&sSent[index], bytes);
		else if (bytes < 0 && errno != EWOULDBLOCK) {
			printf("write: %s\n", strerror(errno));
			break;
		}
	}
	close(fd);
	return NULL;
}


static int64
total_sent()
{
	int64 sum = 0;
	for (int i = 0; i < kMaxStreams; i++)
		sum += atomic_get64(&sSent[i]);
	return sum;
}


static bigtime_t
cpu_time()
{
	system_info system;
	get_system_info(&system);
	std::vector<cpu_info> infos(system.cpu_count);
	get_cpu_info(0, system.cpu_count, &infos[0]);
	bigtime_t sum = 0;
	for (size_t i = 0; i < infos.size(); i++)
		sum += infos[i].active_time;
	return sum;
}


int
main(int argc, char** argv)
{
	if (argc != 4) {
		fprintf(stderr, "usage: %s ADDRESS STREAMS SECONDS\n", argv[0]);
		return 1;
	}
	sAddress = argv[1];
	const int streams = std::min(atoi(argv[2]), kMaxStreams);
	const bigtime_t duration = (bigtime_t)(atof(argv[3]) * 1000000);

	pthread_t threads[kMaxStreams];
	for (long i = 0; i < streams; i++)
		pthread_create(&threads[i], NULL, upload, (void*)i);

	const int fd = socket(AF_INET, SOCK_DGRAM, 0);
	const sockaddr_in address = address_for(7);
	connect(fd, (const sockaddr*)&address, sizeof(address));
	const timeval timeout = {2, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

	snooze(1000000);
		// slow start is over

	std::vector<bigtime_t> times;
	int lost = 0;
	const int64 sentBefore = total_sent();
	const bigtime_t cpuBefore = cpu_time();
	const bigtime_t start = system_time();
	for (int32 sequence = 1; system_time() - start < duration; sequence++) {
		const bigtime_t sentAt = system_time();
		send(fd, &sequence, sizeof(sequence), 0);
		int32 answer = 0;
		while (recv(fd, &answer, sizeof(answer), 0) == sizeof(answer)
			&& answer != sequence) {
		}
		if (answer == sequence)
			times.push_back(system_time() - sentAt);
		else
			lost++;
		snooze(10000);
	}
	const bigtime_t elapsed = system_time() - start;
	const int64 sent = total_sent() - sentBefore;
	const bigtime_t cpu = cpu_time() - cpuBefore;

	sQuit = true;
	for (int i = 0; i < streams; i++)
		pthread_join(threads[i], NULL);

	if (times.empty()) {
		printf("no echo from %s\n", sAddress);
		return 1;
	}
	std::sort(times.begin(), times.end());
	printf("%d streams: %.1f Mbit/s, echo median %.2f ms, 95%% within %.2f ms, "
		"max %.2f ms, %d lost, %.2f CPUs\n", streams, sent * 8.0 / elapsed,
		times[times.size() / 2] / 1000.0,
		times[times.size() * 95 / 100] / 1000.0, times.back() / 1000.0, lost,
		(double)cpu / elapsed);
	return 0;
}
