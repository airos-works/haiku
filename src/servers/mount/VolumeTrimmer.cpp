/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "VolumeTrimmer.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <syslog.h>
#include <time.h>

#include <algorithm>

#include <AutoDeleterPosix.h>
#include <Drivers.h>
#include <Entry.h>
#include <fs_attr.h>
#include <fs_info.h>
#include <fs_volume.h>
#include <Node.h>
#include <Path.h>
#include <TypeConstants.h>


// When a volume was last trimmed, in seconds; the attribute of its root
// directory stays with the volume, also when the disk moves to another computer
static const char* kLastTrimAttribute = "volume:last_trim";

static const int64 kTrimInterval = 7 * 24 * 60 * 60;

static const bigtime_t kStartDelay = 10 * 60 * 1000000LL;
static const bigtime_t kCheckInterval = 60 * 60 * 1000000LL;

// The volume cannot be unmounted while one of these pieces is trimmed
static const uint64 kPieceSize = 4ULL * 1024 * 1024 * 1024;
static const bigtime_t kMinPause = 50000;


VolumeTrimmer::VolumeTrimmer()
	:
	fQuitSem(-1),
	fThread(-1),
	fEnabled(1)
{
}


VolumeTrimmer::~VolumeTrimmer()
{
	delete_sem(fQuitSem);

	if (fThread >= 0) {
		status_t result;
		wait_for_thread(fThread, &result);
	}
}


status_t
VolumeTrimmer::Init()
{
	fQuitSem = create_sem(0, "volume trimmer quit");
	if (fQuitSem < 0)
		return fQuitSem;

	fThread = spawn_thread(&_ThreadEntry, "volume trimmer",
		B_LOWEST_ACTIVE_PRIORITY, this);
	if (fThread < 0)
		return fThread;

	return resume_thread(fThread);
}


/*!	Switching it off lets it only finish the piece it is working at. */
void
VolumeTrimmer::SetEnabled(bool enabled)
{
	atomic_set(&fEnabled, enabled ? 1 : 0);
}


/*static*/ status_t
VolumeTrimmer::_ThreadEntry(void* self)
{
	((VolumeTrimmer*)self)->_Run();
	return B_OK;
}


void
VolumeTrimmer::_Run()
{
	bigtime_t delay = kStartDelay;
	while (_Wait(delay)) {
		int32 cookie = 0;
		dev_t device;
		while (atomic_get(&fEnabled) != 0
			&& (device = next_dev(&cookie)) >= 0) {
			_Trim(device);
		}

		delay = kCheckInterval;
	}
}


/*!	Whether the volume is a writable BFS directly on a fixed disk.
	Whether the disk can do anything with TRIM is only known by trying. The same
	is true for the boot volume of a live system: the layer that makes it look
	writable hides that it is not, but BFS then refuses to trim it.
*/
bool
VolumeTrimmer::_IsCandidate(const fs_info& info) const
{
	return (info.flags & B_FS_IS_PERSISTENT) != 0
		&& (info.flags & (B_FS_IS_READONLY | B_FS_IS_REMOVABLE)) == 0
		&& strcmp(info.fsh_name, "bfs") == 0
		&& strncmp(info.device_name, "/dev/disk/", 10) == 0
		&& !fUnsupportedDevices.HasString(info.device_name);
}


bool
VolumeTrimmer::_IsDue(int rootDirectory) const
{
	int64 lastTrim;
	if (fs_read_attr(rootDirectory, kLastTrimAttribute, B_INT64_TYPE, 0,
			&lastTrim, sizeof(lastTrim)) != (ssize_t)sizeof(lastTrim))
		return true;

	// (a time in the future is from before the clock was set)
	const int64 now = time(NULL);
	return lastTrim > now || now - lastTrim >= kTrimInterval;
}


void
VolumeTrimmer::_Trim(dev_t device)
{
	fs_info info;
	if (fs_stat_dev(device, &info) != 0 || !_IsCandidate(info))
		return;

	node_ref rootNode;
	rootNode.device = info.dev;
	rootNode.node = info.root;
	entry_ref rootRef(info.dev, info.root, ".");
	BPath path(&rootRef);
	if (path.InitCheck() != B_OK)
		return;

	const uint64 volumeSize = (uint64)info.total_blocks * info.block_size;
	uint64 trimmedSize = 0;

	for (uint64 offset = 0; offset < volumeSize; offset += kPieceSize) {
		// The directory is opened for each piece, so that the volume can be
		// unmounted in between
		FileDescriptorCloser directory(open(path.Path(),
			O_RDONLY | O_DIRECTORY | O_CLOEXEC));
		struct stat stat;
		if (!directory.IsSet() || fstat(directory.Get(), &stat) != 0
			|| stat.st_dev != info.dev || stat.st_ino != info.root)
			return;

		if (offset == 0 && !_IsDue(directory.Get()))
			return;

		fs_trim_data trimData;
		trimData.range_count = 1;
		trimData.ranges[0].offset = offset;
		trimData.ranges[0].size = std::min(kPieceSize, volumeSize - offset);
		trimData.trimmed_size = 0;

		const bigtime_t start = system_time();
		if (ioctl(directory.Get(), B_TRIM_DEVICE, &trimData,
				sizeof(trimData)) != 0) {
			if (errno == B_READ_ONLY_DEVICE) {
				// a live system: this is as it should be
			} else if (trimmedSize == 0) {
				// most likely the disk does not know TRIM
				syslog(LOG_INFO, "volume \"%s\" (%s) not trimmed: %s\n",
					info.volume_name, info.device_name, strerror(errno));
			} else {
				syslog(LOG_ERR, "trimming volume \"%s\" (%s) failed: %s\n",
					info.volume_name, info.device_name, strerror(errno));
			}
			fUnsupportedDevices.Add(info.device_name);
			return;
		}
		trimmedSize += trimData.trimmed_size;

		if (offset + kPieceSize >= volumeSize) {
			const int64 now = time(NULL);
			fs_write_attr(directory.Get(), kLastTrimAttribute, B_INT64_TYPE, 0,
				&now, sizeof(now));
			break;
		}

		// leave the disk to others at least half of the time
		directory.Unset();
		if (!_Wait(std::max(kMinPause, system_time() - start))
			|| atomic_get(&fEnabled) == 0) {
			return;
		}
	}

	syslog(LOG_INFO, "trimmed %" B_PRIu64 " MiB of volume \"%s\" (%s)\n",
		trimmedSize / (1024 * 1024), info.volume_name, info.device_name);
}


/*!	Returns \c false if it is time to quit. */
bool
VolumeTrimmer::_Wait(bigtime_t time)
{
	status_t status;
	do {
		status = acquire_sem_etc(fQuitSem, 1, B_RELATIVE_TIMEOUT, time);
	} while (status == B_INTERRUPTED);

	return status == B_TIMED_OUT;
}
