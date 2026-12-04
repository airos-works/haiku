/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Host test of the ADT reader (apple_adt.cpp): a tree built here, cut short
 * and broken in ways a reader must survive; and, given a dump of a Mac's
 * own ADT (never committed: it is Apple's), what the external display
 * coprocessor needs from it.
 *
 *	adt_run.sh [<ADT dump>]
 */


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "apple_adt.h"


#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "check failed, line %d: %s\n", __LINE__, \
				#condition); \
			exit(1); \
		} \
	} while (false)


struct Builder {
	std::vector<uint8> data;

	void U32(uint32 value)
	{
		for (int i = 0; i < 4; i++)
			data.push_back(value >> (8 * i));
	}
	void Node(uint32 properties, uint32 children)
	{
		U32(properties);
		U32(children);
	}
	void Property(const char* name, const void* value, uint32 size)
	{
		char field[32] = {};
		strncpy(field, name, sizeof(field) - 1);
		data.insert(data.end(), field, field + 32);
		U32(size);
		const uint8* bytes = (const uint8*)value;
		data.insert(data.end(), bytes, bytes + size);
		while (data.size() % 4 != 0)
			data.push_back(0);
	}
	void Name(const char* name)
	{
		Property("name", name, strlen(name) + 1);
	}
};


static std::vector<uint8>
build_tree()
{
	Builder b;
	b.Node(1, 2);
	b.Name("device-tree");
		b.Node(1, 0);
		b.Name("cpus");
		b.Node(2, 2);
		b.Name("arm-io");
		uint32 reg[4] = { 0x71c00000, 2, 0x4000, 0 };
		b.Property("reg", reg, sizeof(reg));
			b.Node(1, 0);
			b.Name("dcp");
			b.Node(2, 1);
			b.Name("dcpext");
			b.Property("role", "DCPEXT", 7);
				b.Node(2, 0);
				b.Name("iop-dcpext-nub");
				uint32 segments[16] = {
					0x00220000, 8, 0, 0, 0x00220000, 8, 0x601000, 3,
					0xda73c000, 0xb, 0x601000, 0, 0, 0xf, 0x300000, 0 };
				b.Property("segment-ranges", segments, sizeof(segments));
	return b.data;
}


int
main(int argc, char** argv)
{
	std::vector<uint8> tree = build_tree();
	AppleADT adt(tree.data(), tree.size());
	CHECK(adt.IsValid());
	CHECK(adt.FindNode("/") == 0);
	CHECK(adt.FindNode("/arm-io/dcp") > 0);
	CHECK(adt.FindNode("/arm-io/dc") < 0);
	CHECK(adt.FindNode("/arm-io/dcpe") < 0);
	CHECK(adt.FindNode("/nothing") < 0);
	int32 nub = adt.FindNode("/arm-io/dcpext/iop-dcpext-nub");
	CHECK(nub > 0);
	adt_segment_range range;
	CHECK(adt.GetSegmentRange(nub, 0, &range));
	CHECK(range.physical_address == 0x800220000ULL && range.size == 0x601000
		&& range.flags == 3 && range.remap == 0x800220000ULL);
	CHECK(adt.GetSegmentRange(nub, 1, &range));
	CHECK(range.physical_address == 0xbda73c000ULL && range.remap
		== 0xf00000000ULL && range.size == 0x300000);
	CHECK(!adt.GetSegmentRange(nub, 2, &range));
	uint32 size;
	CHECK(strcmp((const char*)adt.GetProperty(adt.FindNode("/arm-io/dcpext"),
		"role", &size), "DCPEXT") == 0 && size == 7);
	uint64 value;
	CHECK(adt.GetUInt64(adt.FindNode("/arm-io"), "reg", &value)
		&& value == 0x271c00000ULL);

	// every shorter buffer is refused as a whole, never read past
	for (size_t length = 0; length < tree.size(); length++) {
		std::vector<uint8> cut(tree.begin(), tree.begin() + length);
		AppleADT broken(cut.data(), cut.size());
		CHECK(!broken.IsValid());
		CHECK(broken.FindNode("/arm-io/dcpext") < 0);
	}
	// absurd counts and sizes
	{
		std::vector<uint8> bad = tree;
		bad[4] = 0xff; bad[5] = 0xff;
		CHECK(!AppleADT(bad.data(), bad.size()).IsValid());
		bad = tree;
		bad[8 + 32] = 0xf0; bad[8 + 33] = 0xff; bad[8 + 34] = 0xff;
		CHECK(!AppleADT(bad.data(), bad.size()).IsValid());
	}
	printf("built tree: passed\n");

	if (argc > 1) {
		FILE* file = fopen(argv[1], "rb");
		CHECK(file != NULL);
		fseek(file, 0, SEEK_END);
		long length = ftell(file);
		fseek(file, 0, SEEK_SET);
		std::vector<uint8> dump(length);
		CHECK(fread(dump.data(), 1, length, file) == (size_t)length);
		fclose(file);
		AppleADT real(dump.data(), dump.size());
		CHECK(real.IsValid());
		int32 node = real.FindNode("/arm-io/dcpext/iop-dcpext-nub");
		CHECK(node > 0);
		for (uint32 i = 0; real.GetSegmentRange(node, i, &range); i++) {
			printf("dcpext segment %u: %#llx, remap %#llx, %#x bytes, flags "
				"%u\n", i, (unsigned long long)range.physical_address,
				(unsigned long long)range.remap, range.size, range.flags);
		}
		int32 dart = real.FindNode("/arm-io/dart-dcpext");
		CHECK(dart > 0);
		uint64 table;
		CHECK(real.GetUInt64(dart, "l2-tt-0", &table));
		printf("dart-dcpext table %#llx\n", (unsigned long long)table);
		printf("real ADT: passed\n");
	}
	return 0;
}
