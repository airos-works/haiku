/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	apple_firmware_import gives an Apple Silicon Mac the firmware of its
	Wi-Fi and Bluetooth module, and the calibrations of its ambient light
	sensor and its camera.

	The firmware is Apple's and comes with macOS; no air/OS image may carry
	it. The Asahi Linux installer copies it out of the user's macOS once and
	leaves it, for whatever system is started later, on the EFI system
	partition that holds its boot loader's second stage: "vendorfw/
	firmware.tar" and "vendorfw/firmware.cpio". The boot loader names that
	partition in the device tree (/chosen "asahi,efi-system-partition", the
	partition's GUID).

	This program runs at every boot (data/launch/system) and does nothing on
	any other machine. On a Mac it finds the partition on whichever disk has
	it, reads the archive from its FAT file system, and copies the files of
	this Mac's module ("brcm,board-type" in the device tree) to where the
	drivers look:

		<non-packaged data>/firmware/broadcomfmac/apple-bwfm/	Wi-Fi
		<non-packaged data>/firmware/bcm4377/					Bluetooth

	and the light sensor's calibration ("apple/aop-als-cal.bin", the one of
	the Mac whose macOS the archive was made from) to

		<non-packaged data>/firmware/apple_aop/					apple_aop

	and the camera modules' calibration files ("apple/isp_*.dat", the
	"setfiles" of every module the image signal processor may find, some
	14 to 44 KiB each) to

		<non-packaged data>/firmware/apple_isp/					apple_isp

	Then it takes the Wi-Fi interface down and up again, if the driver was
	there before any firmware was: that makes the driver try once more. What
	it did is written down next to the firmware, and the next boots stop
	after a look at the archive's directory entry.

	Nothing is ever written to a disk it reads from: devices are opened for
	reading, and the partition table and the FAT file system are read by
	this program itself, without mounting anything.
*/


#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <vector>

#ifdef __HAIKU__
#	include <Drivers.h>
#	include <FindDirectory.h>
#	include <NetworkInterface.h>
#	include <NetworkRoster.h>
#	include <OS.h>
#	include <net/if.h>
#	include <syslog.h>
#endif

#include "ByteReader.h"
#include "DeviceTree.h"
#include "FatVolume.h"
#include "FirmwareArchive.h"
#include "GptTable.h"
#include "Importer.h"


static const char* const kProgramName = "apple_firmware_import";
static const char* const kDeviceTreePath = "/dev/bus/fdt/blob";
static const char* const kArchivePaths[] = {
	"vendorfw/firmware.tar",
	"vendorfw/firmware.cpio"
};
static const char* const kManifestPath = "vendorfw/manifest.txt";
static const char* const kWifiDriver = "/dev/net/broadcomfmac/";
static const size_t kMaxDeviceTreeSize = 16 * 1024 * 1024;
static const size_t kMaxManifestSize = 4 * 1024 * 1024;

static bool sVerbose = false;


static void
report(bool problem, const char* format, ...)
{
	char message[1024];
	va_list args;
	va_start(args, format);
	vsnprintf(message, sizeof(message), format, args);
	va_end(args);

#ifdef __HAIKU__
	syslog(problem ? LOG_ERR : LOG_INFO, "%s", message);
#endif
	if (problem)
		fprintf(stderr, "%s: %s\n", kProgramName, message);
	else if (sVerbose)
		printf("%s\n", message);
}


static void
verbose(const char* format, ...)
{
	if (!sVerbose)
		return;
	va_list args;
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}


static bool
read_whole_file(const char* path, size_t maxSize, std::vector<uint8_t>& data)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return false;

	data.clear();
	bool ok = true;
	while (ok && data.size() <= maxSize) {
		uint8_t buffer[65536];
		ssize_t bytesRead = pread(fd, buffer, sizeof(buffer), data.size());
		if (bytesRead < 0 && errno == EINTR)
			continue;
		if (bytesRead < 0)
			ok = false;
		if (bytesRead <= 0)
			break;
		data.insert(data.end(), buffer, buffer + bytesRead);
	}
	close(fd);
	return ok && !data.empty() && data.size() <= maxSize;
}


