/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_NVME_GPT_POLICY_H
#define APPLE_NVME_GPT_POLICY_H


/*!	Which blocks of a Mac's internal SSD air/OS may write when the driver's
	settings say nothing ("writable" absent): the partitions that are
	air/OS's own by the disk's GUID partition table, and nothing else.

	A partition is air/OS's when it is none of Apple's own types nor an EFI
	system partition, and
	- its type is BFS (Haiku's GUID 42465331-3BA3-10F1-802A-4861696B7521,
	  which neither macOS nor Linux use), or
	- it is named "airOS", or
	- it holds a BFS file system (its superblock, with all three magic
	  numbers, 512 bytes into the partition): only Haiku writes one. This
	  is the partition an air/OS image was copied into from macOS, whose
	  diskutil makes partitions of a known type without a name.
	The table itself, macOS's containers, the recovery system, every EFI
	system partition, other systems' partitions and the free space stay
	read-only: changing the partitions is done from macOS or Linux
	(docs/apple-silicon/INSTALL.md).

	The table is believed only whole: the header's signature, its place
	(block 1), both checksums, the entry array inside the disk, every used
	entry inside the usable blocks and no two of them overlapping. A table
	that fails any of these makes nothing writable.

	No Haiku and no Mac needed: test/run.sh feeds it tables.
*/


#include <stddef.h>
#include <stdint.h>
#include <string.h>


#define APPLE_NVME_GPT_MAX_RANGES	8

struct apple_nvme_gpt_header {
	uint64_t	entries_block;
	uint32_t	entry_count;
	uint32_t	entry_size;
	uint32_t	entries_crc;
	uint64_t	first_usable;
	uint64_t	last_usable;
};

struct apple_nvme_write_range {
	uint64_t	first;		// blocks, both included
	uint64_t	last;
	uint32_t	index;		// the entry's number, from 1 as Linux counts
};


static inline uint32_t
apple_nvme_gpt_crc32(const uint8_t* data, size_t length)
{
	uint32_t crc = 0xffffffff;
	for (size_t i = 0; i < length; i++) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320 & (0 - (crc & 1)));
	}
	return ~crc;
}


