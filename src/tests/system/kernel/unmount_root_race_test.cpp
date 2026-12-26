/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Opens the root directory of a volume by its node ID, again and again, while
	the volume is mounted and unmounted. Whoever got it while the volume was going
	away gave it back too late: the file system was not there anymore then, and
	the kernel crashed.

	Usage: unmount_root_race_test <image or device> <mount point> [ <rounds> ]
	The volume has to be a BFS one.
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

#include <syscalls.h>


static const int kThreads = 3;
static const int kFiles = 1000;

static int32 sDevice = -1;
static int64 sRoot = -1;
static int32 sQuit = 0;
static int32 sOpened = 0;
static int32 sRefused = 0;


static status_t
opener(void*)
{
	while (atomic_get(&sQuit) == 0) {
		int fd = _kern_open_dir_entry_ref(atomic_get(&sDevice),
			atomic_get64(&sRoot), NULL);
		if (fd >= 0) {
			// Keep it for a moment. (Not all the time: the volume is only
			// unmounted while nobody has it.)
			snooze(200);
			close(fd);
			atomic_add(&sOpened, 1);
		} else
			atomic_add(&sRefused, 1);
		snooze(system_time() % 1000);
	}
	return B_OK;
}


int
main(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s <image> <mount point> [ <rounds> ]\n",
			argv[0]);
		return 1;
	}
	const int rounds = argc > 3 ? atoi(argv[3]) : 200;

	thread_id threads[kThreads];
	for (int i = 0; i < kThreads; i++) {
		threads[i] = spawn_thread(opener, "opener", B_NORMAL_PRIORITY, NULL);
		resume_thread(threads[i]);
	}

	int failed = 0;
	for (int i = 0; i < rounds; i++) {
		dev_t device = fs_mount_volume(argv[2], argv[1], "bfs", 0, NULL);
		struct stat stat;
		if (device < 0 || lstat(argv[2], &stat) != 0) {
			fprintf(stderr, "mounting failed: %s\n",
				strerror(device < 0 ? device : errno));
			failed++;
			break;
		}
		// Unmounting frees these first. That gives the others time to get the
		// root directory after the check that nobody uses the volume.
		for (int file = 0; file < kFiles; file++) {
			char path[1024];
			snprintf(path, sizeof(path), "%s/file%d", argv[2], file);
			int fd = open(path, O_RDWR | O_CREAT, 0644);
			if (fd >= 0)
				close(fd);
		}

		atomic_set64(&sRoot, stat.st_ino);
		atomic_set(&sDevice, device);
		snooze(2000);

		status_t status = fs_unmount_volume(argv[2], B_FORCE_UNMOUNT);
		if (status != B_OK) {
			fprintf(stderr, "unmounting failed: %s\n", strerror(status));
			failed++;
			break;
		}
	}

	atomic_set(&sQuit, 1);
	for (int i = 0; i < kThreads; i++)
		wait_for_thread(threads[i], NULL);

	printf("%d rounds, root directory opened %d times, refused %d times\n",
		rounds, (int)sOpened, (int)sRefused);
	printf("%s\n", failed == 0 ? "PASSED" : "FAILED");
	return failed != 0;
}
