/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Host test of what apple_firmware_import reads: the device tree, the
	partition table, the FAT file system and the two archive formats. Run by
	run.sh, which makes the files:

		unit_test <device tree> <firmware.tar> <firmware.cpio> <disk image>

	Beyond reading them right, none of the readers may crash or run away on
	a damaged input: each is fed thousands of them (built with the address
	sanitizer). The program meets disks it knows nothing about, at boot.
*/


#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <map>
#include <string>
#include <vector>

#include "ByteReader.h"
#include "DeviceTree.h"
#include "FatVolume.h"
#include "FirmwareArchive.h"
#include "GptTable.h"
#include "Importer.h"


static int sFailures = 0;
static int sChecks = 0;

#define CHECK(condition) \
	do { \
		sChecks++; \
		if (!(condition)) { \
			sFailures++; \
			printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		} \
	} while (false)


static std::vector<uint8_t>
load(const char* path, size_t maxSize = SIZE_MAX)
{
	std::vector<uint8_t> data;
	int fd = open(path, O_RDONLY);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) != 0) {
		printf("cannot open %s\n", path);
		exit(2);
	}
	size_t size = (size_t)st.st_size < maxSize ? (size_t)st.st_size : maxSize;
	data.resize(size);
	if (pread(fd, data.data(), size, 0) != (ssize_t)size) {
		printf("cannot read %s\n", path);
		exit(2);
	}
	close(fd);
	return data;
}


static uint32_t sRandom = 12345;

static uint32_t
next_random()
{
	sRandom = sRandom * 1664525 + 1013904223;
	return sRandom >> 8;
}


//	#pragma mark -


static void
test_names()
{
	std::vector<std::string> boards;
	boards.push_back("apple,santorini");
	std::string file;

	CHECK(firmware_kind("brcm/brcmfmac4378b1-pcie.apple,santorini.bin",
		boards, file) == kWifiFirmware);
	CHECK(file == "brcmfmac4378b1-pcie.apple,santorini.bin");
	CHECK(firmware_kind("brcm/brcmfmac4378b1-pcie.apple,santorini-RASP-m.txt",
		boards, file) == kWifiFirmware);
	CHECK(firmware_kind(
		"brcm/brcmfmac4378b1-pcie.apple,santorini-RASP-u-6.5-X3.txt", boards,
		file) == kWifiFirmware);
	CHECK(firmware_kind("brcm/brcmbt4378b1-apple,santorini-u.ptb", boards,
		file) == kBluetoothFirmware);
	CHECK(file == "brcmbt4378b1-apple,santorini-u.ptb");

	// other boards, a board whose name only starts the same, other things
	CHECK(firmware_kind("brcm/brcmfmac4378b1-pcie.apple,maldives.bin", boards,
		file) == kNoFirmware);
	CHECK(firmware_kind("brcm/brcmfmac4378b1-pcie.apple,santorinix.bin",
		boards, file) == kNoFirmware);
	CHECK(firmware_kind("brcm/brcmfmac4378b1-pcie.apple.bin", boards, file)
		== kNoFirmware);
	CHECK(firmware_kind("apple/dcp-j457.bin", boards, file) == kNoFirmware);
	CHECK(firmware_kind("apple/aop-als-cal.bin", boards, file)
		== kAOPCalibration);
	CHECK(file == "aop-als-cal.bin");
	CHECK(firmware_kind("apple/aop-als-cal.bin.old", boards, file)
		== kNoFirmware);
	CHECK(firmware_kind("aop-als-cal.bin", boards, file) == kNoFirmware);
	CHECK(firmware_kind("apple/isp_8720_01XX.dat", boards, file)
		== kISPCalibration);
	CHECK(file == "isp_8720_01XX.dat");
	CHECK(firmware_kind("apple/isp_8720_01XX.dat.old", boards, file)
		== kNoFirmware);
	CHECK(firmware_kind("apple/sub/isp_8720_01XX.dat", boards, file)
		== kNoFirmware);
	CHECK(firmware_kind("isp_8720_01XX.dat", boards, file) == kNoFirmware);
	CHECK(firmware_kind("brcmfmac4378b1-pcie.apple,santorini.bin", boards,
		file) == kNoFirmware);
	CHECK(firmware_kind("brcm/sub/brcmfmac4378b1-pcie.apple,santorini.bin",
		boards, file) == kNoFirmware);
	CHECK(firmware_kind("brcm/.brcmfmac", boards, file) == kNoFirmware);

	// a machine whose device tree names no board gets them all
	std::vector<std::string> none;
	CHECK(firmware_kind("brcm/brcmfmac4378b1-pcie.apple,maldives.bin", none,
		file) == kWifiFirmware);
	CHECK(firmware_kind("brcm/brcmbt4387c2-apple,maui.bin", none, file)
		== kBluetoothFirmware);
	CHECK(firmware_kind("apple/dcp-j457.bin", none, file) == kNoFirmware);

	CHECK(same_guid("5E1F0C2A-7B3D-4E9A-8C41-2D6B9A0E7F13",
		"5e1f0c2a-7b3d-4e9a-8c41-2d6b9a0e7f13"));
	CHECK(!same_guid("", ""));
	CHECK(crc32_of("123456789", 9) == 0xcbf43926);
}


