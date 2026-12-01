/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The register layout follows m1n1 (src/sart.c; MIT) and OpenBSD
 * (aplsart(4); ISC).
 */


#include "apple_sart.h"

#include <KernelExport.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_soc.h"


extern void* gFDT;


#define TRACE_ALWAYS(x...)	dprintf("apple_nvme: sart: " x)

#define SART_ENTRIES			16
#define SART_SHIFT				12
	// addresses and sizes are counted in 4 KiB

// version 2 (M1): flags and size share a register
#define SART2_CONFIG(index)		(0x00 + 4 * (index))
#define  SART2_CONFIG_FLAGS_SHIFT	24
#define  SART2_CONFIG_SIZE_MASK	0x00ffffff
#define SART2_ADDRESS(index)	(0x40 + 4 * (index))

// version 3 (M1 Pro/Max and later)
#define SART3_CONFIG(index)		(0x00 + 4 * (index))
#define SART3_ADDRESS(index)	(0x40 + 4 * (index))
#define SART3_SIZE(index)		(0x80 + 4 * (index))
#define  SART3_SIZE_MAX			0x3fffffff

#define SART_FLAGS_ALLOW		0xff
	// probably a set of permissions; all of them is what everyone uses


AppleSART::AppleSART()
	:
	fArea(-1),
	fRegisters(NULL),
	fVersion(0),
	fProtected(0),
	fOwn(0)
{
}


AppleSART::~AppleSART()
{
	Clear();
	if (fArea >= 0)
		delete_area(fArea);
}


status_t
AppleSART::Init(int node)
{
	if (gFDT == NULL || node < 0)
		return B_BAD_VALUE;
	if (fdt_node_check_compatible(gFDT, node, "apple,t8103-sart") == 0)
		fVersion = 2;
	else if (fdt_node_check_compatible(gFDT, node, "apple,t6000-sart") == 0)
		fVersion = 3;
	else {
		TRACE_ALWAYS("unknown type of SART\n");
		return B_NOT_SUPPORTED;
	}

	phys_addr_t base;
	size_t size;
	if (!apple_fdt_node_reg(node, 0, &base, &size) || size < 0x100)
		return B_BAD_DATA;
	status_t status = apple_pmgr_power_on(node, "apple_nvme sart");
	if (status != B_OK)
		return status;

	void* address;
	fArea = map_physical_memory("apple sart", base, size, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fArea < 0)
		return fArea;
	fRegisters = (volatile uint32*)address;

	for (uint32 i = 0; i < SART_ENTRIES; i++) {
		uint32 flags;
		phys_addr_t entryAddress;
		size_t entrySize;
		_Get(i, flags, entryAddress, entrySize);
		if (flags != 0) {
			fProtected |= 1 << i;
			TRACE_ALWAYS("entry %" B_PRIu32 " in use: %#" B_PRIxPHYSADDR
				", %#" B_PRIxSIZE " bytes, flags %#" B_PRIx32 "\n", i,
				entryAddress, entrySize, flags);
		}
	}
	TRACE_ALWAYS("version %d at %#" B_PRIxPHYSADDR "\n", fVersion, base);
	return B_OK;
}


void
AppleSART::_Get(uint32 index, uint32& flags, phys_addr_t& address,
	size_t& size)
{
	if (fVersion == 2) {
		uint32 config = fRegisters[SART2_CONFIG(index) / 4];
		flags = config >> SART2_CONFIG_FLAGS_SHIFT;
		size = (size_t)(config & SART2_CONFIG_SIZE_MASK) << SART_SHIFT;
		address = (phys_addr_t)fRegisters[SART2_ADDRESS(index) / 4]
			<< SART_SHIFT;
	} else {
		flags = fRegisters[SART3_CONFIG(index) / 4];
		size = (size_t)fRegisters[SART3_SIZE(index) / 4] << SART_SHIFT;
		address = (phys_addr_t)fRegisters[SART3_ADDRESS(index) / 4]
			<< SART_SHIFT;
	}
}


bool
AppleSART::_Set(uint32 index, uint32 flags, phys_addr_t address, size_t size)
{
	if (((address | size) & ((1 << SART_SHIFT) - 1)) != 0)
		return false;
	address >>= SART_SHIFT;
	size >>= SART_SHIFT;
	if (address > 0xffffffffULL)
		return false;

	if (fVersion == 2) {
		if (size > SART2_CONFIG_SIZE_MASK)
			return false;
		fRegisters[SART2_ADDRESS(index) / 4] = address;
		fRegisters[SART2_CONFIG(index) / 4]
			= (flags << SART2_CONFIG_FLAGS_SHIFT) | size;
	} else {
		if (size > SART3_SIZE_MAX)
			return false;
		fRegisters[SART3_ADDRESS(index) / 4] = address;
		fRegisters[SART3_SIZE(index) / 4] = size;
		fRegisters[SART3_CONFIG(index) / 4] = flags;
	}
	return true;
}


status_t
AppleSART::Map(phys_addr_t address, size_t size, uint64* _deviceAddress)
{
	if (fRegisters == NULL)
		return B_NO_INIT;
	for (uint32 i = 0; i < SART_ENTRIES; i++) {
		if (((fProtected | fOwn) & (1 << i)) != 0)
			continue;
		uint32 flags;
		phys_addr_t entryAddress;
		size_t entrySize;
		_Get(i, flags, entryAddress, entrySize);
		if (flags != 0)
			continue;

		if (!_Set(i, SART_FLAGS_ALLOW, address, size))
			return B_BAD_VALUE;
		fOwn |= 1 << i;
		// the filter does not translate
		*_deviceAddress = address;
		return B_OK;
	}
	TRACE_ALWAYS("no free entry\n");
	return B_NO_MEMORY;
}


void
AppleSART::Unmap(phys_addr_t address, size_t size)
{
	if (fRegisters == NULL)
		return;
	for (uint32 i = 0; i < SART_ENTRIES; i++) {
		if ((fOwn & (1 << i)) == 0)
			continue;
		uint32 flags;
		phys_addr_t entryAddress;
		size_t entrySize;
		_Get(i, flags, entryAddress, entrySize);
		if (entryAddress != address || entrySize != size)
			continue;
		_Set(i, 0, 0, 0);
		fOwn &= ~(1 << i);
		return;
	}
	TRACE_ALWAYS("no entry for %#" B_PRIxPHYSADDR "\n", address);
}


void
AppleSART::Clear()
{
	if (fRegisters == NULL)
		return;
	for (uint32 i = 0; i < SART_ENTRIES; i++) {
		if ((fOwn & (1 << i)) != 0)
			_Set(i, 0, 0, 0);
	}
	fOwn = 0;
}
