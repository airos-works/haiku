/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	sync() and fsync() while a BFS disk image on a BFS volume is in use
	(airos-works/haiku#529).

	The image's journal flushes its "drive", which is an fsync() of the image
	file, and needs the journal of the volume the image is on. When the block
	cache's notifier thread did that, and sync() waited for this thread with
	that journal locked, nothing could write to a disk anymore.

	It also deletes files that are still being written: the thread that reports
	a disk's finished transfers removed them itself, and waited for the journal,
	and so for the disk (airos-works/haiku#531).

	The test creates an image, mounts it, and lets threads change both volumes
	while others call sync() and fsync(). It fails when none of them gets on
	anymore; a single sync() may take long next to busy writers. At the end the
	image is unmounted, mounted again, and checked for its files.

	bfs_image_sync_test [-t SECONDS] [DIRECTORY]
		DIRECTORY on a BFS volume with 200 MB of free space

	If it fails with "no progress", the system has to be restarted.
*/


#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <OS.h>
#include <fs_volume.h>


static const off_t kImageSize = 128LL * 1024 * 1024;
static const int32 kInnerThreads = 2;
static const int32 kOuterThreads = 1;
static const int32 kSyncThreads = 2;
static const int32 kThreads = kInnerThreads + kOuterThreads + kSyncThreads;
static const int32 kFiles = 8;
	// for each thread; sync() is over sooner with few of them
static const int32 kKeptFiles = 50;
static const bigtime_t kMaxPause = 30 * 1000000LL;
	// without any progress of any thread


struct worker {
	pthread_t	thread;
	char		directory[B_PATH_NAME_LENGTH];
		// empty: calls sync()
	int32		steps;
	int32		errors;
	bigtime_t	longest;
		// time of a sync()
};


static int32 sStop;


static bool
write_file(const char* path, int32 value, bool sync)
{
	char buffer[3000];
	memset(buffer, value, sizeof(buffer));

	int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (fd < 0)
		return false;
	bool ok = write(fd, buffer, sizeof(buffer)) == (ssize_t)sizeof(buffer);
	if (sync && fsync(fd) != 0)
		ok = false;
	return close(fd) == 0 && ok;
}


static void*
work(void* _worker)
{
	worker* self = (worker*)_worker;
	char path[B_PATH_NAME_LENGTH];

	for (int32 i = 0; atomic_get(&sStop) == 0; i++) {
		if (self->directory[0] == '\0') {
			bigtime_t start = system_time();
			sync();
			self->longest = max_c(self->longest, system_time() - start);
		} else {
			snprintf(path, sizeof(path), "%s/%" B_PRId32, self->directory,
				i % kFiles);
			bool ok = i % (2 * kFiles) < kFiles
				? write_file(path, i, i % 4 == 0) : unlink(path) == 0;
			if (!ok) {
				if (atomic_add(&self->errors, 1) == 0)
					fprintf(stderr, "%s: %s\n", path, strerror(errno));
			}
		}
		atomic_add(&self->steps, 1);
	}
	return NULL;
}


static bool
check_kept_files(const char* mountPoint, bool write)
{
	for (int32 i = 0; i < kKeptFiles; i++) {
		char path[B_PATH_NAME_LENGTH];
		snprintf(path, sizeof(path), "%s/kept%" B_PRId32, mountPoint, i);
		if (write) {
			if (!write_file(path, i + 1, false)) {
				fprintf(stderr, "writing %s: %s\n", path, strerror(errno));
				return false;
			}
			continue;
		}

		char buffer[3000];
		int fd = open(path, O_RDONLY);
		ssize_t bytesRead = fd >= 0 ? read(fd, buffer, sizeof(buffer)) : -1;
		close(fd);
		bool ok = bytesRead == (ssize_t)sizeof(buffer);
		for (ssize_t j = 0; ok && j < bytesRead; j++)
			ok = buffer[j] == (char)(i + 1);
		if (!ok) {
			fprintf(stderr, "%s has the wrong contents\n", path);
			return false;
		}
	}
	return true;
}


int
main(int argc, char** argv)
{
	int32 seconds = 60;
	int option;
	while ((option = getopt(argc, argv, "t:")) != -1) {
		if (option != 't') {
			fprintf(stderr, "usage: %s [-t SECONDS] [DIRECTORY]\n", argv[0]);
			return 2;
		}
		seconds = atoi(optarg);
	}
	const char* base = optind < argc ? argv[optind] : ".";

	char directory[B_PATH_NAME_LENGTH];
	char image[B_PATH_NAME_LENGTH];
	char mountPoint[B_PATH_NAME_LENGTH];
	char command[2 * B_PATH_NAME_LENGTH];
	if (realpath(base, command) == NULL) {
		fprintf(stderr, "%s: %s\n", base, strerror(errno));
		return 2;
	}
	snprintf(directory, sizeof(directory), "%.900s/image_sync_test.%d",
		command, (int)getpid());
	snprintf(image, sizeof(image), "%.950s/image", directory);
	snprintf(mountPoint, sizeof(mountPoint), "%.950s/mounted", directory);
	mkdir(directory, 0755);
	mkdir(mountPoint, 0755);

	int fd = open(image, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (fd < 0 || ftruncate(fd, kImageSize) != 0 || fsync(fd) != 0) {
		fprintf(stderr, "creating %s: %s\n", image, strerror(errno));
		return 1;
	}
	close(fd);

	snprintf(command, sizeof(command),
		"mkfs -t bfs -q \"%s\" image_sync_test > /dev/null", image);
	if (system(command) != 0) {
		fprintf(stderr, "could not initialize the image\n");
		return 1;
	}

	dev_t device = fs_mount_volume(mountPoint, image, "bfs", 0, NULL);
	if (device < 0) {
		fprintf(stderr, "mounting the image: %s\n", strerror(device));
		return 1;
	}

	bool ok = check_kept_files(mountPoint, true);

	static worker workers[kThreads];
	for (int32 i = 0; i < kThreads; i++) {
		if (i < kInnerThreads + kOuterThreads) {
			snprintf(workers[i].directory, sizeof(workers[i].directory),
				"%.950s/files%" B_PRId32,
				i < kInnerThreads ? mountPoint : directory, i);
			mkdir(workers[i].directory, 0755);
		}
		pthread_create(&workers[i].thread, NULL, &work, &workers[i]);
	}

	const bigtime_t end = system_time() + seconds * 1000000LL;
	bigtime_t lastProgress = system_time();
	bigtime_t longestPause = 0;
	int32 lastSteps = 0;
	while (system_time() < end) {
		snooze(100000);
		int32 steps = 0;
		for (int32 i = 0; i < kThreads; i++)
			steps += atomic_get(&workers[i].steps);

		const bigtime_t pause = system_time() - lastProgress;
		longestPause = max_c(longestPause, pause);
		if (steps != lastSteps) {
			lastSteps = steps;
			lastProgress = system_time();
		} else if (pause > kMaxPause) {
			printf("no progress for %d seconds after %" B_PRId32 " steps\n"
				"FAILED\n", (int)(kMaxPause / 1000000), steps);
			fflush(stdout);
			_exit(1);
		}
	}

	atomic_set(&sStop, 1);
	int32 steps[3] = {};
	bigtime_t longestSync = 0;
	for (int32 i = 0; i < kThreads; i++) {
		pthread_join(workers[i].thread, NULL);
		steps[i < kInnerThreads ? 0 : i < kInnerThreads + kOuterThreads
			? 1 : 2] += workers[i].steps;
		longestSync = max_c(longestSync, workers[i].longest);
		if (workers[i].errors != 0) {
			printf("%" B_PRId32 " errors in %s\n", workers[i].errors,
				workers[i].directory);
			ok = false;
		}
	}
	printf("%" B_PRId32 " changes on the image, %" B_PRId32 " next to it, %"
		B_PRId32 " sync() of up to %" B_PRIdBIGTIME " ms, longest pause %"
		B_PRIdBIGTIME " ms\n", steps[0], steps[1], steps[2],
		longestSync / 1000, longestPause / 1000);

	// what was written before must still be there

	status_t status = fs_unmount_volume(mountPoint, 0);
	if (status == B_OK) {
		device = fs_mount_volume(mountPoint, image, "bfs", 0, NULL);
		status = device < 0 ? device : B_OK;
	}
	if (status != B_OK) {
		fprintf(stderr, "mounting the image again: %s\n", strerror(status));
		ok = false;
	} else {
		ok = check_kept_files(mountPoint, false) && ok;
		snprintf(command, sizeof(command), "checkfs -c \"%s\" > /dev/null",
			mountPoint);
		if (system(command) != 0) {
			fprintf(stderr, "checkfs found errors on the image\n");
			ok = false;
		}
		fs_unmount_volume(mountPoint, 0);
	}

	snprintf(command, sizeof(command), "rm -rf \"%s\"", directory);
	system(command);

	printf("%s\n", ok ? "passed" : "FAILED");
	return ok ? 0 : 1;
}
