/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Host test of apple_atcphy.cpp: the PHY's sequences against a register
	file that answers the waits, with the calibration lists of a real device
	tree. Prints every write, in the form test/atcphy_trace.py makes of a
	trace of Linux on the Mac, so that the two can be compared.

	atcphy_test lists <dtb> <phy address>
		the lists' sizes
	atcphy_test sequence <dtb> <phy address> normal|flipped [<seed file>]
		the writes of the bring-up as the USB controller does it
	atcphy_test rules <dtb> <phy address>
		what is refused, and what a lock that never comes does
*/


#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

#include "apple_atcphy.h"

extern "C" {
#include <libfdt.h>
}


static const char* const kBlockNames[ATCPHY_BLOCK_COUNT] = {
	"core", "axi2af", "usb2phy", "pipehandler", "lpdptx"
};
static const uint32 kBlockSizes[ATCPHY_BLOCK_COUNT] = {
	0x4c000, 0x4000, 0x4000, 0x4000, 0x8000
};


class FakeIO : public AtcPhyIO {
public:
	FakeIO() : print(false), lockNeverAcks(false), delays(0) {}

	uint32 Read(atcphy_block block, uint32 offset)
	{
		Check(block, offset);
		uint32 value = registers[Key(block, offset)];
		// the hardware's answers to the waits
		if (block == ATCPHY_CORE && offset == 0x20004)
			value = registers[Key(block, 0x20000)] & 3;
		if (block == ATCPHY_PIPEHANDLER && offset == 0x14)
			value = lockNeverAcks ? 0 : registers[Key(block, 0x10)] & 1;
		if (block == ATCPHY_CORE && offset == 0x9c)
			value = (value & ~(1u << 23)) | 1;
		return value;
	}

	void Write(atcphy_block block, uint32 offset, uint32 value)
	{
		Check(block, offset);
		registers[Key(block, offset)] = value;
		if (print)
			printf("W %s 0x%x 0x%x\n", kBlockNames[block], offset, value);
		writes.push_back(Key(block, offset));
	}

	void Delay(uint32 microseconds) { delays += microseconds; }

	void Log(const char* format, ...)
	{
		va_list args;
		va_start(args, format);
		char line[512];
		vsnprintf(line, sizeof(line), format, args);
		va_end(args);
		log += line;
		if (print)
			printf("# %s", line);
	}

	static uint64 Key(atcphy_block block, uint32 offset)
	{
		return ((uint64)block << 32) | offset;
	}

	void Check(atcphy_block block, uint32 offset)
	{
		if (block < 0 || block >= ATCPHY_BLOCK_COUNT || (offset & 3) != 0
			|| offset > kBlockSizes[block] - 4) {
			fprintf(stderr, "access outside a block: %d %#x\n", block,
				offset);
			exit(1);
		}
	}

	std::map<uint64, uint32>	registers;
	std::vector<uint64>			writes;
	std::string					log;
	bool						print;
	bool						lockNeverAcks;
	uint64						delays;
};


static void*
read_file(const char* path)
{
	FILE* file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		exit(2);
	}
	fseek(file, 0, SEEK_END);
	long size = ftell(file);
	fseek(file, 0, SEEK_SET);
	void* data = malloc(size);
	if (fread(data, 1, size, file) != (size_t)size)
		exit(2);
	fclose(file);
	return data;
}


static int
find_phy(const void* fdt, uint64 address)
{
	int node = -1;
	while ((node = fdt_node_offset_by_compatible(fdt, node,
			"apple,t8103-atcphy")) >= 0) {
		int length;
		const fdt32_t* reg = (const fdt32_t*)fdt_getprop(fdt, node, "reg",
			&length);
		if (reg != NULL && length >= 8
			&& (((uint64)fdt32_to_cpu(reg[0]) << 32)
				| fdt32_to_cpu(reg[1])) == address) {
			return node;
		}
	}
	fprintf(stderr, "no apple,t8103-atcphy at %#llx\n",
		(unsigned long long)address);
	exit(1);
}


