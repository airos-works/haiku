/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Unmounts a volume right after it was mounted, while someone looks at it
	(airos-works/haiku#624), and volumes that are in use.

	Mounting a volume makes the mount_server, Tracker, and others ask for its
	name and size, which uses its root directory for a moment. A thread does
	that all the time here. The unmount has to work at the first try anyway.
	When a program uses the volume, it must fail, and at once.

	unmount_busy_test [-n ROUNDS] [-f FILE SYSTEM] [DIRECTORY]
		DIRECTORY with 20 MB of free space, /tmp if there is none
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
#include <fs_info.h>
#include <fs_volume.h>

#include <DiskDeviceRoster.h>


static const off_t kImageSize = 16 * 1024 * 1024;
static const bigtime_t kFast = 10000;
	// less than the kernel waits for a volume nobody uses

static char sImage[1024];
static char sMount[1024];
static char sFile[1100];
static const char* sFileSystem = "bfs";


static bool
mount()
{
	dev_t device = fs_mount_volume(sMount, sImage, sFileSystem, 0, NULL);
	if (device >= 0)
		return true;
	fprintf(stderr, "mount: %s\n", strerror(device));
	return false;
}


//!	Asks for the data of all volumes again and again.
static status_t
look_at_volumes(void* _quit)
{
	volatile bool* quit = (volatile bool*)_quit;
	while (!*quit) {
		int32 cookie = 0;
		dev_t device;
		fs_info info;
		while ((device = next_dev(&cookie)) >= 0)
			fs_stat_dev(device, &info);
	}
	return B_OK;
}


//!	Unmounts the volume for certain. Returns how often it was busy before.
static int
unmount()
{
	for (int tries = 0; tries < 100; tries++) {
		status_t status = fs_unmount_volume(sMount, 0);
		if (status == B_OK)
			return tries;
		if (status != B_BUSY) {
			fprintf(stderr, "unmount: %s\n", strerror(status));
			break;
		}
		snooze(50000);
	}
	fprintf(stderr, "could not unmount %s\n", sMount);
	exit(1);
}


//!	The volume is in use: unmounting it has to fail without much ado.
static bool
expect_busy(const char* what, bigtime_t limit = kFast)
{
	// The shortest one counts: this may not be the only program that runs.
	bigtime_t shortest = B_INFINITE_TIMEOUT;
	for (int i = 0; i < 5; i++) {
		const bigtime_t start = system_time();
		status_t status = fs_unmount_volume(sMount, 0);
		const bigtime_t time = system_time() - start;
		if (status != B_BUSY) {
			printf("%s: unmount says \"%s\" instead of busy: FAILED\n", what,
				strerror(status));
			if (status == B_OK)
				mount();
			return false;
		}
		shortest = min_c(shortest, time);
	}

	printf("%s: busy after %.1f ms%s\n", what, shortest / 1000.0,
		shortest < limit ? "" : ": FAILED");
	return shortest < limit;
}


int
main(int argc, char** argv)
{
	int rounds = 200;
	int option;
	while ((option = getopt(argc, argv, "n:f:")) != -1) {
		if (option == 'n')
			rounds = atoi(optarg);
		else if (option == 'f')
			sFileSystem = optarg;
		else {
			fprintf(stderr, "usage: %s [-n rounds] [-f file system] "
				"[directory]\n", argv[0]);
			return 1;
		}
	}
	const char* directory = optind < argc ? argv[optind] : "/tmp";
	snprintf(sImage, sizeof(sImage), "%s/unmount_busy_test.image", directory);
	snprintf(sMount, sizeof(sMount), "%s/unmount_busy_test.mount", directory);
	snprintf(sFile, sizeof(sFile), "%s/file", sMount);

	int fd = open(sImage, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || ftruncate(fd, kImageSize) != 0
		|| (mkdir(sMount, 0755) != 0 && errno != EEXIST)) {
		perror(sImage);
		return 1;
	}
	close(fd);
	char command[2048];
	snprintf(command, sizeof(command), "mkfs -t %s -q \"%s\" busy_test "
		">/dev/null", sFileSystem, sImage);
	if (system(command) != 0) {
		fprintf(stderr, "mkfs failed\n");
		return 1;
	}

	int failed = 0;

	// 1. Mount, write a file, unmount

	volatile bool quit = false;
	thread_id looker = spawn_thread(&look_at_volumes, "look at volumes",
		B_NORMAL_PRIORITY, (void*)&quit);
	resume_thread(looker);

	int busy = 0;
	bigtime_t longest = 0;
	for (int i = 0; i < rounds; i++) {
		if (!mount())
			return 1;
		if (i % 2 == 0) {
			fd = open(sFile, O_RDWR | O_CREAT, 0644);
			if (fd < 0 || write(fd, sFile, sizeof(sFile)) < 0) {
				perror(sFile);
				failed++;
			}
			close(fd);
		}
		const bigtime_t start = system_time();
		if (unmount() != 0)
			busy++;
		longest = max_c(longest, system_time() - start);
	}
	quit = true;
	wait_for_thread(looker, NULL);
	printf("unmounted %d times right after mounting: %d times busy, longest "
		"%.1f ms%s\n", rounds, busy, longest / 1000.0,
		busy == 0 ? "" : ": FAILED");
	if (busy != 0)
		failed++;

	// 2. Someone uses the volume

	if (!mount())
		return 1;
	snooze(1000000);

	fd = open(sFile, O_RDWR);
	if (!expect_busy("open file"))
		failed++;

	char* address = (char*)mmap(NULL, 100, PROT_READ, MAP_SHARED, fd, 0);
	close(fd);
	if (address == MAP_FAILED || address[0] != sFile[0]
		|| !expect_busy("shared mapping")) {
		failed++;
	}
	munmap(address, 100);

	fd = open(sFile, O_RDWR);
	address = (char*)mmap(NULL, 100, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
	close(fd);
	if (address == MAP_FAILED || !expect_busy("private mapping"))
		failed++;
	munmap(address, 100);

	fd = open(sMount, O_RDONLY);
	if (!expect_busy("open root directory", 100000)) {
		// (that gets a moment, as system servers open it only briefly)
		failed++;
	}
	close(fd);

	int pipes[2];
	if (pipe(pipes) != 0)
		return 1;
	pid_t child = fork();
	if (child == 0) {
		close(pipes[1]);
		chdir(sMount);
		char byte;
		read(pipes[0], &byte, 1);
		_exit(0);
	}
	close(pipes[0]);
	snooze(200000);
	if (!expect_busy("current directory"))
		failed++;
	close(pipes[1]);
	waitpid(child, NULL, 0);

	BDiskDeviceRoster roster;
	truncate(sFile, 1024 * 1024);
	partition_id id = roster.RegisterFileDevice(sFile);
	if (id < 0 || !expect_busy("registered disk image"))
		failed++;
	roster.UnregisterFileDevice(id);

	unmount();
	unlink(sImage);
	rmdir(sMount);
	printf("%s\n", failed == 0 ? "PASSED" : "FAILED");
	return failed == 0 ? 0 : 1;
}