//	#pragma mark - finding the archive


namespace {

/*!	An archive and everything that has to stay open to read from it. */
struct Source {
	int				fd;
	FileReader*		disk;
	SubReader*		partition;
	FatVolume*		volume;
	ByteReader*		file;
	std::string		description;
	std::string		identity;
		// changes when the archive does

	Source()
		:
		fd(-1),
		disk(NULL),
		partition(NULL),
		volume(NULL),
		file(NULL)
	{
	}

	~Source()
	{
		Close();
	}

	void Close()
	{
		if (file != disk)
			delete file;
		delete volume;
		delete partition;
		delete disk;
		if (fd >= 0)
			close(fd);
		file = NULL;
		volume = NULL;
		partition = NULL;
		disk = NULL;
		fd = -1;
	}

	ByteReader* Reader() const
	{
		return file;
	}
};

}	// namespace


/*!	Opens a disk (or a file with the image of one) for reading. */
static bool
open_disk(const char* path, Source& source, uint32_t& _blockSize)
{
	source.Close();
	source.fd = open(path, O_RDONLY);
	if (source.fd < 0)
		return false;

	struct stat st;
	if (fstat(source.fd, &st) != 0)
		return false;

	uint64_t size = 0;
	uint32_t blockSize = 0;
	if (S_ISREG(st.st_mode)) {
		size = st.st_size;
		source.disk = new FileReader(source.fd, 1, size);
	} else {
#ifdef __HAIKU__
		device_geometry geometry;
		if (ioctl(source.fd, B_GET_GEOMETRY, &geometry, sizeof(geometry))
				!= 0) {
			return false;
		}
		blockSize = geometry.bytes_per_sector;
		size = (uint64_t)geometry.cylinder_count * geometry.sectors_per_track
			* geometry.head_count * blockSize;
#endif
		if (blockSize < 512 || size == 0)
			return false;
		source.disk = new FileReader(source.fd, blockSize, size);
	}

	_blockSize = blockSize;
	return true;
}


/*!	Looks for the archive on one partition of \a source's disk. */
static bool
find_on_partition(Source& source, const GptPartition& partition,
	const char* diskPath)
{
	delete source.volume;
	delete source.partition;
	source.partition = new SubReader(*source.disk, partition.offset,
		partition.size);
	source.volume = new FatVolume(*source.partition);
	if (!source.volume->Mount()) {
		verbose("%s: partition %s has no FAT file system", diskPath,
			partition.id.c_str());
		return false;
	}

	for (size_t i = 0; i < sizeof(kArchivePaths) / sizeof(kArchivePaths[0]);
			i++) {
		FatVolume::Entry entry;
		if (!source.volume->Lookup(kArchivePaths[i], entry)
			|| entry.directory || entry.size == 0) {
			continue;
		}
		source.file = source.volume->OpenFile(entry);
		if (source.file == NULL) {
			report(true, "%s: partition %s: %s is damaged", diskPath,
				partition.id.c_str(), kArchivePaths[i]);
			continue;
		}

		// The installer's list of the files with their checksums changes
		// whenever a file does; the archive's own size, time and place
		// change when it is written again.
		uint32_t manifestChecksum = 0;
		FatVolume::Entry manifest;
		if (source.volume->Lookup(kManifestPath, manifest)
			&& !manifest.directory && manifest.size > 0
			&& manifest.size <= kMaxManifestSize) {
			ByteReader* reader = source.volume->OpenFile(manifest);
			std::vector<uint8_t> data(manifest.size);
			if (reader != NULL && reader->ReadAt(0, data.data(), data.size()))
				manifestChecksum = crc32_of(data.data(), data.size());
			delete reader;
		}

		char identity[256];
		snprintf(identity, sizeof(identity), "%s on %s size %u changed "
			"%04x-%04x at %u manifest %08x", kArchivePaths[i],
			partition.id.c_str(), (unsigned)entry.size, entry.date,
			entry.time, (unsigned)entry.cluster, (unsigned)manifestChecksum);
		source.identity = identity;
		source.description = std::string(kArchivePaths[i]) + " on partition "
			+ partition.id + " of " + diskPath;
		return true;
	}

	verbose("%s: partition %s (FAT%d) has no vendorfw/firmware.tar or .cpio",
		diskPath, partition.id.c_str(), source.volume->Bits());
	return false;
}


