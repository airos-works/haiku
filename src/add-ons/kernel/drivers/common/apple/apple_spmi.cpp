/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The controller's registers and the framing of a command follow m1n1
 * (src/spmi.c; MIT); what the cells mean follows OpenBSD's aplpmu(4) and
 * aplsmc(4) (ISC) and the device tree bindings.
 */


#include "apple_spmi.h"

#include <string.h>

#include <KernelExport.h>

#include <lock.h>
#include <util/AutoLock.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_soc.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_spmi: " x)

extern void* gFDT;


// the controller of the M1 generation: three registers
#define SPMI_STATUS				(0x00 / 4)
#define SPMI_COMMAND			(0x04 / 4)
#define SPMI_REPLY				(0x08 / 4)

#define SPMI_STATUS_RX_EMPTY	(1u << 24)
#define SPMI_STATUS_TX_EMPTY	(1u << 8)

// a command: the register address in bits 16 to 31, "active", the device's
// address on the bus in 8 to 14, the opcode in 0 to 7; data follows in words
#define SPMI_COMMAND_ACTIVE		(1u << 15)
// a reply repeats address and opcode; bits 16 to 31 have one bit per byte
// that arrived with good parity, bit 15 is the device's acknowledgement
#define SPMI_REPLY_ACK			(1u << 15)

#define SPMI_OPCODE_EXT_WRITEL	0x30
#define SPMI_OPCODE_EXT_READL	0x38

#define SPMI_MAX_LONG			8
#define SPMI_TIMEOUT			20000


static mutex sLock = MUTEX_INITIALIZER("apple spmi");
static int sControllerNode = -1;
static area_id sArea = -1;
static volatile uint32* sRegisters;


static status_t
spmi_map(int controller)
{
	if (sControllerNode == controller && sRegisters != NULL)
		return B_OK;
	if (sArea >= 0) {
		delete_area(sArea);
		sArea = -1;
		sRegisters = NULL;
	}

	phys_addr_t base;
	size_t size;
	if (!apple_fdt_node_reg(controller, 0, &base, &size) || size < 0x0c)
		return B_BAD_DATA;
	status_t status = apple_pmgr_power_on(controller, "apple_spmi");
	if (status != B_OK)
		return status;

	// the block is small and starts inside a page
	phys_addr_t pageBase = base & ~(phys_addr_t)(B_PAGE_SIZE - 1);
	size_t mapSize = (base + size - pageBase + B_PAGE_SIZE - 1)
		& ~(size_t)(B_PAGE_SIZE - 1);
	void* mapped;
	sArea = map_physical_memory("apple spmi", pageBase, mapSize,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (sArea < 0)
		return sArea;
	sRegisters = (volatile uint32*)((addr_t)mapped + (base - pageBase));
	sControllerNode = controller;
	return B_OK;
}


/*!	One command: \a opcode to the device \a address with the register
	address \a extra, \a writeLength bytes out or \a readLength bytes back.
*/
static status_t
spmi_command(uint8 address, uint8 opcode, uint16 extra, const uint8* out,
	size_t writeLength, uint8* in, size_t readLength)
{
	if ((sRegisters[SPMI_STATUS] & SPMI_STATUS_TX_EMPTY) == 0) {
		TRACE_ALWAYS("commands are waiting that nobody sent\n");
		return B_BUSY;
	}
	// whatever an earlier command left behind
	for (int i = 0; i < 64
			&& (sRegisters[SPMI_STATUS] & SPMI_STATUS_RX_EMPTY) == 0; i++) {
		(void)sRegisters[SPMI_REPLY];
	}

	sRegisters[SPMI_COMMAND] = (uint32)extra << 16 | SPMI_COMMAND_ACTIVE
		| (uint32)address << 8 | opcode;
	for (size_t i = 0; i < writeLength;) {
		uint32 word = 0;
		for (int shift = 0; shift < 32 && i < writeLength; shift += 8)
			word |= (uint32)out[i++] << shift;
		sRegisters[SPMI_COMMAND] = word;
	}

	bigtime_t deadline = system_time() + SPMI_TIMEOUT;
	while ((sRegisters[SPMI_STATUS] & SPMI_STATUS_RX_EMPTY) != 0) {
		if (system_time() > deadline) {
			TRACE_ALWAYS("no reply to opcode %#x, register %#x\n", opcode,
				extra);
			return B_TIMED_OUT;
		}
		spin(10);
	}
	uint32 reply = sRegisters[SPMI_REPLY];
	if ((reply & 0xff) != opcode || ((reply >> 8) & 0x7f) != address) {
		TRACE_ALWAYS("reply %#" B_PRIx32 " is not for opcode %#x\n", reply,
			opcode);
		return B_IO_ERROR;
	}

	for (size_t i = 0; i < readLength;) {
		if ((sRegisters[SPMI_STATUS] & SPMI_STATUS_RX_EMPTY) != 0) {
			TRACE_ALWAYS("the reply to opcode %#x is short\n", opcode);
			return B_IO_ERROR;
		}
		uint32 word = sRegisters[SPMI_REPLY];
		for (int shift = 0; shift < 32 && i < readLength; shift += 8)
			in[i++] = word >> shift;
	}

	if (readLength > 0) {
		// every byte with good parity
		if ((reply >> 16) != (1u << readLength) - 1)
			return B_IO_ERROR;
	} else if ((reply & SPMI_REPLY_ACK) == 0)
		return B_IO_ERROR;
	return B_OK;
}


struct nvmem_cell {
	int		controller;
	uint8	device;
	uint16	offset;
	uint32	size;
	uint32	bitOffset;
	uint32	bitCount;
		// 0: whole bytes
};


static status_t
nvmem_find_cell(int consumer, const char* name, nvmem_cell& cell)
{
	if (gFDT == NULL || consumer < 0)
		return B_NAME_NOT_FOUND;
	// the cell's place in the list of names
	int length;
	const char* names = (const char*)fdt_getprop(gFDT, consumer,
		"nvmem-cell-names", &length);
	int index = -1;
	for (int i = 0, position = 0; names != NULL && position < length; i++) {
		size_t nameLength = strnlen(names + position, length - position);
		if (nameLength == strlen(name)
			&& memcmp(names + position, name, nameLength) == 0) {
			index = i;
			break;
		}
		position += nameLength + 1;
	}
	const fdt32_t* cells = (const fdt32_t*)fdt_getprop(gFDT, consumer,
		"nvmem-cells", &length);
	if (index < 0 || cells == NULL || length < (index + 1) * 4)
		return B_NAME_NOT_FOUND;

	int node = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(cells[index]));
	if (node < 0)
		return B_BAD_DATA;
	const fdt32_t* reg = (const fdt32_t*)fdt_getprop(gFDT, node, "reg",
		&length);
	if (reg == NULL || length < 8)
		return B_BAD_DATA;
	cell.offset = fdt32_to_cpu(reg[0]);
	cell.size = fdt32_to_cpu(reg[1]);
	cell.bitOffset = 0;
	cell.bitCount = 0;
	const fdt32_t* bits = (const fdt32_t*)fdt_getprop(gFDT, node, "bits",
		&length);
	if (bits != NULL && length >= 8) {
		cell.bitOffset = fdt32_to_cpu(bits[0]);
		cell.bitCount = fdt32_to_cpu(bits[1]);
		if (cell.size != 1 || cell.bitCount == 0
			|| cell.bitOffset + cell.bitCount > 8) {
			return B_BAD_DATA;
		}
	}

	// the cell is in a layout node of the PMU, which is on the SPMI bus
	int device = fdt_parent_offset(gFDT, node);
	if (device >= 0 && fdt_node_check_compatible(gFDT, device,
			"fixed-layout") == 0) {
		device = fdt_parent_offset(gFDT, device);
	}
	if (device < 0
		|| (fdt_node_check_compatible(gFDT, device, "apple,spmi-nvmem") != 0
			&& fdt_node_check_compatible(gFDT, device,
				"apple,spmi-pmu-nvmem") != 0)) {
		return B_NOT_SUPPORTED;
	}
	reg = (const fdt32_t*)fdt_getprop(gFDT, device, "reg", &length);
	cell.controller = fdt_parent_offset(gFDT, device);
	if (reg == NULL || length < 4 || cell.controller < 0
		|| fdt_node_check_compatible(gFDT, cell.controller, "apple,spmi")
			!= 0) {
		return B_NOT_SUPPORTED;
	}
	cell.device = fdt32_to_cpu(reg[0]) & 0xf;
	if (cell.size == 0 || cell.size > SPMI_MAX_LONG)
		return B_NOT_SUPPORTED;
	return B_OK;
}


