/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Writes to a raw disk (or a file) from several threads, reads it back, and
	compares. Each 512 bytes carry their place, their writer, and how often
	they were written, so data that went to the wrong place, came from another
	request, or is old is found.

	The requests have all sizes from one block to 2 MB, single buffers and
	scattered ones, aligned to pages, to 512 bytes, to 4 bytes, and not at
	all: that covers a driver's direct transfers, those split into several
	commands, and those that go through bounce buffers. The threads' buffers
	are kept for the whole run and are touched first, so that on a machine
	with enough memory a part of them lies above 4 GB.

	What is on the disk is lost: it is only written with "--destroy".
*/


#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#include <Drivers.h>
#include <OS.h>


static const size_t kTagBlock = 512;
static const off_t kStretch = 8 * 1024 * 1024;
static const size_t kMaxTransfer = 2 * 1024 * 1024;
static const size_t kMaxShift = 4096;
static const int kMaxThreads = 128;
static const int kMaxVecs = 16;
// how long the requests that are on their way at the end may take
static const bigtime_t kStopTimeout = 60000000;


struct tag {
	uint64	block;
	uint32	thread;
	uint32	generation;
};


struct worker {
	pthread_t	thread;
	int			index;
	bool		started;
	int64		transfers;
	int64		bytes;
	int64		errors;
	int64		wrong;
};


static const char* sPath;
static size_t sBlockSize = 512;
static bool sStop;
static int32 sRunning;


static void
fill(uint8* buffer, uint64 block, uint32 thread, uint32 generation)
{
	for (size_t i = 0; i < kTagBlock; i += sizeof(tag)) {
		const tag value = { block * 1000 + i, thread, generation };
		memcpy(buffer + i, &value, sizeof(value));
	}
}


static bool
matches(const uint8* buffer, uint64 block, uint32 thread, uint32 generation)
{
	for (size_t i = 0; i < kTagBlock; i += sizeof(tag)) {
		tag value;
		memcpy(&value, buffer + i, sizeof(value));
		if (value.block != block * 1000 + i || value.thread != thread
			|| value.generation != generation) {
			return false;
		}
	}
	return true;
}


static uint32
random_below(unsigned& seed, uint32 limit)
{
	return (uint32)rand_r(&seed) % limit;
}


//! Splits the buffer into pieces of whole blocks.
static int
scatter(uint8* buffer, size_t size, iovec* vecs, unsigned& seed)
{
	int count = 0;
	while (size > 0) {
		size_t length = sBlockSize * (1 + random_below(seed, 9));
		if (count == kMaxVecs - 1 || length > size)
			length = size;
		vecs[count].iov_base = buffer;
		vecs[count].iov_len = length;
		count++;
		buffer += length;
		size -= length;
	}
	return count;
}


static void
run(worker* self, int fd, uint8* writeBuffer, uint8* readBuffer,
	uint32* generations)
{
	static const size_t kShifts[] = { 0, 0, 0, 512, 2048, 4, 64, 1, 4092 };

	const uint32 blocks = kStretch / kTagBlock;
	const uint32 unit = sBlockSize / kTagBlock;
	const off_t base = self->index * kStretch;
	unsigned seed = self->index * 7919 + 1;
	uint32 generation = 0;

	while (!__atomic_load_n(&sStop, __ATOMIC_RELAXED)) {
		uint32 count;
		const uint32 kind = random_below(seed, 100);
		if (kind < 60)
			count = 8;
		else if (kind < 70)
			count = 1 + random_below(seed, 16);
		else if (kind < 95)
			count = 8 * (1 + random_below(seed, 64));
		else
			count = 1 + random_below(seed, kMaxTransfer / kTagBlock);
		count = (count + unit - 1) / unit * unit;
		uint32 first = random_below(seed, blocks - count) / unit * unit;
		if (random_below(seed, 4) != 0)
			first &= ~7;

		const bool write = random_below(seed, 2) != 0;
		const size_t size = count * kTagBlock;
		const off_t offset = base + (off_t)first * kTagBlock;
		uint8* buffer = (write ? writeBuffer : readBuffer)
			+ kShifts[random_below(seed, B_COUNT_OF(kShifts))];

		iovec vecs[kMaxVecs];
		int vecCount = 0;
		if (random_below(seed, 4) == 0)
			vecCount = scatter(buffer, size, vecs, seed);

		ssize_t done;
		if (write) {
			generation++;
			for (uint32 i = 0; i < count; i++) {
				fill(buffer + i * kTagBlock, first + i, self->index,
					generation);
			}
			done = vecCount > 0 ? writev_pos(fd, offset, vecs, vecCount)
				: pwrite(fd, buffer, size, offset);
			// (after an error the content is not known)
			for (uint32 i = 0; i < count; i++) {
				generations[first + i]
					= done == (ssize_t)size ? generation : 0;
			}
		} else {
			memset(buffer, 0xee, size);
			done = vecCount > 0 ? readv_pos(fd, offset, vecs, vecCount)
				: pread(fd, buffer, size, offset);
		}

		if (done != (ssize_t)size) {
			if (self->errors++ == 0) {
				printf("thread %d: %s of %lu bytes at %lld returned %ld: %s\n",
					self->index, write ? "write" : "read",
					(unsigned long)size, (long long)offset, (long)done,
					strerror(errno));
			}
			if (self->errors > 1000)
				return;
			continue;
		}

		for (uint32 i = 0; !write && i < count; i++) {
			if (generations[first + i] == 0
				|| matches(buffer + i * kTagBlock, first + i, self->index,
					generations[first + i])) {
				continue;
			}
			if (self->wrong++ == 0) {
				tag found;
				memcpy(&found, buffer + i * kTagBlock, sizeof(found));
				printf("thread %d: block %" B_PRIu32 " (read of %" B_PRIu32
					" from %" B_PRIu32 "), written %" B_PRIu32 " times, has "
					"block %" B_PRIu64 " of thread %" B_PRIu32 ", written %"
					B_PRIu32 " times\n", self->index, first + i, count, first,
					generations[first + i], found.block / 1000, found.thread,
					found.generation);
			}
		}
		self->transfers++;
		self->bytes += size;
	}
}


