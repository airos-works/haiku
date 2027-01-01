/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Initializes a volume in a disk image again and again, and tries to mount one
	that is damaged: neither must leave anything behind in the kernel. What can
	be counted are threads ("bfs log flusher") and semaphores.

	Usage: bfs_initialize_leak_test [directory [rounds]]
*/


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <OS.h>
#include <fs_volume.h>


static const off_t kImageSize = 16 * 1024 * 1024;
static const off_t kRootInodeOffset = 512 + 116;
	// of root_dir in the superblock: see disk_super_block


struct counts {
	int32	flushers;
	int32	semaphores;
	int64	pages;
};


static counts
count()
{
	snooze(300000);
		// threads need a moment to go away

	counts result = {};
	int32 cookie = 0;
	thread_info thread;
	while (get_next_thread_info(B_SYSTEM_TEAM, &cookie, &thread) == B_OK) {
		if (strncmp(thread.name, "bfs log flusher", 15) == 0)
			result.flushers++;
	}
	system_info info;
	get_system_info(&info);
	result.semaphores = info.used_sems;
	result.pages = info.used_pages;
	return result;
}


//! Waits until other programs, as those started at boot, no longer matter much.
static void
wait_for_quiet_system()
{
	int32 semaphores = count().semaphores;
	for (int quiet = 0, tries = 0; quiet < 3 && tries < 60; tries++) {
		snooze(500000);
		const int32 now = count().semaphores;
		quiet = now == semaphores ? quiet + 1 : 0;
		semaphores = now;
	}
}


static bool
compare(const char* what, const counts& before, int rounds)
{
	const counts after = count();
	const int32 flushers = after.flushers - before.flushers;
	const int32 semaphores = after.semaphores - before.semaphores;
	// (others may create or delete a semaphore meanwhile)
	const bool ok = flushers == 0 && semaphores < rounds;
	printf("%s %s, %d times: %" B_PRId32 " more threads, %" B_PRId32
		" more semaphores (%" B_PRId64 " kB more memory in use)\n",
		ok ? "ok  " : "FAIL", what, rounds, flushers, semaphores,
		(after.pages - before.pages) * B_PAGE_SIZE / 1024);
	return ok;
}


/*!	The semaphores are counted for the whole system, so other programs can spoil
	a measurement. What is really left behind is there each time.
*/
template<typename Function>
static bool
check(const char* what, int rounds, Function function)
{
	for (int attempt = 0; attempt < 3; attempt++) {
		wait_for_quiet_system();
		const counts before = count();
		for (int i = 0; i < rounds; i++) {
			if (!function()) {
				printf("FAIL %s: did not work in round %d\n", what, i);
				return false;
			}
		}
		if (compare(what, before, rounds))
			return true;
	}
	return false;
}


int
main(int argc, char** argv)
{
	const char* directory = argc > 1 ? argv[1] : "/tmp";
	const int rounds = argc > 2 ? atoi(argv[2]) : 10;

	char image[1024];
	char mountPoint[1024];
	char command[1200];
	snprintf(image, sizeof(image), "%s/initialize_leak_test.image", directory);
	snprintf(mountPoint, sizeof(mountPoint), "%s/initialize_leak_test.mount",
		directory);
	snprintf(command, sizeof(command), "mkfs -q -t bfs \"%s\" test >/dev/null",
		image);

	int fd = open(image, O_CREAT | O_TRUNC | O_RDWR, 0600);
	if (fd < 0 || ftruncate(fd, kImageSize) != 0
		|| (mkdir(mountPoint, 0755) != 0 && errno != EEXIST)) {
		perror(image);
		return 1;
	}

	bool ok = system(command) == 0;
		// (the first one may load something that stays)

	if (!ok) {
		fprintf(stderr, "mkfs failed\n");
		return 1;
	}
	ok = check("initialize a volume", rounds, [&]() {
		return system(command) == 0;
	});

	ok &= check("mount and unmount it", rounds, [&]() {
		dev_t device = fs_mount_volume(mountPoint, image, "bfs", 0, NULL);
		return device >= 0
			&& fs_unmount_volume(mountPoint, B_FORCE_UNMOUNT) == 0;
	});

	// the superblock says that the root directory is somewhere in the log
	const uint8 inLog[8] = { 0, 0, 0, 0, 5, 0, 1, 0 };
	if (pwrite(fd, inLog, sizeof(inLog), kRootInodeOffset)
			!= (ssize_t)sizeof(inLog)) {
		perror(image);
		return 1;
	}
	ok &= check("fail to mount a damaged one", rounds, [&]() {
		if (fs_mount_volume(mountPoint, image, "bfs", 0, NULL) < 0)
			return true;
		fs_unmount_volume(mountPoint, 0);
		return false;
	});

	close(fd);
	unlink(image);
	rmdir(mountPoint);
	printf("%s\n", ok ? "PASSED" : "FAILED");
	return ok ? 0 : 1;
}