//!	The lists as apple_atcphy_fdt.cpp reads them: three cells an entry.
static void
read_tunables(const void* fdt, int node, atcphy_tunable* lists)
{
	for (int i = 0; i < ATCPHY_TUNABLE_COUNT; i++) {
		int length;
		const fdt32_t* cells = (const fdt32_t*)fdt_getprop(fdt, node,
			atcphy_tunable_name(i), &length);
		lists[i].entries = NULL;
		lists[i].count = 0;
		if (cells == NULL || length <= 0 || length % 12 != 0)
			continue;
		uint32 count = length / 12;
		atcphy_tunable_entry* entries = new atcphy_tunable_entry[count];
		for (uint32 j = 0; j < count; j++) {
			entries[j].offset = fdt32_to_cpu(cells[3 * j]);
			entries[j].mask = fdt32_to_cpu(cells[3 * j + 1]);
			entries[j].value = fdt32_to_cpu(cells[3 * j + 2]);
		}
		lists[i].entries = entries;
		lists[i].count = count;
	}
}


static void
seed(FakeIO& io, const char* path)
{
	FILE* file = fopen(path, "r");
	if (file == NULL) {
		perror(path);
		exit(2);
	}
	char block[32];
	unsigned offset, value;
	while (fscanf(file, " S %31s %x %x", block, &offset, &value) == 3) {
		for (int i = 0; i < ATCPHY_BLOCK_COUNT; i++) {
			if (strcmp(block, kBlockNames[i]) == 0)
				io.registers[FakeIO::Key((atcphy_block)i, offset)] = value;
		}
	}
	fclose(file);
}


static void* sFDT;
static atcphy_tunable sLists[ATCPHY_TUNABLE_COUNT];


static void
free_all()
{
	for (int i = 0; i < ATCPHY_TUNABLE_COUNT; i++)
		delete[] sLists[i].entries;
	free(sFDT);
}


#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "check failed, line %d: %s\n", __LINE__, \
				#condition); \
			exit(1); \
		} \
	} while (false)


/*!	What the USB controller does for a new connection as a host: the core
	held in reset, the PHY set up, the USB 2 PHY told "host", the core out
	of reset (its own soft reset and set up come here, not part of this
	test), the PIPE interface to the PHY.
*/
static status_t
bring_up(AppleAtcPhy& phy, bool flipped)
{
	phy.ControllerReset(true);
	status_t status = phy.Configure(ATCPHY_MODE_USB3, flipped);
	if (status != B_OK)
		return status;
	phy.SetUSB2Host(true);
	phy.ControllerReset(false);
	return phy.SetPipe(true);
}


