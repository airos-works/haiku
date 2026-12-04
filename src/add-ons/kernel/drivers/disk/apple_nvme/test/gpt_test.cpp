/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Host test of apple_nvme's partition policy (gpt_policy.h): which blocks
	of a Mac's SSD it lets air/OS write when its settings say nothing. With
	the lab Mac's real table (an sgdisk backup: 4096-byte blocks, eleven
	partitions of macOS, Fedora and the recovery system, saved before the
	air/OS partition was made) and tables made from it.

	usage: gpt_test <sgdisk backup of a disk with 4096-byte blocks>
*/


#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <map>
#include <vector>

#include "gpt_policy.h"


static int sFailures;


static void
check(bool condition, const char* what)
{
	if (!condition) {
		printf("FAILED: %s\n", what);
		sFailures++;
	}
}


static const uint32_t kBlockSize = 4096;
static const uint32_t kBlockSize_ = kBlockSize;

static void
put32(uint8_t* p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = v >> (8 * i);
}


static void
put64(uint8_t* p, uint64_t v)
{
	put32(p, (uint32_t)v);
	put32(p + 4, (uint32_t)(v >> 32));
}


struct Disk {
	std::vector<uint8_t>	header;		// block 1
	std::vector<uint8_t>	entries;
	uint64_t				blocks;
	std::map<uint64_t, std::vector<uint8_t> > starts;
		// the first block of partitions that have something in it
	int						reads = 0;
};


static size_t
read_start(void* cookie, uint64_t first, const uint8_t** _data)
{
	Disk* disk = (Disk*)cookie;
	disk->reads++;
	static std::vector<uint8_t> zeros(kBlockSize_, 0);
	auto found = disk->starts.find(first);
	*_data = found != disk->starts.end() ? found->second.data() : zeros.data();
	return kBlockSize_;
}


/*!	A BFS superblock as bfs writes it (little endian), 512 bytes into the
	block; \a spoil changes one of its magic numbers.
*/
static std::vector<uint8_t>
bfs_start(int spoil = 0)
{
	std::vector<uint8_t> block(kBlockSize_, 0);
	uint8_t* super = block.data() + 512;
	memcpy(super, "airOS", 5);
	put32(super + 32, spoil == 1 ? 0x42465332 : 0x42465331);
	put32(super + 36, 0x42494745);
	put32(super + 40, spoil == 4 ? 3000 : 4096);
	put32(super + 44, 12);
	put32(super + 68, spoil == 2 ? 0 : 0xdd121031);
	put32(super + 112, spoil == 3 ? 0x15b6830f : 0x15b6830e);
	return block;
}


static void
reseal(Disk& disk)
{
	put32(disk.header.data() + 88, apple_nvme_gpt_crc32(disk.entries.data(),
		disk.entries.size()));
	put32(disk.header.data() + 16, 0);
	uint32_t size = apple_nvme_gpt_le32(disk.header.data() + 12);
	put32(disk.header.data() + 16, apple_nvme_gpt_crc32(disk.header.data(),
		size));
}


static void
set_type(uint8_t* entry, const char* guid)
{
	// "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx", stored mixed endian
	unsigned a, b, c, d[8];
	sscanf(guid, "%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &a, &b, &c, &d[0],
		&d[1], &d[2], &d[3], &d[4], &d[5], &d[6], &d[7]);
	put32(entry, a);
	entry[4] = b; entry[5] = b >> 8;
	entry[6] = c; entry[7] = c >> 8;
	for (int i = 0; i < 8; i++)
		entry[8 + i] = d[i];
	// a unique partition GUID of some sort
	for (int i = 16; i < 32; i++)
		entry[i] = 0x5a ^ i;
}


static void
set_name(uint8_t* entry, const char* name)
{
	memset(entry + 56, 0, 72);
	for (size_t i = 0; name[i] != 0 && i < 36; i++)
		entry[56 + i * 2] = name[i];
}


static uint8_t*
add_entry(Disk& disk, uint32_t index, const char* type, uint64_t first,
	uint64_t last, const char* name)
{
	uint8_t* entry = disk.entries.data() + (index - 1) * 128;
	memset(entry, 0, 128);
	set_type(entry, type);
	put64(entry + 32, first);
	put64(entry + 40, last);
	set_name(entry, name);
	reseal(disk);
	return entry;
}


static const char*
evaluate(const Disk& disk, apple_nvme_write_range* ranges, uint32_t& count)
{
	Disk& reader = const_cast<Disk&>(disk);
	count = 0;
	apple_nvme_gpt_header header;
	const char* why = apple_nvme_gpt_parse_header(disk.header.data(),
		kBlockSize, disk.blocks, header);
	if (why != NULL)
		return why;
	return apple_nvme_gpt_writable(header, disk.entries.data(),
		disk.entries.size(), ranges, APPLE_NVME_GPT_MAX_RANGES, &count,
		&read_start, &reader);
}