status_t
apple_nvmem_read(int consumer, const char* name, uint8* data, size_t length)
{
	nvmem_cell cell;
	status_t status = nvmem_find_cell(consumer, name, cell);
	if (status != B_OK)
		return status;
	if (length != cell.size)
		return B_BAD_VALUE;

	MutexLocker locker(sLock);
	status = spmi_map(cell.controller);
	if (status != B_OK)
		return status;
	status = spmi_command(cell.device,
		SPMI_OPCODE_EXT_READL | (cell.size - 1), cell.offset, NULL, 0, data,
		cell.size);
	if (status == B_OK && cell.bitCount != 0)
		data[0] = (data[0] >> cell.bitOffset) & ((1u << cell.bitCount) - 1);
	return status;
}


status_t
apple_nvmem_write(int consumer, const char* name, const uint8* data,
	size_t length)
{
	nvmem_cell cell;
	status_t status = nvmem_find_cell(consumer, name, cell);
	if (status != B_OK)
		return status;
	if (length != cell.size)
		return B_BAD_VALUE;

	MutexLocker locker(sLock);
	status = spmi_map(cell.controller);
	if (status != B_OK)
		return status;

	uint8 buffer[SPMI_MAX_LONG];
	memcpy(buffer, data, cell.size);
	if (cell.bitCount != 0) {
		// the other bits of the byte are somebody else's
		uint8 current;
		status = spmi_command(cell.device, SPMI_OPCODE_EXT_READL,
			cell.offset, NULL, 0, &current, 1);
		if (status != B_OK)
			return status;
		uint8 mask = ((1u << cell.bitCount) - 1) << cell.bitOffset;
		buffer[0] = (current & ~mask) | ((data[0] << cell.bitOffset) & mask);
		if (buffer[0] == current)
			return B_OK;
	}
	return spmi_command(cell.device,
		SPMI_OPCODE_EXT_WRITEL | (cell.size - 1), cell.offset, buffer,
		cell.size, NULL, 0);
}