static void
test_device_tree(const std::vector<uint8_t>& blob)
{
	DeviceTreeInfo info;
	CHECK(parse_device_tree(blob.data(), blob.size(), info));
	CHECK(info.IsApple());
	CHECK(info.compatible.size() == 3 && info.compatible[0] == "apple,j457");
	CHECK(info.systemPartition == "5e1f0c2a-7b3d-4e9a-8c41-2d6b9a0e7f13");
	CHECK(info.boardTypes.size() == 1
		&& info.boardTypes[0] == "apple,santorini");

	// cut short and damaged trees: an answer, not a crash
	for (size_t size = 0; size < blob.size(); size += 7) {
		DeviceTreeInfo cut;
		std::vector<uint8_t> copy(blob.begin(), blob.begin() + size);
		parse_device_tree(copy.data(), copy.size(), cut);
	}
	for (int i = 0; i < 20000; i++) {
		std::vector<uint8_t> copy(blob);
		for (int flips = next_random() % 4 + 1; flips > 0; flips--)
			copy[next_random() % copy.size()] = next_random();
		DeviceTreeInfo damaged;
		parse_device_tree(copy.data(), copy.size(), damaged);
	}
}


/*!	name -> size and checksum of the contents, links followed */
typedef std::map<std::string, std::pair<uint64_t, uint32_t> > Contents;


static bool
contents_of(ByteReader& reader, Contents& contents, const char*& format)
{
	FirmwareArchive archive;
	if (!archive.Open(reader))
		return false;
	format = archive.Format();
	for (size_t i = 0; i < archive.Entries().size(); i++) {
		const FirmwareArchive::Entry& entry = archive.Entries()[i];
		const FirmwareArchive::Entry* data = archive.Resolve(entry);
		if (data == NULL)
			continue;
		std::vector<uint8_t> bytes(data->size);
		if (!reader.ReadAt(data->offset, bytes.data(), bytes.size()))
			return false;
		contents[entry.name] = std::make_pair(data->size,
			crc32_of(bytes.data(), bytes.size()));
	}
	return true;
}


static void
test_archives(const std::vector<uint8_t>& tar,
	const std::vector<uint8_t>& cpio)
{
	MemoryReader tarReader(tar.data(), tar.size());
	MemoryReader cpioReader(cpio.data(), cpio.size());
	Contents tarContents;
	Contents cpioContents;
	const char* format = "";
	CHECK(contents_of(tarReader, tarContents, format));
	CHECK(strcmp(format, "tar") == 0);
	CHECK(contents_of(cpioReader, cpioContents, format));
	CHECK(strcmp(format, "cpio") == 0);

	// the cpio has the same files, and the installer's list
	CHECK(cpioContents.erase(".vendorfw.manifest") == 1);
	CHECK(tarContents.size() > 10);
	CHECK(tarContents == cpioContents);

	// a link to another board's file (one of the made-up boards: run.sh may
	// have put a Mac's real files in the place of "santorini"), and a name
	// of more than 100 characters
	FirmwareArchive archive;
	CHECK(archive.Open(tarReader));
	const FirmwareArchive::Entry* link
		= archive.Find("brcm/brcmfmac4378b1-pcie.apple,tokara.clm_blob");
	CHECK(link != NULL && !link->link.empty());
	if (link != NULL) {
		const FirmwareArchive::Entry* data = archive.Resolve(*link);
		CHECK(data != NULL && data != link && data->size > 0);
	}
	std::string longName = "brcm/";
	for (int i = 0; i < 30; i++)
		longName += "long";
	longName += ".bin";
	CHECK(archive.Find(longName) != NULL);
	CHECK(tarContents.count(longName) == 1
		&& tarContents[longName].first == 100);

	// cut short and damaged archives
	const std::vector<uint8_t>* archives[2] = { &tar, &cpio };
	for (int which = 0; which < 2; which++) {
		const std::vector<uint8_t>& original = *archives[which];
		// the headers are where the damage matters: the first 64 KiB
		size_t span = original.size() < 65536 ? original.size() : 65536;
		for (size_t size = 0; size < span; size += 13) {
			MemoryReader reader(original.data(), size);
			FirmwareArchive cut;
			cut.Open(reader);
		}
		for (int i = 0; i < 3000; i++) {
			std::vector<uint8_t> copy(original);
			for (int flips = next_random() % 6 + 1; flips > 0; flips--)
				copy[next_random() % span] = next_random();
			MemoryReader reader(copy.data(), copy.size());
			FirmwareArchive damaged;
			if (damaged.Open(reader)) {
				for (size_t e = 0; e < damaged.Entries().size(); e++) {
					const FirmwareArchive::Entry* data
						= damaged.Resolve(damaged.Entries()[e]);
					if (data != NULL) {
						// what an entry points at is inside the archive
						CHECK(data->offset <= copy.size()
							&& data->size <= copy.size() - data->offset);
					}
				}
			}
		}
	}

	// a link that goes in a circle leads nowhere
	FirmwareArchive::Entry loop;
	loop.link = "brcm/nothing";
	CHECK(archive.Resolve(loop) == NULL);
}