static const char* const kBFS = "42465331-3ba3-10f1-802a-4861696b7521";
static const char* const kLinux = "0fc63daf-8483-4772-8e79-3d69d8477de4";
static const char* const kAPFS = "7c3457ef-0000-11aa-aa11-00306543ecac";
static const char* const kESP = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";
static const char* const kAppleBoot = "69646961-6700-11aa-aa11-00306543ecac";
static const char* const kRecovery = "52637672-7900-11aa-aa11-00306543ecac";

// the lab's air/OS partition: the free gap between Fedora's partitions
static const uint64_t kFirst = 89056006, kLast = 98784773;


static void
expect(const Disk& disk, const char* what, int ranges, uint64_t first = 0,
	uint64_t last = 0)
{
	apple_nvme_write_range found[APPLE_NVME_GPT_MAX_RANGES];
	uint32_t count;
	const char* why = evaluate(disk, found, count);
	char line[256];
	if (ranges < 0) {
		snprintf(line, sizeof(line), "%s: refused (%s)", what,
			why != NULL ? why : "accepted!");
		printf("%s\n", line);
		check(why != NULL && count == 0, line);
		return;
	}
	snprintf(line, sizeof(line), "%s: %s, %u writable", what,
		why != NULL ? why : "table believed", count);
	printf("%s", line);
	for (uint32_t i = 0; i < count; i++) {
		printf(" [#%u %llu..%llu]", found[i].index,
			(unsigned long long)found[i].first,
			(unsigned long long)found[i].last);
	}
	printf("\n");
	check(why == NULL && (int)count == ranges, line);
	if (ranges == 1 && count == 1)
		check(found[0].first == first && found[0].last == last, line);
}


