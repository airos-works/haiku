/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	A disk image that was registered as a device to mount it must go away when it
	is unmounted (airos-works/haiku#628), one that someone registered for
	another reason must stay.
	Needs to be run as root.

	Usage: file_device_unmount_test [directory]
*/


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <DiskDevice.h>
#include <DiskDeviceRoster.h>
#include <DiskDeviceVisitor.h>
#include <OS.h>
#include <fs_volume.h>


static const off_t kVolumeSize = 8 * 1024 * 1024;
static const off_t kPartitionOffset = 1024 * 1024;

static char sImage[1024];
static char sPartitionedImage[1024];
static char sMount[2][1024];
static bool sFailed = false;


static void
check(const char* what, bool ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		sFailed = true;
}


static bool
is_registered(const char* image)
{
	BDiskDeviceRoster roster;
	BDiskDevice device;
	return roster.GetFileDeviceForPath(image, &device) == B_OK;
}


static bool
run(const char* format, const char* argument)
{
	char command[2048];
	snprintf(command, sizeof(command), format, argument);
	return system(command) == 0;
}


static status_t
unmount(const char* path)
{
	status_t status = B_ERROR;
	for (int i = 0; i < 20; i++) {
		status = fs_unmount_volume(path, 0);
		if (status != B_BUSY)
			break;
		snooze(100000);
	}
	return status;
}


struct PartitionCollector : BDiskDeviceVisitor {
	PartitionCollector() : count(0) {}

	virtual bool Visit(BPartition* partition, int32 level)
	{
		if (partition->ContainsFileSystem() && count < 2)
			ids[count++] = partition->ID();
		return false;
	}

	int32			count;
	partition_id	ids[2];
};


static bool
create_image(const char* path, off_t size)
{
	const int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0600);
	const bool ok = fd >= 0 && ftruncate(fd, size) == 0;
	if (!ok)
		perror(path);
	close(fd);
	return ok;
}


//!	Two partitions with a BFS volume each.
static bool
create_partitioned_image()
{
	if (!create_image(sPartitionedImage, kPartitionOffset + 2 * kVolumeSize))
		return false;

	uint8 table[512] = {};
	for (int i = 0; i < 2; i++) {
		uint8* entry = table + 446 + 16 * i;
		const uint32 start = (kPartitionOffset + i * kVolumeSize) / 512;
		const uint32 size = kVolumeSize / 512;
		entry[4] = 0xeb;
		for (int j = 0; j < 4; j++) {
			entry[8 + j] = start >> (8 * j);
			entry[12 + j] = size >> (8 * j);
		}
	}
	table[510] = 0x55;
	table[511] = 0xaa;

	const int fd = open(sPartitionedImage, O_RDWR);
	const int source = open(sImage, O_RDONLY);
	char* buffer = (char*)malloc(kVolumeSize);
	const bool ok = pwrite(fd, table, sizeof(table), 0) == sizeof(table)
		&& pread(source, buffer, kVolumeSize, 0) == kVolumeSize
		&& pwrite(fd, buffer, kVolumeSize, kPartitionOffset) == kVolumeSize
		&& pwrite(fd, buffer, kVolumeSize, kPartitionOffset + kVolumeSize)
			== kVolumeSize;
	free(buffer);
	close(fd);
	close(source);
	return ok;
}


