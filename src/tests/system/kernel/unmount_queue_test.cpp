/*
 * Distributed under the terms of the MIT License.
 */

/*! Exercise forced unmount with unlinked, open files while another volume's
    vnode queue is busy (airos-works/haiku#448). Pass a directory on a BFS
    volume for the background file churn.
*/

#include <fcntl.h>
#include <fs_volume.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <OS.h>


static int32 sStop;
static const char* sDirectory;


static int32
churn(void*)
{
	char path[B_PATH_NAME_LENGTH];
	for (unsigned i = 0; !atomic_get(&sStop); i++) {
		snprintf(path, sizeof(path), "%s/%" B_PRId32 "-%u", sDirectory,
			find_thread(NULL), i);
		int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
		if (fd < 0)
			return 1;
		close(fd);
		if (unlink(path) != 0)
			return 1;
	}
	return 0;
}


static bool
test_unmount(const char* mountPoint)
{
	if (fs_mount_volume(mountPoint, NULL, "ramfs", 0, NULL) < 0) {
		perror("mount");
		return false;
	}

	int fds[64];
	size_t count = 0;
	for (; count < sizeof(fds) / sizeof(int); count++) {
		char path[B_PATH_NAME_LENGTH];
		snprintf(path, sizeof(path), "%s/%zu", mountPoint, count);
		int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
		if (fd < 0)
			break;
		if (unlink(path) != 0) {
			close(fd);
			break;
		}
		fds[count] = fd;
	}

	bigtime_t start = system_time();
	status_t status = fs_unmount_volume(mountPoint, B_FORCE_UNMOUNT);
	bigtime_t elapsed = system_time() - start;
	printf("forced unmount with %zu open files: %s, %" B_PRIdBIGTIME " us\n",
		count, strerror(status), elapsed);
	fflush(stdout);
	for (size_t i = 0; i < count; i++)
		close(fds[i]);
	return count == sizeof(fds) / sizeof(int) && status == B_OK
		&& elapsed < 5000000;
}


int
main(int argc, char** argv)
{
	if (argc != 2)
		return 2;

	char directory[B_PATH_NAME_LENGTH];
	snprintf(directory, sizeof(directory), "%s/churn.XXXXXX", argv[1]);
	char mountPoint[] = "/tmp/unmount.XXXXXX";
	if (mkdtemp(directory) == NULL || mkdtemp(mountPoint) == NULL)
		return 1;
	sDirectory = directory;

	thread_id workers[24];
	int count = 0;
	for (; count < 24; count++) {
		workers[count] = spawn_thread(churn, "churn", B_NORMAL_PRIORITY, NULL);
		if (workers[count] < 0 || resume_thread(workers[count]) != B_OK)
			break;
	}
	snooze(2000000);
	bool success = count == 24;
	for (int i = 0; success && i < 10; i++)
		success = test_unmount(mountPoint);

	atomic_set(&sStop, 1);
	for (int i = 0; i < count; i++) {
		status_t result;
		if (wait_for_thread(workers[i], &result) != B_OK || result != 0)
			success = false;
	}
	rmdir(mountPoint);
	rmdir(directory);
	return success ? 0 : 1;
}
