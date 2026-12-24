/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Checks that what fdatasync() and fsync() confirmed survives a crash.

	A BFS volume in an image file is mounted, a file on it extended and synced.
	The image is then copied as it is, while the volume is still mounted: that
	is what a computer finds on its disk after it stopped at this moment. The
	copy is mounted, too, which replays its log, and must have the whole file.
*/


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fs_volume.h>
#include <OS.h>


static const off_t kImageSize = 24 * 1024 * 1024;
static const int kRounds = 6;

static char sBase[256];
static char sImage[300];
static char sCopy[300];
static char sMountPoint[300];
static char sCopyMountPoint[300];


static void
clean_up()
{
	fs_unmount_volume(sCopyMountPoint, B_FORCE_UNMOUNT);
	fs_unmount_volume(sMountPoint, B_FORCE_UNMOUNT);
	unlink(sCopy);
	unlink(sImage);
	rmdir(sCopyMountPoint);
	rmdir(sMountPoint);
	rmdir(sBase);
}


static void
fail(const char* what, const char* reason)
{
	printf("FAILED: %s: %s\n", what, reason);
	clean_up();
	exit(1);
}


static void
copy_image()
{
	static char buffer[1024 * 1024];

	int from = open(sImage, O_RDONLY);
	int to = open(sCopy, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (from < 0 || to < 0)
		fail("copying the image", strerror(errno));

	ssize_t bytes;
	while ((bytes = read(from, buffer, sizeof(buffer))) > 0) {
		if (write(to, buffer, bytes) != bytes)
			fail("copying the image", strerror(errno));
	}

	close(from);
	close(to);
}


static char
content_at(int round, off_t position)
{
	return (char)(position * 7 + position / 251 + round);
}


/*!	\a dataOnly: use fdatasync(). \a separateFD: sync with a second file
	descriptor, that has written nothing itself.
*/
static bool
test_round(int round, bool dataOnly, bool separateFD)
{
	char path[400];
	char copyPath[400];
	snprintf(path, sizeof(path), "%s/file%d", sMountPoint, round);
	snprintf(copyPath, sizeof(copyPath), "%s/file%d", sCopyMountPoint, round);

	int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);
	if (fd < 0)
		fail("creating a file", strerror(errno));
	int syncFD = fd;
	if (separateFD) {
		syncFD = open(path, O_RDWR);
		if (syncFD < 0)
			fail("opening a file", strerror(errno));
	}

	// The file exists on the disk already, only its growth is new
	if (fsync(syncFD) != 0)
		fail("fsync", strerror(errno));

	const size_t size = 3000 + round * 40000;
	char* buffer = (char*)malloc(size);
	for (size_t i = 0; i < size; i++)
		buffer[i] = content_at(round, i);

	if (write(fd, buffer, size) != (ssize_t)size)
		fail("writing a file", strerror(errno));
	if ((dataOnly ? fdatasync(syncFD) : fsync(syncFD)) != 0)
		fail("syncing a file", strerror(errno));

	copy_image();

	close(fd);
	if (separateFD)
		close(syncFD);

	dev_t device = fs_mount_volume(sCopyMountPoint, sCopy, "bfs", 0, NULL);
	if (device < 0)
		fail("mounting the copy", strerror(device));

	bool success = false;
	off_t foundSize = -1;
	int copyFD = open(copyPath, O_RDONLY);
	if (copyFD >= 0) {
		struct stat stat;
		fstat(copyFD, &stat);
		foundSize = stat.st_size;

		char* found = (char*)calloc(1, size);
		success = foundSize == (off_t)size
			&& read(copyFD, found, size) == (ssize_t)size
			&& memcmp(found, buffer, size) == 0;
		free(found);
		close(copyFD);
	}
	free(buffer);

	status_t status = fs_unmount_volume(sCopyMountPoint, 0);
	if (status != B_OK)
		fail("unmounting the copy", strerror(status));

	printf("%s: %s()%s: wrote %zu bytes, %lld bytes after the crash%s\n",
		success ? "ok" : "FAILED", dataOnly ? "fdatasync" : "fsync",
		separateFD ? " with another descriptor" : "", size,
		(long long)foundSize, success || foundSize != (off_t)size
			? "" : ", with wrong contents");
	return success;
}


int
main()
{
	alarm(60);
		// nothing here takes that long

	const char* directory = getenv("TMPDIR");
	snprintf(sBase, sizeof(sBase), "%s/bfs_fdatasync_test-%d",
		directory != NULL ? directory : "/tmp", (int)getpid());
	snprintf(sImage, sizeof(sImage), "%s/image", sBase);
	snprintf(sCopy, sizeof(sCopy), "%s/copy", sBase);
	snprintf(sMountPoint, sizeof(sMountPoint), "%s/mounted", sBase);
	snprintf(sCopyMountPoint, sizeof(sCopyMountPoint), "%s/mounted-copy",
		sBase);

	if (mkdir(sBase, 0755) != 0 || mkdir(sMountPoint, 0755) != 0
		|| mkdir(sCopyMountPoint, 0755) != 0)
		fail("creating the directories", strerror(errno));

	int fd = open(sImage, O_CREAT | O_EXCL | O_WRONLY, 0644);
	if (fd < 0 || ftruncate(fd, kImageSize) != 0)
		fail("creating the image", strerror(errno));
	close(fd);

	char command[400];
	snprintf(command, sizeof(command), "mkfs -q -t bfs \"%s\" test >/dev/null",
		sImage);
	if (system(command) != 0)
		fail("mkfs", "did not work");

	dev_t device = fs_mount_volume(sMountPoint, sImage, "bfs", 0, NULL);
	if (device < 0)
		fail("mounting the image", strerror(device));

	int failed = 0;
	for (int round = 0; round < kRounds; round++) {
		if (!test_round(round, round % 3 != 2, round % 3 == 1))
			failed++;
	}

	clean_up();

	if (failed > 0) {
		printf("FAILED: %d of %d\n", failed, kRounds);
		return 1;
	}
	printf("all %d passed\n", kRounds);
	return 0;
}
