/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "GptTable.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>


static const char* const kSystemPartitionType
	= "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";
static const uint32_t kMaxEntries = 1024;


bool
GptPartition::IsSystemPartition() const
{
	return type == kSystemPartitionType;
}


std::string
guid_to_string(const uint8_t* guid)
{
	// the first three fields are little endian, the rest is bytes in order
	char string[40];
	snprintf(string, sizeof(string),
		"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		guid[3], guid[2], guid[1], guid[0], guid[5], guid[4], guid[7],
		guid[6], guid[8], guid[9], guid[10], guid[11], guid[12], guid[13],
		guid[14], guid[15]);
	return string;
}


bool
same_guid(const std::string& a, const std::string& b)
{
	if (a.length() != b.length() || a.empty())
		return false;
	for (size_t i = 0; i < a.length(); i++) {
		if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
			return false;
	}
	return true;
}


bool
read_gpt(ByteReader& disk, uint32_t blockSize,
	std::vector<GptPartition>& partitions)
{
	partitions.clear();
	if (blockSize < 512 || blockSize > 65536
		|| (blockSize & (blockSize - 1)) != 0) {
		return false;
	}

	// the header is the second block
	std::vector<uint8_t> block(blockSize);
	if (!disk.ReadAt(blockSize, block.data(), blockSize))
		return false;
	const uint8_t* header = block.data();
	if (memcmp(header, "EFI PART", 8) != 0)
		return false;

	uint32_t headerSize = read_le32(header + 12);
	if (headerSize < 92 || headerSize > blockSize)
		return false;
	uint32_t headerChecksum = read_le32(header + 16);
	std::vector<uint8_t> copy(header, header + headerSize);
	memset(copy.data() + 16, 0, 4);
	if (crc32_of(copy.data(), headerSize) != headerChecksum)
		return false;

	uint64_t entriesBlock = read_le64(header + 72);
	uint32_t entryCount = read_le32(header + 80);
	uint32_t entrySize = read_le32(header + 84);
	if (entryCount == 0 || entryCount > kMaxEntries || entrySize < 128
		|| entrySize > 4096
		|| entriesBlock > disk.Size() / blockSize) {
		return false;
	}

	std::vector<uint8_t> entries((size_t)entryCount * entrySize);
	if (!disk.ReadAt(entriesBlock * blockSize, entries.data(),
			entries.size())) {
		return false;
	}
	if (crc32_of(entries.data(), entries.size()) != read_le32(header + 88))
		return false;

	static const uint8_t kUnused[16] = {};
	for (uint32_t i = 0; i < entryCount; i++) {
		const uint8_t* entry = entries.data() + (size_t)i * entrySize;
		if (memcmp(entry, kUnused, 16) == 0)
			continue;

		uint64_t first = read_le64(entry + 32);
		uint64_t last = read_le64(entry + 40);
		uint64_t blocks = disk.Size() / blockSize;
		if (first > last || last >= blocks)
			continue;

		GptPartition partition;
		partition.type = guid_to_string(entry);
		partition.id = guid_to_string(entry + 16);
		partition.offset = first * blockSize;
		partition.size = (last - first + 1) * blockSize;
		partitions.push_back(partition);
	}
	return true;
}
