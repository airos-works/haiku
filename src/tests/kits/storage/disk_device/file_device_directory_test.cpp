/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	A disk image that is a file gets a device in a directory of its own,
	/dev/disk/virtual/files/ID. Checks that this directory goes together with
	the device (airos-works/haiku#592), also when the device or a partition on
	it is still open.
	Needs to be run as root.
*/


#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <DiskDeviceRoster.h>
#include <Drivers.h>
#include <OS.h>


static const char* kImage = "/tmp/file_device_directory_test.image";
static const bigtime_t kMaxWait = 10 * 1000000LL;


//!	Waits until there is no \a path anymore. If that fails, says what is there.
static bool
wait_until_gone(const char* name, const char* path)
{
	const bigtime_t end = system_time() + kMaxWait;
	struct stat st;
	while (stat(path, &st) == 0) {
		if (system_time() >= end) {
			printf("FAIL %s: \"%s\" is still there", name, path);
			if (DIR* dir = opendir(path)) {
				while (dirent* entry = readdir(dir)) {
					if (entry->d_name[0] != '.')
						printf(", with \"%s\"", entry->d_name);
				}
				closedir(dir);
			}
			printf("\n");
			return false;
		}
		snooze(20000);
	}
	if (errno == B_ENTRY_NOT_FOUND)
		return true;

	printf("FAIL %s: \"%s\": %s\n", name, path, strerror(errno));
	return false;
}


static bool
test(const char* name, const char* node, bool keepOpen)
{
	BDiskDeviceRoster roster;
	const partition_id id = roster.RegisterFileDevice(kImage);
	if (id < 0) {
		printf("FAIL %s: could not register: %s\n", name, strerror(id));
		return false;
	}

	char directory[B_PATH_NAME_LENGTH];
	char device[B_PATH_NAME_LENGTH];
	snprintf(directory, sizeof(directory), "/dev/disk/virtual/files/%" B_PRId32,
		id);
	snprintf(device, sizeof(device), "%s/%s", directory, node);

	bool ok = true;
	char byte;
	int fd = -1;
	for (bigtime_t end = system_time() + kMaxWait; system_time() < end;) {
		// (partitions are looked for in the background)
		fd = open(device, O_RDONLY);
		if (fd >= 0)
			break;
		snooze(20000);
	}
	if (fd < 0 || pread(fd, &byte, 1, 0) != 1) {
		printf("FAIL %s: cannot read \"%s\": %s\n", name, device,
			strerror(errno));
		ok = false;
	}
	if (!keepOpen)
		close(fd);

	const status_t status = roster.UnregisterFileDevice(id);
	if (status != B_OK) {
		printf("FAIL %s: could not unregister: %s\n", name, strerror(status));
		ok = false;
	} else if (!wait_until_gone(name, device)
		|| !wait_until_gone(name, directory)) {
		ok = false;
	}

	if (keepOpen) {
		// the node lives on without its directory
		struct stat st;
		if (fstat(fd, &st) != 0 || fchmod(fd, 0600) != 0) {
			printf("FAIL %s: stat of the open device: %s\n", name,
				strerror(errno));
			ok = false;
		}
		char path[B_PATH_NAME_LENGTH];
		if (ioctl(fd, B_GET_PATH_FOR_DEVICE, path, sizeof(path)) == 0) {
			printf("FAIL %s: the open device still has the path \"%s\"\n", name,
				path);
			ok = false;
		}
		close(fd);
	}

	if (ok)
		printf("ok   %s\n", name);
	return ok;
}


int
main()
{
	const int fd = open(kImage, O_CREAT | O_TRUNC | O_RDWR, 0600);
	if (fd < 0 || ftruncate(fd, 1024 * 1024) != 0) {
		printf("FAIL cannot create %s: %s\n", kImage, strerror(errno));
		return 1;
	}

	// one partition, of the type of BFS, from 512 kB on
	unsigned char table[512] = {};
	table[446 + 4] = 0xeb;
	table[446 + 9] = 1024 >> 8;
	table[446 + 13] = 1024 >> 8;
	table[510] = 0x55;
	table[511] = 0xaa;
	if (pwrite(fd, table, sizeof(table), 0) != (ssize_t)sizeof(table)) {
		printf("FAIL cannot write to %s: %s\n", kImage, strerror(errno));
		return 1;
	}
	close(fd);

	bool ok = test("directory goes with the device", "raw", false);
	ok &= test("device still open", "raw", true);
	ok &= test("partition still open", "0", true);
	ok &= test("registered again", "raw", false);

	unlink(kImage);
	return ok ? 0 : 1;
}
