/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Several processes append records to the same file with O_APPEND, like to a
	log file, while two more read what is added. In the end all records must be
	there, each of them once, whole, and those of a process in their order. The
	readers must only ever see whole records.

	Usage: bfs_append_test <directory> [seconds [processes]]
*/


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const int kMaxWriters = 32;
static const int kReaders = 2;
static const uint32 kMagic = 0x7265636f;
static const size_t kMaxRecord = 200 * 1024;
static const off_t kMaxFileSize = 32 * 1024 * 1024;


struct record {
	uint32	magic;
	uint32	writer;
	uint32	number;
	uint32	length;
		// with this header
};

struct shared_state {
	int32	stop;
	int32	errors;
	uint32	written[kMaxWriters];
	int64	bytes;
};

static shared_state* sState;
static char sPath[B_PATH_NAME_LENGTH];


static inline uint8
byte_for(const record& header, uint32 offset)
{
	return header.writer * 37 + header.number * 11 + offset * 7 + offset / 251;
}


static void
fail(const char* what)
{
	const int error = errno;
	if (atomic_add(&sState->errors, 1) < 10)
		fprintf(stderr, "%s (%s)\n", what, strerror(error));
}


static int
append_records(int writer, uint32 random)
{
	uint8* buffer = (uint8*)malloc(kMaxRecord);
	// (one of them only sets the flag later)
	int fd = open(sPath, O_WRONLY | (writer == 0 ? 0 : O_APPEND));
	if (fd < 0 || buffer == NULL) {
		fail("could not open the file");
		return 1;
	}
	if (writer == 0 && fcntl(fd, F_SETFL, O_APPEND) != 0)
		fail("F_SETFL");

	record& header = *(record*)buffer;
	header.magic = kMagic;
	header.writer = writer;
	for (header.number = 0; atomic_get(&sState->stop) == 0; header.number++) {
		random = random * 1664525 + 1013904223;
		const uint32 value = random >> 8;
		header.length = sizeof(record) + (value % 64 == 0
			? value % (kMaxRecord - sizeof(record)) : value % 400);
		for (uint32 i = sizeof(record); i < header.length; i++)
			buffer[i] = byte_for(header, i);

		const ssize_t written = write(fd, buffer, header.length);
		if (written != (ssize_t)header.length) {
			fail("a record was not written");
			break;
		}
		atomic_add64(&sState->bytes, written);
		sState->written[writer] = header.number + 1;
		if (lseek(fd, 0, SEEK_CUR) < (off_t)header.length)
			fail("wrong position after a write");
	}
	close(fd);
	return 0;
}


/*!	Checks the records from \a offset to \a end, and moves \a offset on.
	\a next has the number of the next record of each process.
*/
static bool
check_records(int fd, off_t& offset, off_t end, uint32* next, uint8* buffer,
	const char* who)
{
	while (offset < end) {
		record& header = *(record*)buffer;
		const char* error = NULL;
		if (pread(fd, buffer, sizeof(record), offset) != sizeof(record))
			error = "the header is not whole";
		else if (header.magic != kMagic || header.writer >= kMaxWriters
			|| header.length < sizeof(record) || header.length > kMaxRecord)
			error = "no record";
		else if (header.number != next[header.writer])
			error = "not the next record of this process";
		else if (offset + header.length > end)
			error = "a part of a record";
		else if (pread(fd, buffer, header.length, offset)
				!= (ssize_t)header.length)
			error = "could not read all of it";
		else {
			const record copy = header;
			for (uint32 i = sizeof(record); i < copy.length; i++) {
				if (buffer[i] != byte_for(copy, i)) {
					error = "wrong contents";
					break;
				}
			}
		}
		if (error != NULL) {
			if (atomic_add(&sState->errors, 1) < 10) {
				fprintf(stderr, "%s: at %" B_PRIdOFF " of %" B_PRIdOFF ": %s "
					"(process %" B_PRIu32 ", number %" B_PRIu32 ")\n", who,
					offset, end, error, header.writer, header.number);
			}
			return false;
		}
		next[header.writer]++;
		offset += header.length;
	}
	return true;
}


