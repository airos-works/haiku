/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Host test of apple_nvme's trim checks (trim_check.h) with nvme_disk's
	range arithmetic (trim_range.h), on the lab Mac's disk: 122138133 blocks
	of 4096 bytes, writable blocks 89056006 to 98784773 (its air/OS
	partition).
*/


#include <stdio.h>
#include <stdint.h>
#include <vector>

#include "trim_check.h"
#include "trim_range.h"


static int sFailures;


static void
check(bool condition, const char* what)
{
	if (!condition) {
		printf("FAILED: %s\n", what);
		sFailures++;
	}
}


static const uint64_t kBlockSize = 4096;
static const uint64_t kBlockCount = 122138133;
static const uint64_t kFirst = 89056006;
static const uint64_t kLast = 98784773;


struct dsm_command {
	std::vector<apple_nvme_dsm_range> ranges;
};


/*!	What the driver does with byte ranges: 0 and the commands it would send,
	or 1 for "bad value", 2 for "refused: outside the writable range".
*/
static int
trim(const std::vector<std::pair<uint64_t, uint64_t> >& byteRanges,
	uint64_t first, uint64_t last, std::vector<dsm_command>& commands,
	uint64_t blockCount = kBlockCount)
{
	commands.clear();
	const uint64_t deviceSize = blockCount * kBlockSize;
	if (byteRanges.size() > 256)
		return 1;
	for (const auto& range : byteRanges) {
		uint64_t lba, blocks;
		if (!nvme_normalize_trim_range(deviceSize, kBlockSize, range.first,
				range.second, lba, blocks)) {
			return 1;
		}
		if (!apple_nvme_trim_writable(lba, blocks, first, last))
			return 2;
	}

	NVMeTrimBatch batch(256, UINT32_MAX, 0);
	dsm_command current;
	for (const auto& range : byteRanges) {
		uint64_t lba, blocks;
		nvme_normalize_trim_range(deviceSize, kBlockSize, range.first,
			range.second, lba, blocks);
		while (blocks != 0) {
			uint32_t count = batch.Add(blocks);
			if (count == 0) {
				commands.push_back(current);
				current.ranges.clear();
				batch.Reset();
				continue;
			}
			current.ranges.push_back({0, count, lba});
			lba += count;
			blocks -= count;
		}
	}
	if (!current.ranges.empty())
		commands.push_back(current);
	return 0;
}


int
main()
{
	// the writable range itself
	check(apple_nvme_trim_writable(kFirst, 1, kFirst, kLast), "first block");
	check(apple_nvme_trim_writable(kLast, 1, kFirst, kLast), "last block");
	check(apple_nvme_trim_writable(kFirst, kLast - kFirst + 1, kFirst, kLast),
		"the whole partition");
	check(!apple_nvme_trim_writable(kFirst - 1, 1, kFirst, kLast),
		"the block before");
	check(!apple_nvme_trim_writable(kLast + 1, 1, kFirst, kLast),
		"the block after");
	check(!apple_nvme_trim_writable(kFirst - 1, 2, kFirst, kLast),
		"across the start");
	check(!apple_nvme_trim_writable(kLast, 2, kFirst, kLast),
		"across the end");
	check(!apple_nvme_trim_writable(kFirst, UINT64_MAX, kFirst, kLast),
		"a huge count");
	check(!apple_nvme_trim_writable(UINT64_MAX, 1, kFirst, kLast),
		"a huge block");
	check(apple_nvme_trim_writable(0, 0, kFirst, kLast), "nothing at all");
	check(apple_nvme_trim_writable(0, kBlockCount, 0, UINT64_MAX),
		"no range set: the whole disk");
	check(apple_nvme_trim_writable(UINT64_MAX, 1, 0, UINT64_MAX),
		"no range set: the last block there is");
	check(sizeof(apple_nvme_dsm_range) == 16, "a DSM range is 16 bytes");

	std::vector<dsm_command> commands;

	// inside the partition, whole blocks
	int result = trim({{kFirst * kBlockSize, 1024 * kBlockSize}}, kFirst, kLast,
		commands);
	check(result == 0 && commands.size() == 1
		&& commands[0].ranges.size() == 1
		&& commands[0].ranges[0].starting_lba == kFirst
		&& commands[0].ranges[0].length == 1024, "1024 blocks at the start");

	// partial blocks at both ends are left alone, and so may lie outside
	result = trim({{kFirst * kBlockSize - 100, 3 * kBlockSize + 200}}, kFirst,
		kLast, commands);
	check(result == 0 && commands.size() == 1
		&& commands[0].ranges[0].starting_lba == kFirst
		&& commands[0].ranges[0].length == 3,
		"partial blocks at the ends");

	// a partial block only: nothing to send
	result = trim({{kFirst * kBlockSize + 1, 100}}, kFirst, kLast, commands);
	check(result == 0 && commands.empty(), "less than a block");

	// one range outside refuses all, also the ones before it
	result = trim({{kFirst * kBlockSize, kBlockSize},
		{(kFirst - 10) * kBlockSize, kBlockSize}}, kFirst, kLast, commands);
	check(result == 2 && commands.empty(), "one range before the partition");
	result = trim({{kFirst * kBlockSize, kBlockSize},
		{kLast * kBlockSize, 2 * kBlockSize}}, kFirst, kLast, commands);
	check(result == 2, "one range across the partition's end");
	result = trim({{0, kBlockSize}}, kFirst, kLast, commands);
	check(result == 2, "the disk's first block (the GPT)");

	// beyond the disk: a bad value; up to its end: cut at its end
	result = trim({{kBlockCount * kBlockSize, kBlockSize}}, 0, UINT64_MAX,
		commands);
	check(result == 1, "beyond the disk");
	result = trim({{(kBlockCount - 1) * kBlockSize, 10 * kBlockSize}}, 0,
		UINT64_MAX, commands);
	check(result == 0 && commands.size() == 1
		&& commands[0].ranges[0].length == 1, "cut at the disk's end");

	// 257 ranges: too many for one request
	std::vector<std::pair<uint64_t, uint64_t> > many;
	for (uint64_t i = 0; i < 257; i++)
		many.push_back({(kFirst + 2 * i) * kBlockSize, kBlockSize});
	check(trim(many, kFirst, kLast, commands) == 1, "257 ranges");
	many.pop_back();
	result = trim(many, kFirst, kLast, commands);
	check(result == 0 && commands.size() == 1
		&& commands[0].ranges.size() == 256, "256 ranges, one command");

	// a range longer than a DSM range can be (2^32 - 1 blocks) on a large
	// enough disk: split, and the next command takes the rest
	const uint64_t bigDisk = 3ull << 32;
	result = trim({{0, (1ull << 33) * kBlockSize}}, 0, UINT64_MAX, commands,
		bigDisk);
	uint64_t blocks = 0;
	for (const auto& command : commands) {
		for (const auto& range : command.ranges)
			blocks += range.length;
	}
	check(result == 0 && blocks == (1ull << 33)
		&& commands[0].ranges.size() == 3
		&& commands[0].ranges[0].length == UINT32_MAX
		&& commands[0].ranges[1].starting_lba == UINT32_MAX,
		"2^33 blocks in ranges of at most 2^32 - 1");

	if (sFailures == 0)
		printf("all passed\n");
	return sFailures != 0;
}