int
main(int argc, char** argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: %s lists|sequence|rules <dtb> <phy address>"
			" [normal|flipped [<seed>]]\n", argv[0]);
		return 2;
	}
	const char* command = argv[1];
	void* fdt = sFDT = read_file(argv[2]);
	atexit(free_all);
	if (fdt_check_header(fdt) != 0) {
		fprintf(stderr, "%s: not a device tree blob\n", argv[2]);
		return 2;
	}
	int node = find_phy(fdt, strtoull(argv[3], NULL, 0));
	atcphy_tunable* lists = sLists;
	read_tunables(fdt, node, lists);

	if (strcmp(command, "lists") == 0) {
		for (int i = 0; i < ATCPHY_TUNABLE_COUNT; i++)
			printf("%s %u\n", atcphy_tunable_name(i), lists[i].count);
		FakeIO io;
		AppleAtcPhy phy(io, "test");
		phy.SetTunables(lists, kBlockSizes);
		printf("usable %d\n", phy.HasTunables());
		return 0;
	}

	if (strcmp(command, "sequence") == 0) {
		bool flipped = argc > 4 && strcmp(argv[4], "flipped") == 0;
		FakeIO io;
		if (argc > 5)
			seed(io, argv[5]);
		AppleAtcPhy phy(io, "test");
		phy.SetTunables(lists, kBlockSizes);
		CHECK(phy.HasTunables());
		io.print = true;
		// what the reference's driver does when it starts, then a plug
		CHECK(phy.Reset() == B_OK);
		CHECK(bring_up(phy, flipped) == B_OK);
		CHECK(phy.PipeUp() && phy.Mode() == ATCPHY_MODE_USB3);
		return 0;
	}

	if (strcmp(command, "rules") == 0) {
		// both orientations end with the mux on the PHY, and only the USB
		// lane's list touches the USB lane
		for (int flipped = 0; flipped < 2; flipped++) {
			FakeIO io;
			AppleAtcPhy phy(io, "test");
			phy.SetTunables(lists, kBlockSizes);
			CHECK(phy.Reset() == B_OK);
			CHECK(bring_up(phy, flipped) == B_OK);
			CHECK(io.registers[FakeIO::Key(ATCPHY_PIPEHANDLER, 0xc)] == 0x8);
			CHECK((io.registers[FakeIO::Key(ATCPHY_CORE, 0x4c)] & 0x1f)
				== (flipped ? 0x11u : 0x10u));
			CHECK((io.registers[FakeIO::Key(ATCPHY_CORE, 0x48)] & 0xfff)
				== (flipped ? 0x252u : 0x489u));
			CHECK(((io.registers[FakeIO::Key(ATCPHY_CORE, 0x20008)] >> 2) & 1)
				== (uint32)flipped);
			CHECK((io.registers[FakeIO::Key(ATCPHY_CORE, 0x20000)] & 0x1f)
				== 0x1b);
			CHECK((io.registers[FakeIO::Key(ATCPHY_PIPEHANDLER, 0x1c)] & 0x11)
				== 0x1);
			CHECK((io.registers[FakeIO::Key(ATCPHY_USB2PHY, 0x8)] & 0x7000)
				== 0x7000);
			CHECK(io.log.empty());

			// no new mode while the PIPE interface is on the PHY
			CHECK(phy.Configure(ATCPHY_MODE_OFF, false) == B_BUSY);
			// down: the core's reset takes the mux back to the dummy PHY
			phy.ControllerReset(true);
			CHECK(!phy.PipeUp());
			CHECK(io.registers[FakeIO::Key(ATCPHY_PIPEHANDLER, 0xc)] == 0x22);
			CHECK(phy.Configure(ATCPHY_MODE_OFF, false) == B_OK);
			CHECK((io.registers[FakeIO::Key(ATCPHY_CORE, 0x20000)] & 0x1f)
				== 0x4);
			// and up again, the other way round
			CHECK(bring_up(phy, !flipped) == B_OK);
		}

		// DisplayPort alternate mode: USB 3 + DisplayPort (pin assignment D)
		// and DisplayPort on both lanes (C, E), both orientations; the
		// read-back finds what was written, the AUX channel goes back to
		// sleep with the PHY, and only a mode with USB 3 moves the mux
		for (int flipped = 0; flipped < 2; flipped++) {
			FakeIO io;
			AppleAtcPhy phy(io, "test");
			phy.SetTunables(lists, kBlockSizes);
			CHECK(phy.Reset() == B_OK);
			phy.ControllerReset(true);
			CHECK(phy.Configure(ATCPHY_MODE_USB3_DP, flipped) == B_OK);
			CHECK(phy.CheckDP() == B_OK);
			CHECK((io.registers[FakeIO::Key(ATCPHY_CORE, 0x4c)] & 0x1f)
				== (flipped ? 0x11u : 0x10u));
			CHECK((io.registers[FakeIO::Key(ATCPHY_LPDPTX, 0x4000)] & 0x17)
				== 0x3);
			phy.SetUSB2Host(true);
			phy.ControllerReset(false);
			CHECK(phy.SetPipe(true) == B_OK);
			phy.ControllerReset(true);
			CHECK(phy.Configure(ATCPHY_MODE_OFF, false) == B_OK);
			CHECK((io.registers[FakeIO::Key(ATCPHY_LPDPTX, 0x4000)] & 0x17)
				== 0x14);

			CHECK(phy.Configure(ATCPHY_MODE_DP, flipped) == B_OK);
			CHECK(phy.CheckDP() == B_OK);
			CHECK((io.registers[FakeIO::Key(ATCPHY_CORE, 0x4c)] & 0x1f)
				== 0x14);
			CHECK((io.registers[FakeIO::Key(ATCPHY_CORE, 0x48)] & 0xfff)
				== 0x492);
			CHECK(((io.registers[FakeIO::Key(ATCPHY_CORE, 0x4c)] >> 17) & 1)
				== (uint32)!flipped);
			phy.ControllerReset(false);
			CHECK(phy.SetPipe(true) == B_NOT_ALLOWED);
			phy.ControllerReset(true);
			CHECK(phy.Configure(ATCPHY_MODE_OFF, false) == B_OK);

			// plain USB 3 has no DisplayPort AUX channel: the check says so
			CHECK(bring_up(phy, flipped) == B_OK);
			CHECK(phy.CheckDP() == B_OK);
			CHECK((io.registers[FakeIO::Key(ATCPHY_LPDPTX, 0x4000)] & 0x3)
				== 0);
		}

		// the mux is not moved unless the PHY is in USB 3 mode
		{
			FakeIO io;
			AppleAtcPhy phy(io, "test");
			phy.SetTunables(lists, kBlockSizes);
			CHECK(phy.Reset() == B_OK);
			CHECK(phy.SetPipe(true) == B_NOT_ALLOWED);
			CHECK(io.registers[FakeIO::Key(ATCPHY_PIPEHANDLER, 0xc)] == 0x22);
		}

		// a lock that never comes: refused, the overrides taken away
		{
			FakeIO io;
			AppleAtcPhy phy(io, "test");
			phy.SetTunables(lists, kBlockSizes);
			io.lockNeverAcks = true;
			CHECK(phy.Reset() == B_OK);
			CHECK(bring_up(phy, true) == B_TIMED_OUT);
			CHECK(!phy.PipeUp());
			CHECK(io.registers[FakeIO::Key(ATCPHY_PIPEHANDLER, 0xc)] == 0x22);
			CHECK((io.registers[FakeIO::Key(ATCPHY_PIPEHANDLER, 0x0)] & 5)
				== 0);
			CHECK(io.log.find("lock of the PIPE interface") != std::string::npos);
		}

		// a list missing, or an entry outside its block: USB 2 only
		{
			atcphy_tunable broken[ATCPHY_TUNABLE_COUNT];
			memcpy(broken, lists, sizeof(sLists));
			broken[ATCPHY_TUNABLE_LANE1_DP].count = 0;
			FakeIO io;
			AppleAtcPhy phy(io, "test");
			phy.SetTunables(broken, kBlockSizes);
			CHECK(!phy.HasTunables());
			CHECK(phy.Configure(ATCPHY_MODE_USB3, false) == B_NOT_SUPPORTED);
			CHECK(io.writes.empty());

			atcphy_tunable_entry bad = { 0x4000, 1, 1 };
			memcpy(broken, lists, sizeof(sLists));
			broken[ATCPHY_TUNABLE_AXI2AF].entries = &bad;
			broken[ATCPHY_TUNABLE_AXI2AF].count = 1;
			phy.SetTunables(broken, kBlockSizes);
			CHECK(!phy.HasTunables());
			bad.offset = 0x3ffc;
			phy.SetTunables(broken, kBlockSizes);
			CHECK(phy.HasTunables());
			bad.offset = 0x3ffe;
			phy.SetTunables(broken, kBlockSizes);
			CHECK(!phy.HasTunables());
		}
		printf("rules passed\n");
		return 0;
	}

	fprintf(stderr, "unknown command %s\n", command);
	return 2;
}
