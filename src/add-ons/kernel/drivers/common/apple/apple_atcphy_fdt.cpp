/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The kernel's side of the Type-C PHY (apple_atcphy.h): the PHY of a DWC3
	core found in the device tree, its register blocks mapped, its
	calibration lists read (m1n1 copies them from Apple's device tree into
	the PHY's node: "apple,tunable-*", three cells an entry).
*/


#include "apple_atcphy_fdt.h"

#include <new>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <KernelExport.h>

#include "apple_soc.h"

extern "C" {
#include <libfdt.h>
}


extern void* gFDT;


// the cell of a "phys" entry that says which of the PHY's functions
// (dt-bindings/phy/phy.h)
#define PHY_TYPE_USB3	4

static const char* const kBlockNames[ATCPHY_BLOCK_COUNT] = {
	"core", "axi2af", "usb2phy", "pipehandler", "lpdptx"
};


class KernelAtcPhyIO : public AtcPhyIO {
public:
	KernelAtcPhyIO(const char* name, bool trace)
		:
		fTrace(trace)
	{
		strlcpy(fName, name, sizeof(fName));
		for (int i = 0; i < ATCPHY_BLOCK_COUNT; i++) {
			fAreas[i] = -1;
			fBlocks[i] = NULL;
			fSizes[i] = 0;
		}
	}

	~KernelAtcPhyIO()
	{
		for (int i = 0; i < ATCPHY_BLOCK_COUNT; i++) {
			if (fAreas[i] >= 0)
				delete_area(fAreas[i]);
		}
	}

	status_t Map(int block, phys_addr_t base, size_t size)
	{
		void* address;
		fAreas[block] = map_physical_memory("apple atcphy", base, size,
			B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
			&address);
		if (fAreas[block] < 0)
			return fAreas[block];
		fBlocks[block] = (volatile uint8*)address;
		fSizes[block] = size;
		return B_OK;
	}

	uint32 Size(int block) const { return fSizes[block]; }

	uint32 Read(atcphy_block block, uint32 offset)
	{
		if (!_Valid(block, offset))
			return 0;
		return *(volatile uint32*)(fBlocks[block] + offset);
	}

	void Write(atcphy_block block, uint32 offset, uint32 value)
	{
		if (!_Valid(block, offset))
			return;
		if (fTrace) {
			dprintf("xhci: %s: atcphy %s %#" B_PRIx32 " = %#" B_PRIx32 "\n",
				fName, kBlockNames[block], offset, value);
		}
		*(volatile uint32*)(fBlocks[block] + offset) = value;
	}

	void Delay(uint32 microseconds)
	{
		spin(microseconds);
	}

	void Log(const char* format, ...)
	{
		char line[400];
		va_list args;
		va_start(args, format);
		vsnprintf(line, sizeof(line), format, args);
		va_end(args);
		dprintf("xhci: %s", line);
	}

private:
	bool _Valid(atcphy_block block, uint32 offset)
	{
		if (block < 0 || block >= ATCPHY_BLOCK_COUNT || fBlocks[block] == NULL
			|| (offset & 3) != 0 || offset + 4 > fSizes[block]) {
			dprintf("xhci: %s: atcphy: no register %#" B_PRIx32 " in block %d"
				"\n", fName, offset, block);
			return false;
		}
		return true;
	}

	char				fName[32];
	bool				fTrace;
	area_id				fAreas[ATCPHY_BLOCK_COUNT];
	volatile uint8*		fBlocks[ATCPHY_BLOCK_COUNT];
	uint32				fSizes[ATCPHY_BLOCK_COUNT];
};


struct apple_atcphy {
	KernelAtcPhyIO*			io;
	AppleAtcPhy*			phy;
	atcphy_tunable_entry*	entries[ATCPHY_TUNABLE_COUNT];
	atcphy_tunable			lists[ATCPHY_TUNABLE_COUNT];
};


/*!	The PHY node of the DWC3 core \a usbNode: the "phys" entry whose cell
	says USB 3. It has to be the node "resets" names too (the PHY is the
	core's reset controller).
*/
static int
find_phy(int usbNode)
{
	int length;
	const fdt32_t* phys = (const fdt32_t*)fdt_getprop(gFDT, usbNode, "phys",
		&length);
	const fdt32_t* resets = (const fdt32_t*)fdt_getprop(gFDT, usbNode,
		"resets", NULL);
	if (phys == NULL || resets == NULL)
		return -1;
	for (int i = 0; i + 2 <= length / 4; i += 2) {
		if (fdt32_to_cpu(phys[i + 1]) != PHY_TYPE_USB3)
			continue;
		uint32 phandle = fdt32_to_cpu(phys[i]);
		if (phandle != fdt32_to_cpu(resets[0]))
			return -1;
		return fdt_node_offset_by_phandle(gFDT, phandle);
	}
	return -1;
}


//!	The "reg" entry that "reg-names" calls \a name.
static bool
named_reg(int node, const char* name, phys_addr_t* _base, size_t* _size)
{
	int index = fdt_stringlist_search(gFDT, node, "reg-names", name);
	return index >= 0 && apple_fdt_node_reg(node, index, _base, _size);
}


apple_atcphy*
apple_atcphy_create(int usbNode, const char* name, bool trace)
{
	if (gFDT == NULL || usbNode < 0)
		return NULL;
	int node = find_phy(usbNode);
	if (node < 0) {
		dprintf("xhci: %s: no Type-C PHY in the device tree\n", name);
		return NULL;
	}
	const char* phyName = fdt_get_name(gFDT, node, NULL);
	if (fdt_node_check_compatible(gFDT, node, "apple,t8103-atcphy") != 0) {
		dprintf("xhci: %s: %s is not an M1's Type-C PHY: USB 2 only\n", name,
			phyName);
		return NULL;
	}

	apple_atcphy* atcphy = new(std::nothrow) apple_atcphy;
	if (atcphy == NULL)
		return NULL;
	memset(atcphy, 0, sizeof(*atcphy));
	atcphy->io = new(std::nothrow) KernelAtcPhyIO(name, trace);
	if (atcphy->io == NULL) {
		apple_atcphy_delete(atcphy);
		return NULL;
	}

	// the PHY's power domain is the core's, which is on: this changes
	// nothing, but says so if the tree ever disagrees
	status_t status = apple_pmgr_power_on(node, name);
	for (int i = 0; status == B_OK && i < ATCPHY_BLOCK_COUNT; i++) {
		phys_addr_t base;
		size_t size;
		if (!named_reg(node, kBlockNames[i], &base, &size)) {
			dprintf("xhci: %s: %s has no \"%s\" registers\n", name, phyName,
				kBlockNames[i]);
			status = B_BAD_DATA;
			break;
		}
		status = atcphy->io->Map(i, base, size);
	}
	if (status != B_OK) {
		dprintf("xhci: %s: %s not usable: %s\n", name, phyName,
			strerror(status));
		apple_atcphy_delete(atcphy);
		return NULL;
	}

	uint32 sizes[ATCPHY_BLOCK_COUNT];
	for (int i = 0; i < ATCPHY_BLOCK_COUNT; i++)
		sizes[i] = atcphy->io->Size(i);
	char counts[128] = "";
	for (int i = 0; i < ATCPHY_TUNABLE_COUNT; i++) {
		int length;
		const fdt32_t* cells = (const fdt32_t*)fdt_getprop(gFDT, node,
			atcphy_tunable_name(i), &length);
		if (cells != NULL && length > 0 && length % 12 == 0) {
			uint32 count = length / 12;
			atcphy->entries[i] = new(std::nothrow) atcphy_tunable_entry[count];
			if (atcphy->entries[i] != NULL) {
				for (uint32 j = 0; j < count; j++) {
					atcphy->entries[i][j].offset = fdt32_to_cpu(cells[3 * j]);
					atcphy->entries[i][j].mask = fdt32_to_cpu(cells[3 * j + 1]);
					atcphy->entries[i][j].value
						= fdt32_to_cpu(cells[3 * j + 2]);
				}
				atcphy->lists[i].entries = atcphy->entries[i];
				atcphy->lists[i].count = count;
			}
		}
		size_t used = strlen(counts);
		snprintf(counts + used, sizeof(counts) - used, "%s%" B_PRIu32,
			i == 0 ? "" : " ", atcphy->lists[i].count);
	}

	atcphy->phy = new(std::nothrow) AppleAtcPhy(*atcphy->io, name);
	if (atcphy->phy == NULL) {
		apple_atcphy_delete(atcphy);
		return NULL;
	}
	atcphy->phy->SetTunables(atcphy->lists, sizes);
	dprintf("xhci: %s: Type-C PHY %s, calibration lists (common-a axi2af "
		"common-b lane0-usb lane1-usb lane0-dp lane1-dp): %s%s\n", name,
		phyName, counts, atcphy->phy->HasTunables() ? "" : ": USB 2 only");
	return atcphy;
}


void
apple_atcphy_delete(apple_atcphy* atcphy)
{
	if (atcphy == NULL)
		return;
	delete atcphy->phy;
	delete atcphy->io;
	for (int i = 0; i < ATCPHY_TUNABLE_COUNT; i++)
		delete[] atcphy->entries[i];
	delete atcphy;
}


AppleAtcPhy*
apple_atcphy_get(apple_atcphy* atcphy)
{
	return atcphy != NULL ? atcphy->phy : NULL;
}