static int
follow()
{
	uint8* buffer = (uint8*)malloc(kMaxRecord);
	int fd = open(sPath, O_RDONLY);
	if (fd < 0 || buffer == NULL) {
		fail("could not open the file to read");
		return 1;
	}
	uint32 next[kMaxWriters] = {};
	off_t offset = 0;
	while (atomic_get(&sState->stop) == 0) {
		struct stat st;
		if (fstat(fd, &st) != 0) {
			fail("fstat");
			return 1;
		}
		if (!check_records(fd, offset, st.st_size, next, buffer, "reader"))
			return 1;
	}
	return 0;
}


static int64
run_round(int writers, bigtime_t end, uint32 seed)
{
	memset(sState, 0, sizeof(shared_state));
	int fd = open(sPath, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		perror(sPath);
		return -1;
	}

	pid_t children[kMaxWriters + kReaders];
	for (int i = 0; i < writers + kReaders; i++) {
		children[i] = fork();
		if (children[i] == 0) {
			alarm(300);
			_exit(i < writers ? append_records(i, seed * 101 + i) : follow());
		}
		if (children[i] < 0) {
			perror("fork");
			sState->stop = 1;
			return -1;
		}
	}
	while (system_time() < end && atomic_get64(&sState->bytes) < kMaxFileSize
		&& atomic_get(&sState->errors) == 0) {
		snooze(20000);
	}
	atomic_set(&sState->stop, 1);

	bool failed = false;
	for (int i = 0; i < writers + kReaders; i++) {
		int status;
		if (waitpid(children[i], &status, 0) < 0 || !WIFEXITED(status)
			|| WEXITSTATUS(status) != 0) {
			failed = true;
		}
	}

	struct stat st;
	uint32 next[kMaxWriters] = {};
	off_t offset = 0;
	uint8* buffer = (uint8*)malloc(kMaxRecord);
	if (fstat(fd, &st) != 0 || st.st_size != sState->bytes) {
		fprintf(stderr, "%" B_PRId64 " bytes were written, the file has %"
			B_PRIdOFF "\n", sState->bytes, st.st_size);
		failed = true;
	}
	if (!check_records(fd, offset, st.st_size, next, buffer, "in the end"))
		failed = true;
	int64 records = 0;
	for (int i = 0; i < writers; i++) {
		records += next[i];
		if (next[i] != sState->written[i]) {
			fprintf(stderr, "process %d wrote %" B_PRIu32 " records, %"
				B_PRIu32 " are there\n", i, sState->written[i], next[i]);
			failed = true;
		}
	}
	free(buffer);
	close(fd);
	unlink(sPath);
	return failed || sState->errors != 0 ? -1 : records;
}


int
main(int argc, char** argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <directory> [seconds [processes]]\n",
			argv[0]);
		return 1;
	}
	const int seconds = argc > 2 ? atoi(argv[2]) : 10;
	const int writers = min_c(max_c(argc > 3 ? atoi(argv[3]) : 6, 1),
		kMaxWriters);
	snprintf(sPath, sizeof(sPath), "%s/append", argv[1]);

	sState = (shared_state*)mmap(NULL, sizeof(shared_state),
		PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (sState == MAP_FAILED) {
		perror("mmap");
		return 1;
	}

	const bigtime_t end = system_time() + seconds * 1000000LL;
	int64 records = 0;
	int rounds = 0;
	while (system_time() < end) {
		const int64 result = run_round(writers, end, rounds + 1);
		if (result < 0) {
			printf("FAILED in round %d\n", rounds + 1);
			return 1;
		}
		records += result;
		rounds++;
	}
	printf("%" B_PRId64 " records of %d processes in %d files\nPASSED\n",
		records, writers, rounds);
	return 0;
}