int
main(int argc, char** argv)
{
	const char* directory = argc > 1 ? argv[1] : "/tmp";
	snprintf(sImage, sizeof(sImage), "%s/fdu_test.image", directory);
	snprintf(sPartitionedImage, sizeof(sPartitionedImage),
		"%s/fdu_test_parts.image", directory);
	for (int i = 0; i < 2; i++) {
		snprintf(sMount[i], sizeof(sMount[i]), "%s/fdu_test%d.mount", directory,
			i);
		mkdir(sMount[i], 0755);
	}

	if (!create_image(sImage, kVolumeSize)
		|| !run("mkfs -q -t bfs \"%s\" fdu_test_volume >/dev/null", sImage)) {
		printf("FAIL cannot create an image\n");
		return 1;
	}
	check("mkfs leaves no device", !is_registered(sImage));

	// fs_mount() registers the image itself

	check("mount", fs_mount_volume(sMount[0], sImage, "bfs", 0, NULL) >= 0);
	check("registered while mounted", is_registered(sImage));
	check("unmount", unmount(sMount[0]) == B_OK);
	check("mount: gone after unmount", !is_registered(sImage));

	// mountvolume, and Tracker, which does the same

	check("mountvolume", run("mountvolume \"%s\" >/dev/null", sImage)
		&& is_registered(sImage));
	check("unmount", run("mountvolume -unmount fdu_test_volume%s >/dev/null",
		""));
	check("mountvolume: gone after unmount", !is_registered(sImage));

	// registered by hand

	BDiskDeviceRoster roster;
	partition_id id = roster.RegisterFileDevice(sImage);
	check("register", id >= 0);
	check("mountvolume", run("mountvolume \"%s\" >/dev/null", sImage));
	check("unmount", run("mountvolume -unmount fdu_test_volume%s >/dev/null",
		""));
	check("registered by hand: still there", is_registered(sImage));
	check("mount", fs_mount_volume(sMount[0], sImage, "bfs", 0, NULL) >= 0);
	check("unmount", unmount(sMount[0]) == B_OK);
	check("registered by hand: still there", is_registered(sImage));
	check("unregister", roster.UnregisterFileDevice(id) == B_OK
		&& !is_registered(sImage));

	// registered by hand after it was mounted

	check("mount", fs_mount_volume(sMount[0], sImage, "bfs", 0, NULL) >= 0);
	id = roster.RegisterFileDevice(sImage);
	check("register", id >= 0);
	check("unmount", unmount(sMount[0]) == B_OK);
	check("registered while mounted: still there", is_registered(sImage));
	check("unregister", roster.UnregisterFileDevice(id) == B_OK);

	// two volumes in one image

	check("image with two partitions", create_partitioned_image());
	id = roster.RegisterFileDevice(sPartitionedImage, true);
	BDiskDevice device;
	PartitionCollector partitions;
	for (int i = 0; i < 50 && partitions.count < 2; i++) {
		partitions.count = 0;
		if (roster.GetDeviceWithID(id, &device) == B_OK)
			device.VisitEachDescendant(&partitions);
		snooze(100000);
	}
	check("both are found", partitions.count == 2);
	for (int i = 0; i < partitions.count; i++) {
		BPartition* partition;
		check("mount one", roster.GetPartitionWithID(partitions.ids[i], &device,
				&partition) == B_OK
			&& partition->Mount(sMount[i]) >= 0);
	}
	check("unmount the first", unmount(sMount[0]) == B_OK);
	check("still there", is_registered(sPartitionedImage));
	check("unmount the second", unmount(sMount[1]) == B_OK);
	check("gone", !is_registered(sPartitionedImage));

	// BPartition::Unmount() is what Tracker uses

	id = roster.RegisterFileDevice(sImage, true);
	BPartition* partition;
	check("mount with BPartition", roster.GetPartitionWithID(id, &device,
			&partition) == B_OK
		&& partition->Mount(sMount[0]) >= 0);
	status_t status = B_BUSY;
	for (int i = 0; i < 20 && status == B_BUSY; i++) {
		if (i > 0)
			snooze(100000);
		status = partition->Unmount();
	}
	check("unmount with BPartition", status == B_OK);
	check("gone", !is_registered(sImage));

	unlink(sImage);
	unlink(sPartitionedImage);
	rmdir(sMount[0]);
	rmdir(sMount[1]);
	printf("%s\n", sFailed ? "FAILED" : "PASSED");
	return sFailed ? 1 : 0;
}