/*!	Looks for the archive on a disk: on the partition \a partitionId, or on
	any EFI system partition if that is empty.
*/
static bool
find_on_disk(const char* diskPath, const std::string& partitionId,
	Source& source)
{
	uint32_t blockSize;
	if (!open_disk(diskPath, source, blockSize)) {
		verbose("%s: cannot be opened", diskPath);
		return false;
	}

	// A disk says how large its blocks are; an image file does not.
	static const uint32_t kBlockSizes[] = { 512, 4096 };
	std::vector<GptPartition> partitions;
	bool found = blockSize != 0
		&& read_gpt(*source.disk, blockSize, partitions);
	for (size_t i = 0; !found && i < 2; i++) {
		if (kBlockSizes[i] != blockSize)
			found = read_gpt(*source.disk, kBlockSizes[i], partitions);
	}
	if (!found) {
		verbose("%s: no GUID partition table", diskPath);
		return false;
	}
	verbose("%s: blocks of %u bytes, %d partitions", diskPath,
		(unsigned)source.disk->BlockSize(), (int)partitions.size());

	for (size_t i = 0; i < partitions.size(); i++) {
		const GptPartition& partition = partitions[i];
		if (partitionId.empty() ? !partition.IsSystemPartition()
				: !same_guid(partition.id, partitionId)) {
			continue;
		}
		if (find_on_partition(source, partition, diskPath))
			return true;
	}
	return false;
}


