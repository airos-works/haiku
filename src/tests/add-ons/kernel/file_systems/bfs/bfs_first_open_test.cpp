/*
 * Distributed under the terms of the MIT License.
 */

/*! Populate a BFS image and remount it to discard the original vnodes.
    Look up every file before racing open(), O_CREAT and mmap() on them.
    Also exercise a change of size before the first open (#445).
*/

#include <fcntl.h>
#include <fs_volume.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <OS.h>


static const int kFiles = 2048;
static char sDirectory[] = "/tmp/bfs-open.XXXXXX";
static char sMount[64];
static char sImage[64];
static sem_id sStart;
static bool sMounted;


static void
cleanup()
{
	if (sMounted && fs_unmount_volume(sMount, B_FORCE_UNMOUNT) != B_OK)
		return;
	rmdir(sMount);
	unlink(sImage);
	rmdir(sDirectory);
}


static int32
reader(void* cookie)
{
	if (acquire_sem(sStart) != B_OK)
		return 1;
	for (int i = 0; i < kFiles; i++) {
		char path[96];
		snprintf(path, sizeof(path), "%s/%d", sMount, i);
		int fd = open(path, cookie != NULL ? O_RDWR | O_CREAT : O_RDONLY, 0600);
		if (fd < 0)
			return 1;
		int* data = (int*)mmap(NULL, B_PAGE_SIZE, PROT_READ, MAP_SHARED, fd, 0);
		close(fd);
		if (data == MAP_FAILED || data[0] != i || data[1] != 0)
			return 1;
		munmap(data, B_PAGE_SIZE);
	}
	return 0;
}


int
main()
{
	if (mkdtemp(sDirectory) == NULL)
		return 1;
	snprintf(sMount, sizeof(sMount), "%s/mount", sDirectory);
	snprintf(sImage, sizeof(sImage), "%s/image", sDirectory);
	atexit(cleanup);
	if (mkdir(sMount, 0700) != 0)
		return 1;
	int fd = open(sImage, O_CREAT | O_EXCL | O_RDWR, 0600);
	if (fd < 0 || ftruncate(fd, 64 * 1024 * 1024) != 0)
		return 1;
	close(fd);
	char command[128];
	snprintf(command, sizeof(command), "mkfs -q -t bfs %s temporary", sImage);
	if (system(command) != 0
		|| fs_mount_volume(sMount, sImage, "bfs", 0, NULL) < 0)
		return 1;
	sMounted = true;

	for (int i = 0; i <= kFiles; i++) {
		char path[96];
		snprintf(path, sizeof(path), "%s/%d", sMount, i);
		fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
		if (fd < 0 || write(fd, &i, sizeof(i)) != sizeof(i)
			|| (i % 8 != 0 && ftruncate(fd, B_PAGE_SIZE) != 0))
			return 1;
		close(fd);
	}

	if (fs_unmount_volume(sMount, B_FORCE_UNMOUNT) != B_OK)
		return 1;
	sMounted = false;
	if (fs_mount_volume(sMount, sImage, "bfs", 0, NULL) < 0)
		return 1;
	sMounted = true;

	// Removing a never-opened file must also release its data stream.
	char extra[96];
	snprintf(extra, sizeof(extra), "%s/%d", sMount, kFiles);
	if (unlink(extra) != 0)
		return 1;

	for (int i = 0; i < kFiles; i++) {
		char path[96];
		snprintf(path, sizeof(path), "%s/%d", sMount, i);
		struct stat st;
		if (stat(path, &st) != 0)
			return 1;
		if (i % 8 == 0 && truncate(path, B_PAGE_SIZE) != 0)
			return 1;
	}

	const int kReaders = 8;
	thread_id threads[kReaders];
	sStart = create_sem(0, "start");
	for (int i = 0; i < kReaders; i++) {
		threads[i] = spawn_thread(reader, "first open", B_NORMAL_PRIORITY,
			i % 2 == 0 ? NULL : sMount);
		if (threads[i] < 0 || resume_thread(threads[i]) != B_OK)
			return 1;
	}
	release_sem_etc(sStart, kReaders, 0);
	bool passed = true;
	for (int i = 0; i < kReaders; i++) {
		status_t result;
		if (wait_for_thread(threads[i], &result) != B_OK || result != 0)
			passed = false;
	}
	delete_sem(sStart);
	printf("%d concurrent readers of %d files: %s\n", kReaders, kFiles,
		passed ? "ok" : "failed");
	return passed ? 0 : 1;
}