static void*
worker_thread(void* data)
{
	worker* self = (worker*)data;
	const size_t bufferSize = kMaxTransfer + kMaxShift;
	void* writeBuffer = NULL;
	void* readBuffer = NULL;
	uint32* generations = (uint32*)calloc(kStretch / kTagBlock, sizeof(uint32));
	int fd = open(sPath, O_RDWR);
	if (fd < 0 || generations == NULL
		|| posix_memalign(&writeBuffer, B_PAGE_SIZE, bufferSize) != 0
		|| posix_memalign(&readBuffer, B_PAGE_SIZE, bufferSize) != 0) {
		printf("thread %d: could not start\n", self->index);
		self->errors++;
	} else {
		memset(writeBuffer, 0, bufferSize);
		memset(readBuffer, 0, bufferSize);
		run(self, fd, (uint8*)writeBuffer, (uint8*)readBuffer, generations);
	}

	if (fd >= 0)
		close(fd);
	free(writeBuffer);
	free(readBuffer);
	free(generations);
	atomic_add(&sRunning, -1);
	return NULL;
}


int
main(int argc, char** argv)
{
	int threads = 8;
	int seconds = 10;
	bool destroy = false;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--destroy") == 0)
			destroy = true;
		else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc)
			threads = atoi(argv[++i]);
		else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc)
			seconds = atoi(argv[++i]);
		else if (argv[i][0] != '-' && sPath == NULL)
			sPath = argv[i];
		else
			sPath = "";
	}
	if (sPath == NULL || sPath[0] == '\0' || !destroy || threads < 1
		|| threads > kMaxThreads || seconds < 1) {
		fprintf(stderr, "Usage: %s --destroy [-t THREADS] [-s SECONDS] "
			"DEVICE\nTests a raw disk, or a file, by writing to it. What is on "
			"it is lost.\n", argv[0]);
		return 1;
	}

	int fd = open(sPath, O_RDWR);
	struct stat stat;
	if (fd < 0 || fstat(fd, &stat) != 0) {
		fprintf(stderr, "could not open %s: %s\n", sPath, strerror(errno));
		return 1;
	}
	off_t size = stat.st_size;
	device_geometry geometry;
	if (ioctl(fd, B_GET_GEOMETRY, &geometry, sizeof(geometry)) == 0) {
		sBlockSize = geometry.bytes_per_sector;
		size = (off_t)geometry.bytes_per_sector * geometry.sectors_per_track
			* geometry.cylinder_count * geometry.head_count;
	}
	close(fd);
	if (size < threads * kStretch || sBlockSize < kTagBlock
		|| sBlockSize > 4096) {
		fprintf(stderr, "%s has %lld bytes in blocks of %lu: %lld bytes needed "
			"for %d threads\n", sPath, (long long)size,
			(unsigned long)sBlockSize, (long long)(threads * kStretch),
			threads);
		return 1;
	}

	static worker workers[kMaxThreads];
	int64 errors = 0;
	for (int i = 0; i < threads; i++) {
		workers[i].index = i;
		atomic_add(&sRunning, 1);
		if (pthread_create(&workers[i].thread, NULL, worker_thread,
				&workers[i]) == 0) {
			workers[i].started = true;
		} else {
			atomic_add(&sRunning, -1);
			errors++;
		}
	}

	const bigtime_t end = system_time() + seconds * 1000000LL;
	while (system_time() < end && atomic_get(&sRunning) > 0)
		snooze(50000);
	__atomic_store_n(&sStop, true, __ATOMIC_RELAXED);
	while (atomic_get(&sRunning) > 0) {
		if (system_time() > end + kStopTimeout) {
			printf("FAILED: %" B_PRId32 " threads still wait for their "
				"request\n", atomic_get(&sRunning));
			fflush(stdout);
			_exit(1);
		}
		snooze(10000);
	}

	int64 transfers = 0, bytes = 0, wrong = 0;
	for (int i = 0; i < threads; i++) {
		if (!workers[i].started)
			continue;
		pthread_join(workers[i].thread, NULL);
		transfers += workers[i].transfers;
		bytes += workers[i].bytes;
		errors += workers[i].errors;
		wrong += workers[i].wrong;
	}

	const bool ok = errors == 0 && wrong == 0 && transfers > 0;
	printf("%s: %d threads, %" B_PRId64 " transfers, %" B_PRId64 " MB, %"
		B_PRId64 " errors, %" B_PRId64 " wrong blocks: %s\n", sPath, threads,
		transfers, bytes / 1000000, errors, wrong, ok ? "ok" : "FAILED");
	return ok ? 0 : 1;
}