static void
collect_disks(const std::string& directory, int depth,
	std::vector<std::string>& disks)
{
	DIR* dir = opendir(directory.c_str());
	if (dir == NULL)
		return;
	while (struct dirent* entry = readdir(dir)) {
		if (strcmp(entry->d_name, ".") == 0
			|| strcmp(entry->d_name, "..") == 0) {
			continue;
		}
		std::string path = directory + "/" + entry->d_name;
		struct stat st;
		if (lstat(path.c_str(), &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (depth < 8)
				collect_disks(path, depth + 1, disks);
		} else if (strcmp(entry->d_name, "raw") == 0)
			disks.push_back(path);
	}
	closedir(dir);
}


static bool
find_archive(const std::vector<std::string>& disks,
	const std::string& partitionId, Source& source)
{
	// the partition the boot loader named, wherever it is
	if (!partitionId.empty()) {
		for (size_t i = 0; i < disks.size(); i++) {
			if (find_on_disk(disks[i].c_str(), partitionId, source))
				return true;
		}
		verbose("no archive on partition %s; trying every EFI system "
			"partition", partitionId.c_str());
	}

	// or a copy of "vendorfw" someone put on another EFI system partition
	for (size_t i = 0; i < disks.size(); i++) {
		if (find_on_disk(disks[i].c_str(), "", source))
			return true;
	}
	source.Close();
	return false;
}


static bool
open_archive_file(const char* path, Source& source)
{
	source.Close();
	source.fd = open(path, O_RDONLY);
	struct stat st;
	if (source.fd < 0 || fstat(source.fd, &st) != 0 || !S_ISREG(st.st_mode))
		return false;

	source.disk = new FileReader(source.fd, 1, st.st_size);
	source.file = source.disk;
	char identity[2048];
	snprintf(identity, sizeof(identity), "%s size %llu changed %lld", path,
		(unsigned long long)st.st_size, (long long)st.st_mtime);
	source.identity = identity;
	source.description = path;
	return true;
}


//	#pragma mark - the Wi-Fi interface


#ifdef __HAIKU__

/*!	The interfaces of the Wi-Fi driver that are up. */
static void
wifi_interfaces(std::vector<std::string>& names)
{
	BNetworkRoster& roster = BNetworkRoster::Default();
	BNetworkInterface interface;
	uint32 cookie = 0;
	while (roster.GetNextInterface(&cookie, interface) == B_OK) {
		const char* name = interface.Name();
		if (name != NULL && strncmp(name, kWifiDriver, strlen(kWifiDriver)) == 0
			&& (interface.Flags() & IFF_UP) != 0) {
			names.push_back(name);
		}
	}
}


/*!	Down and up again: the driver looks for its firmware when the interface
	is brought up and the chip is not running yet.
*/
static void
restart_interfaces(const std::vector<std::string>& names)
{
	for (size_t i = 0; i < names.size(); i++) {
		BNetworkInterface interface(names[i].c_str());
		if (!interface.Exists())
			continue;
		uint32 flags = interface.Flags();
		if ((flags & IFF_UP) == 0)
			continue;

		status_t status = interface.SetFlags(flags & ~IFF_UP);
		if (status == B_OK) {
			snooze(200000);
			status = interface.SetFlags(flags | IFF_UP);
		}
		if (status == B_OK)
			report(false, "restarted %s", names[i].c_str());
		else {
			report(true, "restarting %s failed: %s", names[i].c_str(),
				strerror(status));
		}
	}
}

#endif	// __HAIKU__


//	#pragma mark -


static void
usage(FILE* out)
{
	fprintf(out, "usage: %s [options]\n"
		"Copies the Wi-Fi and Bluetooth firmware of an Apple Silicon Mac "
		"from the\nvendor firmware archive on its EFI system partition "
		"(vendorfw/firmware.tar,\nput there by the Asahi Linux installer) to "
		"where the drivers look for it.\nDoes nothing on other machines, and "
		"nothing if it has been done already.\n\n"
		"  -v, --verbose         say what is going on\n"
		"  -f, --force           import even if nothing seems to have changed\n"
		"  -n, --dry-run         only list what would be installed\n"
		"      --no-restart      leave the Wi-Fi interface alone\n"
		"      --archive <file>  read this firmware.tar or .cpio, from "
		"wherever\n"
		"      --disk <path>     look on this disk (or disk image) only; may "
		"be repeated\n"
		"      --fdt <file>      the device tree (default %s)\n"
		"      --wifi <dir>      where Wi-Fi firmware goes\n"
		"      --bluetooth <dir> where Bluetooth firmware goes\n"
		"      --aop <dir>       where the light sensor's calibration goes\n"
		"      --isp <dir>       where the camera's calibration files go\n"
		"      --stamp <file>    where the record of the import is kept\n",
		kProgramName, kDeviceTreePath);
}


int
main(int argc, char** argv)
{
	bool force = false;
	bool dryRun = false;
	bool restart = true;
	const char* deviceTreePath = kDeviceTreePath;
	const char* archivePath = NULL;
	std::vector<std::string> disks;
	std::string wifiDirectory;
	std::string bluetoothDirectory;
	std::string aopDirectory;
	std::string ispDirectory;
	std::string stampPath;

	for (int i = 1; i < argc; i++) {
		const char* argument = argv[i];
		const char* value = i + 1 < argc ? argv[i + 1] : NULL;
		if (strcmp(argument, "-v") == 0 || strcmp(argument, "--verbose") == 0)
			sVerbose = true;
		else if (strcmp(argument, "-f") == 0
			|| strcmp(argument, "--force") == 0) {
			force = true;
		} else if (strcmp(argument, "-n") == 0
			|| strcmp(argument, "--dry-run") == 0) {
			dryRun = true;
		} else if (strcmp(argument, "--no-restart") == 0)
			restart = false;
		else if (strcmp(argument, "-h") == 0
			|| strcmp(argument, "--help") == 0) {
			usage(stdout);
			return 0;
		} else if (value != NULL && strcmp(argument, "--archive") == 0) {
			archivePath = value;
			i++;
		} else if (value != NULL && strcmp(argument, "--disk") == 0) {
			disks.push_back(value);
			i++;
		} else if (value != NULL && strcmp(argument, "--fdt") == 0) {
			deviceTreePath = value;
			i++;
		} else if (value != NULL && strcmp(argument, "--wifi") == 0) {
			wifiDirectory = value;
			i++;
		} else if (value != NULL && strcmp(argument, "--bluetooth") == 0) {
			bluetoothDirectory = value;
			i++;
		} else if (value != NULL && strcmp(argument, "--aop") == 0) {
			aopDirectory = value;
			i++;
		} else if (value != NULL && strcmp(argument, "--isp") == 0) {
			ispDirectory = value;
			i++;
		} else if (value != NULL && strcmp(argument, "--stamp") == 0) {
			stampPath = value;
			i++;
		} else {
			usage(stderr);
			return 1;
		}
	}

#ifdef __HAIKU__
	openlog(kProgramName, 0, LOG_DAEMON);
#else
	(void)restart;
#endif

	// Is this an Apple Silicon Mac at all?
	std::vector<uint8_t> blob;
	if (!read_whole_file(deviceTreePath, kMaxDeviceTreeSize, blob)) {
		verbose("no device tree (%s): not an Apple Silicon Mac",
			deviceTreePath);
		return 0;
	}
	DeviceTreeInfo tree;
	if (!parse_device_tree(blob.data(), blob.size(), tree)) {
		report(true, "%s is not a device tree", deviceTreePath);
		return 1;
	}
	if (!tree.IsApple()) {
		verbose("not an Apple Silicon Mac (%s)", tree.compatible.empty()
			? "no \"compatible\"" : tree.compatible[0].c_str());
		return 0;
	}

	std::string boards;
	for (size_t i = 0; i < tree.boardTypes.size(); i++)
		boards += (i > 0 ? ", " : "") + tree.boardTypes[i];
	verbose("%s; module %s; firmware partition %s",
		tree.compatible.empty() ? "?" : tree.compatible[0].c_str(),
		boards.empty() ? "unknown (taking the firmware of all)"
			: boards.c_str(),
		tree.systemPartition.empty() ? "not named"
			: tree.systemPartition.c_str());

	// where things go
#ifdef __HAIKU__
	char dataDirectory[B_PATH_NAME_LENGTH];
	if (find_directory(B_SYSTEM_NONPACKAGED_DATA_DIRECTORY, -1, false,
			dataDirectory, sizeof(dataDirectory)) != B_OK) {
		report(true, "no place for firmware");
		return 1;
	}
	std::string firmwareDirectory = std::string(dataDirectory) + "/firmware";
	if (wifiDirectory.empty())
		wifiDirectory = firmwareDirectory + "/broadcomfmac/apple-bwfm";
	if (bluetoothDirectory.empty())
		bluetoothDirectory = firmwareDirectory + "/bcm4377";
	if (aopDirectory.empty())
		aopDirectory = firmwareDirectory + "/apple_aop";
	if (ispDirectory.empty())
		ispDirectory = firmwareDirectory + "/apple_isp";
	if (stampPath.empty())
		stampPath = firmwareDirectory + "/apple_firmware_import.stamp";
#else
	if (wifiDirectory.empty() || bluetoothDirectory.empty()
		|| stampPath.empty()) {
		fprintf(stderr, "%s: --wifi, --bluetooth and --stamp are needed "
			"here\n", kProgramName);
		return 1;
	}
#endif

	// the archive
	Source source;
	if (archivePath != NULL) {
		if (!open_archive_file(archivePath, source)) {
			report(true, "cannot open %s", archivePath);
			return 1;
		}
	} else {
#ifdef __HAIKU__
		if (disks.empty())
			collect_disks("/dev/disk", 0, disks);
#endif
		if (!find_archive(disks, tree.systemPartition, source)) {
			report(false, "no vendor firmware archive (vendorfw/firmware.tar "
				"on the EFI system partition%s%s) on %d disk(s): no firmware "
				"for Wi-Fi and Bluetooth", tree.systemPartition.empty()
					? "" : " ", tree.systemPartition.c_str(),
				(int)disks.size());
			return 0;
		}
	}
	verbose("archive: %s", source.description.c_str());

	if (!force && !dryRun
		&& stamp_is_current(stampPath, source.identity, tree.boardTypes)) {
		verbose("nothing to do: the firmware of this archive is installed");
		return 0;
	}

	FirmwareArchive archive;
	if (!archive.Open(*source.Reader())) {
		report(true, "%s %s", source.description.c_str(),
			archive.Error().c_str());
		return 1;
	}
	verbose("%s archive with %d entries", archive.Format(),
		(int)archive.Entries().size());

#ifdef __HAIKU__
	// An interface that is up before the firmware is there belongs to a
	// driver that has looked for it in vain already.
	std::vector<std::string> interfaces;
	if (restart && !dryRun)
		wifi_interfaces(interfaces);
#endif

	ImportOptions options;
	options.boardTypes = tree.boardTypes;
	options.wifiDirectory = wifiDirectory;
	options.bluetoothDirectory = bluetoothDirectory;
	options.aopDirectory = aopDirectory;
	options.ispDirectory = ispDirectory;
	options.dryRun = dryRun;
	options.verbose = sVerbose;

	ImportResult result;
	bool imported = import_firmware(archive, *source.Reader(), options,
		result);
	for (size_t i = 0; i < result.skipped.size(); i++)
		report(true, "skipped: %s", result.skipped[i].c_str());
	if (!imported) {
		report(true, "import from %s failed: %s", source.description.c_str(),
			result.error.c_str());
		return 1;
	}

	if (dryRun) {
		for (size_t i = 0; i < result.files.size(); i++)
			printf("%s\n", result.files[i].c_str());
		return 0;
	}
	for (size_t i = 0; i < result.files.size(); i++)
		verbose("installed %s", result.files[i].c_str());

	if (result.files.empty()) {
		report(true, "%s has no firmware for %s", source.description.c_str(),
			boards.empty() ? "Broadcom modules" : boards.c_str());
		return 1;
	}

	std::string stamp = make_stamp(source.identity, tree.boardTypes,
		result.files);
	if (!write_file_atomically(stampPath, stamp.data(), stamp.length())) {
		// the next boot does it again; no harm in that
		report(true, "cannot write %s: %s", stampPath.c_str(),
			strerror(errno));
	}

	char camera[64] = "";
	if (result.ispFiles > 0) {
		snprintf(camera, sizeof(camera), ", %u camera calibration files",
			(unsigned)result.ispFiles);
	}
	report(false, "installed %u Wi-Fi and %u Bluetooth firmware files%s%s "
		"(%llu KiB) of %s from %s", (unsigned)result.wifiFiles,
		(unsigned)result.bluetoothFiles, camera, result.aopFiles > 0
			? " and the light sensor's calibration" : "",
		(unsigned long long)(result.bytes / 1024),
		boards.empty() ? "all modules" : boards.c_str(),
		source.description.c_str());

	// A driver that had its firmware runs, and is left alone: the new files
	// are for its next start. (Taking a working interface down would also
	// cost it its network: the net_server joins one by itself only once.)
	if (result.wifiFiles > 0) {
		if (result.hadWifiImage)
			verbose("the Wi-Fi driver had firmware before: no restart");
		else {
			verbose("the Wi-Fi driver had no firmware before: its interface "
				"is restarted if it is up");
#ifdef __HAIKU__
			if (restart)
				restart_interfaces(interfaces);
#endif
		}
	}
	return 0;
}