int
main(int argc, char** argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s <sgdisk backup>\n", argv[0]);
		return 2;
	}
	FILE* file = fopen(argv[1], "rb");
	if (file == NULL) {
		perror(argv[1]);
		return 2;
	}
	std::vector<uint8_t> backup(3 * 512 + 128 * 128);
	if (fread(backup.data(), 1, backup.size(), file) != backup.size()) {
		fprintf(stderr, "%s: not an sgdisk backup of 128 entries\n", argv[1]);
		return 2;
	}
	fclose(file);

	Disk lab;
	lab.header.assign(kBlockSize, 0);
	memcpy(lab.header.data(), backup.data() + 512, 512);
	lab.entries.assign(backup.begin() + 3 * 512, backup.end());
	// the backup header's block is the disk's last
	lab.blocks = apple_nvme_gpt_le64(lab.header.data() + 32) + 1;
	check(lab.blocks == 122138133, "the lab disk has 122138133 blocks");

	// as found: macOS, the ESPs, Fedora, the recovery system; nothing ours
	expect(lab, "lab table as found", 0);

	// the lab's air/OS partition, made with sgdisk (type 8300)
	Disk disk = lab;
	add_entry(disk, 12, kLinux, kFirst, kLast, "airOS");
	expect(disk, "Linux type named airOS", 1, kFirst, kLast);

	disk = lab;
	add_entry(disk, 12, kBFS, kFirst, kLast, "");
	expect(disk, "BFS type, no name (macOS' diskutil)", 1, kFirst, kLast);

	disk = lab;
	add_entry(disk, 12, kBFS, kFirst, kLast, "Haiku");
	expect(disk, "BFS type named otherwise", 1, kFirst, kLast);

	disk = lab;
	add_entry(disk, 12, kLinux, kFirst, kLast, "airos");
	expect(disk, "Linux type named airos (case)", 0);
	disk = lab;
	add_entry(disk, 12, kLinux, kFirst, kLast, "airOS2");
	expect(disk, "Linux type named airOS2", 0);
	disk = lab;
	add_entry(disk, 12, kLinux, kFirst, kLast, "airO");
	expect(disk, "Linux type named airO", 0);

	// the name is not enough for Apple's own partitions or an ESP
	const char* foreign[] = { kAPFS, kESP, kAppleBoot, kRecovery };
	for (const char* type : foreign) {
		disk = lab;
		add_entry(disk, 12, type, kFirst, kLast, "airOS");
		char what[96];
		snprintf(what, sizeof(what), "%s named airOS", type);
		expect(disk, what, 0);
	}
	// renaming macOS' container does not make it ours
	disk = lab;
	set_name(disk.entries.data() + 1 * 128, "airOS");
	reseal(disk);
	expect(disk, "macOS' container renamed airOS", 0);

	// What macOS' diskutil makes (Asahi's installer: "%Linux% %noformat%"):
	// a Linux partition without a name, into which the image was copied
	disk = lab;
	add_entry(disk, 12, kLinux, kFirst, kLast, "");
	expect(disk, "unnamed Linux partition, empty", 0);
	disk.starts[kFirst] = bfs_start();
	expect(disk, "unnamed Linux partition holding BFS", 1, kFirst, kLast);
	for (int spoil = 1; spoil <= 4; spoil++) {
		disk.starts[kFirst] = bfs_start(spoil);
		char what[96];
		snprintf(what, sizeof(what), "unnamed partition, BFS superblock "
			"spoilt (%d)", spoil);
		expect(disk, what, 0);
	}
	// BFS in Apple's partitions or an ESP does not make them ours
	for (const char* type : { kAPFS, kESP, kRecovery }) {
		disk = lab;
		add_entry(disk, 12, type, kFirst, kLast, "");
		disk.starts[kFirst] = bfs_start();
		char what[96];
		snprintf(what, sizeof(what), "%s holding BFS", type);
		expect(disk, what, 0);
	}
	// neither in macOS' own container (entry 2)
	disk = lab;
	disk.starts[128006] = bfs_start();
	expect(disk, "macOS' container holding BFS", 0);
	// Fedora's partitions are looked at (and are no BFS)
	disk = lab;
	disk.reads = 0;
	expect(disk, "lab table, starts looked at", 0);
	check(disk.reads == 3, "the three Fedora partitions looked at, nothing "
		"of Apple's");

	// two air/OS partitions: both
	disk = lab;
	add_entry(disk, 12, kBFS, kFirst, kFirst + 999, "");
	add_entry(disk, 13, kLinux, kFirst + 1000, kLast, "airOS");
	expect(disk, "two air/OS partitions", 2);

	// tables not to believe
	disk = lab;
	add_entry(disk, 12, kBFS, kFirst, kLast, "");
	disk.entries[5 * 128 + 40] ^= 1;
	expect(disk, "entries changed behind the checksum", -1);

	disk = lab;
	add_entry(disk, 12, kBFS, kFirst, kLast, "");
	disk.header[40] ^= 1;
	expect(disk, "header changed behind the checksum", -1);

	disk = lab;
	add_entry(disk, 12, kBFS, kFirst - 10, kLast, "");
	expect(disk, "air/OS overlapping Fedora", -1);

	disk = lab;
	add_entry(disk, 12, kBFS, 98784774, 120827397, "");
	expect(disk, "air/OS on top of a Fedora partition", -1);

	disk = lab;
	add_entry(disk, 12, kBFS, kFirst, 122138130, "");
	expect(disk, "air/OS past the usable blocks", -1);

	disk = lab;
	add_entry(disk, 12, kBFS, 2, kLast, "");
	expect(disk, "air/OS over the table itself", -1);

	disk = lab;
	add_entry(disk, 12, kBFS, kLast, kFirst, "");
	expect(disk, "air/OS ending before it starts", -1);

	disk = lab;
	memcpy(disk.header.data(), "EFI PARU", 8);
	reseal(disk);
	expect(disk, "no signature", -1);

	disk = lab;
	put64(disk.header.data() + 24, 2);
	reseal(disk);
	expect(disk, "header not in block 1 (a backup header)", -1);

	disk = lab;
	put32(disk.header.data() + 84, 96);
	reseal(disk);
	expect(disk, "odd entry size", -1);

	disk = lab;
	put64(disk.header.data() + 72, lab.blocks - 2);
	reseal(disk);
	expect(disk, "entries past the end of the disk", -1);

	disk = lab;
	put64(disk.header.data() + 48, lab.blocks);
	reseal(disk);
	expect(disk, "usable blocks past the end of the disk", -1);

	disk = lab;
	put32(disk.header.data() + 12, 600);
	reseal(disk);
	expect(disk, "header larger than 512 bytes", -1);

	disk = lab;
	disk.entries.resize(1000);
	expect(disk, "entries not all read", -1);

	// a table too many partitions of ours for the driver
	disk = lab;
	for (uint32_t i = 0; i <= APPLE_NVME_GPT_MAX_RANGES; i++)
		add_entry(disk, 12 + i, kBFS, kFirst + i * 1000,
			kFirst + i * 1000 + 999, "");
	expect(disk, "more air/OS partitions than kept", -1);

	// every byte of the header changed once: never a crash, never believed
	// unless the checksum still holds (which it cannot)
	int refused = 0;
	for (int i = 0; i < 92; i++) {
		if (i >= 16 && i < 20)
			continue;
		disk = lab;
		add_entry(disk, 12, kBFS, kFirst, kLast, "");
		disk.header[i] ^= 0x41;
		apple_nvme_write_range found[APPLE_NVME_GPT_MAX_RANGES];
		uint32_t count;
		if (evaluate(disk, found, count) != NULL)
			refused++;
	}
	check(refused == 88, "every changed header byte refused");

	printf(sFailures == 0 ? "all passed\n" : "%d FAILED\n", sFailures);
	return sFailures == 0 ? 0 : 1;
}