/*!	Walks a disk the way the program does, reading all it finds. */
static bool
walk_disk(ByteReader& disk, uint32_t blockSize, uint64_t& bytesRead)
{
	std::vector<GptPartition> partitions;
	if (!read_gpt(disk, blockSize, partitions))
		return false;

	bool found = false;
	for (size_t i = 0; i < partitions.size(); i++) {
		SubReader partition(disk, partitions[i].offset, partitions[i].size);
		FatVolume volume(partition);
		if (!volume.Mount())
			continue;

		std::vector<FatVolume::Entry> entries;
		volume.ReadDirectory(NULL, entries);
		static const char* const kPaths[] = { "vendorfw/firmware.tar",
			"vendorfw/firmware.cpio", "vendorfw/manifest.txt" };
		for (int p = 0; p < 3; p++) {
			FatVolume::Entry entry;
			if (!volume.Lookup(kPaths[p], entry))
				continue;
			ByteReader* file = volume.OpenFile(entry);
			if (file == NULL)
				continue;
			if (file->Size() > 64 * 1024 * 1024) {
				// a damaged directory entry; the program reads no file whole
				delete file;
				continue;
			}
			std::vector<uint8_t> data(file->Size());
			if (file->ReadAt(0, data.data(), data.size())) {
				bytesRead += data.size();
				found = true;
				if (p < 2) {
					MemoryReader reader(data.data(), data.size());
					FirmwareArchive archive;
					archive.Open(reader);
				}
			}
			delete file;
		}
	}
	return found;
}


static void
test_disk(const char* path)
{
	// the partition table and the file system's tables are at the start
	// of the image; the rest is read from the file
	struct Overlay : ByteReader {
		int						fd;
		uint64_t				size;
		std::vector<uint8_t>	head;

		virtual bool ReadAt(uint64_t offset, void* buffer, size_t length)
		{
			if (offset > size || length > size - offset)
				return false;
			if (pread(fd, buffer, length, offset) != (ssize_t)length)
				return false;
			if (offset < head.size()) {
				size_t part = head.size() - offset;
				memcpy(buffer, head.data() + offset,
					part < length ? part : length);
			}
			return true;
		}

		virtual uint64_t Size() const
		{
			return size;
		}
	};

	Overlay disk;
	disk.fd = open(path, O_RDONLY);
	struct stat st;
	CHECK(disk.fd >= 0 && fstat(disk.fd, &st) == 0);
	if (disk.fd < 0)
		return;
	disk.size = st.st_size;
	const size_t kHeadSize = 8 * 1024 * 1024;
	std::vector<uint8_t> original = load(path, kHeadSize);

	uint32_t blockSize = 0;
	uint64_t bytesRead = 0;
	disk.head = original;
	if (walk_disk(disk, 512, bytesRead))
		blockSize = 512;
	else if (walk_disk(disk, 4096, bytesRead))
		blockSize = 4096;
	CHECK(blockSize != 0);
	CHECK(bytesRead > 1024 * 1024);
	if (blockSize == 0)
		return;

	// Damage in the tables: where the partitions' file systems start, and
	// the partition table itself.
	std::vector<GptPartition> partitions;
	CHECK(read_gpt(disk, blockSize, partitions));
	std::vector<uint64_t> spots;
	spots.push_back(blockSize);
	spots.push_back(2 * blockSize);
	for (size_t i = 0; i < partitions.size(); i++) {
		for (uint64_t offset = 0; offset < 256 * 1024; offset += 4096) {
			if (partitions[i].offset + offset + 4096 <= kHeadSize)
				spots.push_back(partitions[i].offset + offset);
		}
	}

	int stillFound = 0;
	for (int i = 0; i < 1500; i++) {
		disk.head = original;
		for (int flips = next_random() % 8 + 1; flips > 0; flips--) {
			uint64_t spot = spots[next_random() % spots.size()];
			// mostly in the first block of a spot: the headers
			uint32_t range = next_random() % 4 == 0 ? 4096 : 512;
			disk.head[spot + next_random() % range] = next_random();
		}
		uint64_t ignored = 0;
		if (walk_disk(disk, blockSize, ignored))
			stillFound++;
	}
	printf("  %s: %d of 1500 damaged disks still gave an archive\n", path,
		stillFound);
	close(disk.fd);
}


int
main(int argc, char** argv)
{
	if (argc < 5) {
		printf("usage: unit_test <dtb> <tar> <cpio> <disk image>...\n");
		return 2;
	}

	test_names();
	test_device_tree(load(argv[1]));
	test_archives(load(argv[2]), load(argv[3]));
	for (int i = 4; i < argc; i++)
		test_disk(argv[i]);

	printf("%d checks, %d failed\n", sChecks, sFailures);
	return sFailures == 0 ? 0 : 1;
}
