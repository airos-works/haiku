/*
 * Copyright 2003-2009, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */
#ifndef _K_FILE_DISK_DEVICE_H
#define _K_FILE_DISK_DEVICE_H


#include <OS.h>

#include "KDiskDevice.h"


namespace BPrivate {
namespace DiskDevice {


class KPath;


class KFileDiskDevice final : public KDiskDevice {
public:
	KFileDiskDevice(partition_id id = -1);
	virtual ~KFileDiskDevice();

	status_t SetTo(const char *filePath, const char *devicePath = NULL);
	void Unset();

	const char *FilePath() const;

	static bool IsFileDevicePath(const char *devicePath);

	// The device goes away with the last of its volumes that is unmounted.
	void SetRemoveWhenUnmounted(bool remove)
		{ atomic_set(&fRemoveWhenUnmounted, remove ? 1 : 0); }
	bool IsRemovedWhenUnmounted()
		{ return atomic_get(&fRemoveWhenUnmounted) != 0; }

//	virtual void Dump(bool deep = true, int32 level = 0);

protected:
	virtual status_t GetMediaStatus(status_t *mediaStatus);
	virtual status_t GetGeometry(device_geometry *geometry);

private:
	static status_t _GetDirectoryPath(partition_id id, KPath *path);

	static status_t _RegisterDevice(const char *file, const char *device);
	static status_t _UnregisterDevice(const char *device);

private:
	char			*fFilePath;
	int32			fRemoveWhenUnmounted;
};


} // namespace DiskDevice
} // namespace BPrivate


using BPrivate::DiskDevice::KFileDiskDevice;


#endif	// _K_FILE_DISK_DEVICE_H