static inline uint32_t
apple_nvme_gpt_le32(const uint8_t* data)
{
	return (uint32_t)data[0] | (uint32_t)data[1] << 8
		| (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}


static inline uint64_t
apple_nvme_gpt_le64(const uint8_t* data)
{
	return apple_nvme_gpt_le32(data)
		| (uint64_t)apple_nvme_gpt_le32(data + 4) << 32;
}


/*!	Reads the header in block 1 (\a block, \a blockSize bytes) of a disk of
	\a blockCount blocks. Returns NULL if it is one to believe, else why not.
*/
static inline const char*
apple_nvme_gpt_parse_header(const uint8_t* block, size_t blockSize,
	uint64_t blockCount, apple_nvme_gpt_header& header)
{
	if (blockSize < 512 || blockCount < 4)
		return "no disk to speak of";
	if (memcmp(block, "EFI PART", 8) != 0)
		return "no GUID partition table";
	// (92 bytes in every table seen; more would be reserved fields)
	uint32_t headerSize = apple_nvme_gpt_le32(block + 12);
	uint8_t copy[512];
	if (headerSize < 92 || headerSize > blockSize || headerSize > sizeof(copy))
		return "the table's header has an odd size";
	memcpy(copy, block, headerSize);
	memset(copy + 16, 0, 4);
	if (apple_nvme_gpt_crc32(copy, headerSize)
			!= apple_nvme_gpt_le32(block + 16)) {
		return "the table's header checksum is wrong";
	}
	if (apple_nvme_gpt_le64(block + 24) != 1)
		return "the table's header is not in block 1";

	header.first_usable = apple_nvme_gpt_le64(block + 40);
	header.last_usable = apple_nvme_gpt_le64(block + 48);
	header.entries_block = apple_nvme_gpt_le64(block + 72);
	header.entry_count = apple_nvme_gpt_le32(block + 80);
	header.entry_size = apple_nvme_gpt_le32(block + 84);
	header.entries_crc = apple_nvme_gpt_le32(block + 88);

	if (header.entry_size < 128 || header.entry_size > 4096
		|| (header.entry_size & (header.entry_size - 1)) != 0
		|| header.entry_count == 0 || header.entry_count > 4096) {
		return "the table's entries have an odd size or number";
	}
	uint64_t entryBlocks = ((uint64_t)header.entry_count * header.entry_size
		+ blockSize - 1) / blockSize;
	if (header.entries_block < 2 || header.entries_block >= blockCount
		|| entryBlocks > blockCount - header.entries_block) {
		return "the table's entries are not on the disk";
	}
	if (header.first_usable > header.last_usable
		|| header.last_usable >= blockCount
		|| header.first_usable < header.entries_block + entryBlocks) {
		return "the table's usable blocks make no sense";
	}
	return NULL;
}


static inline bool
apple_nvme_gpt_is_type(const uint8_t* guid, uint32_t a, uint16_t b,
	uint16_t c, const uint8_t d[8])
{
	// mixed endian, as GUIDs are stored
	return apple_nvme_gpt_le32(guid) == a
		&& (uint16_t)(guid[4] | guid[5] << 8) == b
		&& (uint16_t)(guid[6] | guid[7] << 8) == c
		&& memcmp(guid + 8, d, 8) == 0;
}


/*!	Whether a partition type is one of Apple's (their GUIDs share the last
	six bytes, 00306543ECAC: APFS, HFS+, the boot, recovery and Apple
	Silicon system containers) or the EFI system partition.
*/
static inline bool
apple_nvme_gpt_foreign_type(const uint8_t* guid)
{
	static const uint8_t kAppleNode[6] = { 0x00, 0x30, 0x65, 0x43, 0xec, 0xac };
	if (memcmp(guid + 10, kAppleNode, 6) == 0)
		return true;
	static const uint8_t kEspTail[8]
		= { 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b };
	return apple_nvme_gpt_is_type(guid, 0xc12a7328, 0xf81f, 0x11d2, kEspTail);
}


static inline bool
apple_nvme_gpt_bfs_type(const uint8_t* guid)
{
	static const uint8_t kBfsTail[8]
		= { 0x80, 0x2a, 0x48, 0x61, 0x69, 0x6b, 0x75, 0x21 };
	return apple_nvme_gpt_is_type(guid, 0x42465331, 0x3ba3, 0x10f1, kBfsTail);
}


/*!	Whether the entry's name (UTF-16LE, 36 characters) is exactly "airOS". */
static inline bool
apple_nvme_gpt_named_airos(const uint8_t* entry)
{
	static const char kName[] = "airOS";
	const uint8_t* name = entry + 56;
	for (size_t i = 0; i < 36; i++) {
		uint16_t character = name[i * 2] | name[i * 2 + 1] << 8;
		uint16_t wanted = i < sizeof(kName) - 1 ? (uint8_t)kName[i] : 0;
		if (character != wanted)
			return false;
		if (character == 0)
			return true;
	}
	return false;
}


/*!	Whether \a data, the first bytes of a partition (at least 1024), hold a
	BFS superblock: the three magic numbers, the byte order, a block size
	of a power of two from 1 to 64 KiB. (BFS on a little endian machine.)
*/
static inline bool
apple_nvme_is_bfs(const uint8_t* data, size_t size)
{
	if (size < 1024)
		return false;
	const uint8_t* block = data + 512;
	uint32_t blockSize = apple_nvme_gpt_le32(block + 40);
	return apple_nvme_gpt_le32(block + 32) == 0x42465331		// "BFS1"
		&& apple_nvme_gpt_le32(block + 36) == 0x42494745		// "BIGE"
		&& apple_nvme_gpt_le32(block + 68) == 0xdd121031
		&& apple_nvme_gpt_le32(block + 112) == 0x15b6830e
		&& blockSize >= 1024 && blockSize <= 65536
		&& (blockSize & (blockSize - 1)) == 0;
}


/*!	Reads the first bytes of the partition from block \a first into a
	buffer of at least 1024 bytes and returns how many it read (0: none).
*/
typedef size_t (*apple_nvme_read_start)(void* cookie, uint64_t first,
	const uint8_t** _data);


/*!	The partitions of the entry array \a entries (header.entry_count *
	header.entry_size bytes, as read from the disk) that air/OS may write.
	Returns NULL and fills in \a ranges and \a _count (none is an answer
	too), or why the table is not believed (\a _count is then 0).
*/
static inline const char*
apple_nvme_gpt_writable(const apple_nvme_gpt_header& header,
	const uint8_t* entries, size_t size, apple_nvme_write_range* ranges,
	uint32_t maxRanges, uint32_t* _count, apple_nvme_read_start readStart,
	void* cookie)
{
	*_count = 0;
	size_t arraySize = (size_t)header.entry_count * header.entry_size;
	if (size < arraySize)
		return "the table's entries were not all read";
	if (apple_nvme_gpt_crc32(entries, arraySize) != header.entries_crc)
		return "the table's entries checksum is wrong";

	static const uint8_t kUnused[16] = {};
	uint32_t count = 0;
	for (uint32_t i = 0; i < header.entry_count; i++) {
		const uint8_t* entry = entries + (size_t)i * header.entry_size;
		if (memcmp(entry, kUnused, 16) == 0)
			continue;
		uint64_t first = apple_nvme_gpt_le64(entry + 32);
		uint64_t last = apple_nvme_gpt_le64(entry + 40);
		if (first > last || first < header.first_usable
			|| last > header.last_usable) {
			return "a partition lies outside the usable blocks";
		}
		// no two partitions overlap
		for (uint32_t j = 0; j < i; j++) {
			const uint8_t* other = entries + (size_t)j * header.entry_size;
			if (memcmp(other, kUnused, 16) == 0)
				continue;
			if (first <= apple_nvme_gpt_le64(other + 40)
				&& apple_nvme_gpt_le64(other + 32) <= last) {
				return "two partitions overlap";
			}
		}

		if (apple_nvme_gpt_foreign_type(entry))
			continue;
		bool ours = apple_nvme_gpt_bfs_type(entry)
			|| apple_nvme_gpt_named_airos(entry);
		if (!ours && readStart != NULL) {
			const uint8_t* start = NULL;
			size_t length = readStart(cookie, first, &start);
			ours = start != NULL && apple_nvme_is_bfs(start, length);
		}
		if (!ours)
			continue;
		if (count == maxRanges)
			return "more air/OS partitions than the driver keeps";
		ranges[count].first = first;
		ranges[count].last = last;
		ranges[count].index = i + 1;
		count++;
	}
	*_count = count;
	return NULL;
}


#endif	// APPLE_NVME_GPT_POLICY_H
