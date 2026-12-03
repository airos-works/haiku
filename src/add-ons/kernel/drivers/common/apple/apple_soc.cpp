/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Register layouts follow m1n1 (src/pmgr.c, src/dart.c), U-Boot
 * (drivers/power/domain/apple-pmgr.c, drivers/iommu/apple_dart.c) and
 * OpenBSD (aplpmgr(4), apldart(4), aplpinctrl(4)).
 */


#include "apple_soc.h"

#include <stdio.h>
#include <string.h>

#include <KernelExport.h>
#include <bus/PCIDma.h>
#include <module.h>

#include "apple_pci_fdt.h"
#include "apple_smc.h"

extern "C" {
#include <libfdt.h>
}


extern void* gFDT;


// power state register of a PMGR domain
#define PMGR_PS_TARGET_MASK		0x0000000f
#define PMGR_PS_ACTUAL_MASK		0x000000f0
#define PMGR_PS_ACTUAL_SHIFT	4
#define PMGR_PS_ACTIVE			0xf
// set by the hardware when the domain lost its clock or power; written back
// as ones they would be cleared, so they are masked out of every write
#define PMGR_PS_WAS_PWRGATED	0x00000100
#define PMGR_PS_WAS_CLKGATED	0x00000200
#define PMGR_PS_FLAGS			(PMGR_PS_WAS_PWRGATED | PMGR_PS_WAS_CLKGATED)
#define PMGR_PS_DEV_DISABLE		0x00000400
#define PMGR_PS_DOMAIN_RESET	0x00001000
	// the domain's own reset, which "apple,force-reset" asks for at power off
#define PMGR_PS_AUTO_ENABLE		0x10000000
#define PMGR_PS_PWRGATE			0x0
#define PMGR_PS_RESET			0x80000000
#define PMGR_PS_TIMEOUT			50000	// us; a domain takes far less
#define PMGR_MAX_DEPTH			8

// DART (the IOMMU), "t8020" type: M1 family
#define DART_PARAMS2			0x0004
#define  DART_PARAMS2_BYPASS_SUPPORT (1 << 0)
#define DART_T8020_TCR(stream)	(0x0100 + 4 * (stream))
#define  DART_T8020_TCR_BYPASS_DART	(1 << 8)
#define  DART_T8020_TCR_BYPASS_DAPF	(1 << 12)
#define DART_T8020_STREAMS		16
#define DART_REGISTER_SIZE		0x4000

// pin controller: one register per pin
#define GPIO_PIN_DATA			(1 << 0)
#define GPIO_PIN_MODE_MASK		(7 << 1)
#define GPIO_PIN_MODE_OUTPUT	(1 << 1)
#define GPIO_PIN_FUNC_MASK		(3 << 5)
#define GPIO_PIN_FUNC_SHIFT		5
#define GPIO_PIN_MODE_IRQ_HIGH	(2 << 1)
#define GPIO_PIN_MODE_IRQ_LOW	(3 << 1)
#define GPIO_PIN_MODE_IRQ_RISING	(4 << 1)
#define GPIO_PIN_MODE_IRQ_FALLING	(5 << 1)
#define GPIO_PIN_MODE_IRQ_ANY	(6 << 1)
#define GPIO_PIN_MODE_IRQ_OFF	(7 << 1)
#define GPIO_PIN_INPUT_ENABLE	(1 << 9)
#define GPIO_PIN_GROUP_MASK		(7 << 16)
// interrupt status of a group's pins, a bit each, cleared by writing it
#define GPIO_IRQ_STATUS(group, pin)	(0x800 + (group) * 64 + ((pin) >> 5) * 4)
#define GPIO_INTERRUPT_MAPPED	0x1000


bool
apple_soc_present()
{
	return gFDT != NULL
		&& fdt_node_check_compatible(gFDT, 0, "apple,arm-platform") == 0;
}


static uint64
read_cells(const fdt32_t* cells, int count)
{
	uint64 value = 0;
	for (int i = 0; i < count; i++)
		value = (value << 32) | fdt32_to_cpu(cells[i]);
	return value;
}


static int
cell_count(int node, const char* property, int defaultCount)
{
	int length;
	const fdt32_t* cells = (const fdt32_t*)fdt_getprop(gFDT, node, property,
		&length);
	if (cells == NULL || length != 4)
		return defaultCount;
	return fdt32_to_cpu(*cells);
}


bool
apple_fdt_node_reg(int node, int index, phys_addr_t* _base, size_t* _size)
{
	if (gFDT == NULL || node < 0 || index < 0)
		return false;
	// only the cell counts of the parent matter: its "ranges" are the
	// identity
	int parent = fdt_parent_offset(gFDT, node);
	if (parent < 0)
		return false;
	int addressCells = cell_count(parent, "#address-cells", 2);
	int sizeCells = cell_count(parent, "#size-cells", 1);
	int length;
	const fdt32_t* reg = (const fdt32_t*)fdt_getprop(gFDT, node, "reg",
		&length);
	if (reg == NULL || addressCells < 1 || addressCells > 2 || sizeCells < 1
		|| sizeCells > 2
		|| length < (index + 1) * (addressCells + sizeCells) * 4) {
		return false;
	}
	reg += index * (addressCells + sizeCells);
	*_base = read_cells(reg, addressCells);
	*_size = read_cells(reg + addressCells, sizeCells);
	return true;
}


//!	The first "reg" entry of \a node.
static bool
node_reg(int node, phys_addr_t* _base, size_t* _size)
{
	return apple_fdt_node_reg(node, 0, _base, _size);
}


int
apple_fdt_node_at(const char* compatible, phys_addr_t base)
{
	if (gFDT == NULL)
		return -1;
	int node = -1;
	while ((node = fdt_node_offset_by_compatible(gFDT, node, compatible))
			>= 0) {
		phys_addr_t nodeBase;
		size_t size;
		if (node_reg(node, &nodeBase, &size) && nodeBase == base)
			return node;
	}
	return -1;
}


//	#pragma mark - power manager


/*!	Maps the power state register of the domain \a domain: an offset into
	the PMGR block the domain's node sits in.
*/
static area_id
pmgr_map_domain(int domain, volatile uint32** _state, phys_addr_t* _address)
{
	int pmgr = fdt_parent_offset(gFDT, domain);
	phys_addr_t pmgrBase;
	size_t pmgrSize;
	int length;
	const fdt32_t* reg = (const fdt32_t*)fdt_getprop(gFDT, domain, "reg",
		&length);
	if (pmgr < 0 || !node_reg(pmgr, &pmgrBase, &pmgrSize) || reg == NULL
		|| length < 8 || fdt32_to_cpu(reg[0]) + 4 > pmgrSize) {
		return B_BAD_DATA;
	}
	phys_addr_t address = pmgrBase + fdt32_to_cpu(reg[0]);

	void* mapped;
	area_id area = map_physical_memory("apple pmgr power state",
		address & ~(phys_addr_t)(B_PAGE_SIZE - 1), B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (area < 0)
		return area;
	*_state = (volatile uint32*)((addr_t)mapped
		+ (address & (B_PAGE_SIZE - 1)));
	*_address = address;
	return area;
}


static status_t
pmgr_domain_on(int domain, int depth)
{
	if (depth > PMGR_MAX_DEPTH
		|| fdt_node_check_compatible(gFDT, domain, "apple,pmgr-pwrstate")
			!= 0) {
		return B_BAD_DATA;
	}
	const char* label = (const char*)fdt_getprop(gFDT, domain, "label", NULL);
	if (label == NULL)
		label = fdt_get_name(gFDT, domain, NULL);

	// what this domain depends on comes first
	int length;
	const fdt32_t* parents = (const fdt32_t*)fdt_getprop(gFDT, domain,
		"power-domains", &length);
	for (int i = 0; parents != NULL && i < length / 4; i++) {
		int parent = fdt_node_offset_by_phandle(gFDT,
			fdt32_to_cpu(parents[i]));
		if (parent < 0)
			return B_BAD_DATA;
		status_t status = pmgr_domain_on(parent, depth + 1);
		if (status != B_OK)
			return status;
	}

	volatile uint32* state;
	phys_addr_t address;
	area_id area = pmgr_map_domain(domain, &state, &address);
	if (area < 0)
		return area;

	status_t status = B_OK;
	uint32 before = *state;
	if (((before & PMGR_PS_ACTUAL_MASK) >> PMGR_PS_ACTUAL_SHIFT)
			!= PMGR_PS_ACTIVE
		|| (before & PMGR_PS_TARGET_MASK) != PMGR_PS_ACTIVE) {
		*state = (before & ~(PMGR_PS_FLAGS | PMGR_PS_TARGET_MASK))
			| PMGR_PS_ACTIVE;
		bigtime_t deadline = system_time() + PMGR_PS_TIMEOUT;
		while (((*state & PMGR_PS_ACTUAL_MASK) >> PMGR_PS_ACTUAL_SHIFT)
				!= PMGR_PS_ACTIVE) {
			if (system_time() > deadline) {
				status = B_TIMED_OUT;
				break;
			}
			spin(10);
		}
		dprintf("apple pmgr: power domain %s at %#" B_PRIxPHYSADDR ": %#"
			B_PRIx32 " -> %#" B_PRIx32 "%s\n", label, address, before, *state,
			status == B_OK ? "" : " (did not come up)");
	} else if ((before & (PMGR_PS_RESET | PMGR_PS_DEV_DISABLE)) != 0) {
		// on, but someone left the device behind it in reset: say so, the
		// device's driver decides
		dprintf("apple pmgr: power domain %s at %#" B_PRIxPHYSADDR " is on "
			"with its device held in reset or disabled (%#" B_PRIx32 ")\n",
			label, address, before);
	}

	delete_area(area);
	return status;
}


status_t
apple_pmgr_power_on(int node, const char* name)
{
	if (gFDT == NULL || node < 0)
		return B_BAD_VALUE;
	int length;
	const fdt32_t* domains = (const fdt32_t*)fdt_getprop(gFDT, node,
		"power-domains", &length);
	if (domains == NULL)
		return B_OK;

	// "#power-domain-cells" is 0 for these domains: a list of phandles
	for (int i = 0; i < length / 4; i++) {
		int domain = fdt_node_offset_by_phandle(gFDT,
			fdt32_to_cpu(domains[i]));
		status_t status = domain < 0 ? B_BAD_DATA : pmgr_domain_on(domain, 0);
		if (status != B_OK) {
			dprintf("apple pmgr: %s: power domain %d of %d: %s\n", name, i,
				length / 4, strerror(status));
			return status;
		}
	}
	return B_OK;
}


status_t
apple_pmgr_power_on_index(int node, int index, const char* name)
{
	if (gFDT == NULL || node < 0 || index < 0)
		return B_BAD_VALUE;
	int length;
	const fdt32_t* domains = (const fdt32_t*)fdt_getprop(gFDT, node,
		"power-domains", &length);
	if (domains == NULL || index >= length / 4)
		return B_ENTRY_NOT_FOUND;

	int domain = fdt_node_offset_by_phandle(gFDT,
		fdt32_to_cpu(domains[index]));
	status_t status = domain < 0 ? B_BAD_DATA : pmgr_domain_on(domain, 0);
	if (status != B_OK) {
		dprintf("apple pmgr: %s: power domain %d of %d: %s\n", name, index,
			length / 4, strerror(status));
	}
	return status;
}


int32
apple_pmgr_list_on(char* buffer, size_t size)
{
	if (gFDT == NULL || buffer == NULL || size == 0)
		return -1;
	buffer[0] = '\0';
	size_t used = 0;

	// each power manager block mapped once
	struct block {
		int			node;
		area_id		area;
		uint8*		base;
		size_t		size;
	};
	block blocks[8];
	int32 blockCount = 0;
	int32 count = 0;

	int domain = -1;
	while ((domain = fdt_node_offset_by_compatible(gFDT, domain,
			"apple,pmgr-pwrstate")) >= 0) {
		if (fdt_getprop(gFDT, domain, "apple,always-on", NULL) != NULL)
			continue;
		int pmgr = fdt_parent_offset(gFDT, domain);
		int length;
		const fdt32_t* reg = (const fdt32_t*)fdt_getprop(gFDT, domain, "reg",
			&length);
		if (pmgr < 0 || reg == NULL || length < 8)
			continue;

		block* found = NULL;
		for (int32 i = 0; i < blockCount; i++) {
			if (blocks[i].node == pmgr)
				found = &blocks[i];
		}
		if (found == NULL) {
			phys_addr_t base;
			size_t blockSize;
			if (blockCount == B_COUNT_OF(blocks)
				|| !node_reg(pmgr, &base, &blockSize)) {
				continue;
			}
			void* mapped;
			area_id area = map_physical_memory("apple pmgr list", base,
				(blockSize + B_PAGE_SIZE - 1) / B_PAGE_SIZE * B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
				B_KERNEL_READ_AREA, &mapped);
			if (area < 0)
				continue;
			found = &blocks[blockCount++];
			found->node = pmgr;
			found->area = area;
			found->base = (uint8*)mapped;
			found->size = blockSize;
		}
		uint32 offset = fdt32_to_cpu(reg[0]);
		if (offset + 4 > found->size)
			continue;
		uint32 state = *(volatile uint32*)(found->base + offset);
		if (((state & PMGR_PS_ACTUAL_MASK) >> PMGR_PS_ACTUAL_SHIFT)
				!= PMGR_PS_ACTIVE) {
			continue;
		}
		count++;
		const char* label = (const char*)fdt_getprop(gFDT, domain, "label",
			NULL);
		if (label == NULL)
			label = fdt_get_name(gFDT, domain, NULL);
		int written = snprintf(buffer + used, size - used, "%s%s",
			used != 0 ? " " : "", label);
		if (written > 0)
			used = min_c(used + written, size - 1);
	}

	for (int32 i = 0; i < blockCount; i++)
		delete_area(blocks[i].area);
	return count;
}


int
apple_pmgr_find_domain(const char* label)
{
	if (gFDT == NULL || label == NULL)
		return -1;
	int domain = -1;
	while ((domain = fdt_node_offset_by_compatible(gFDT, domain,
			"apple,pmgr-pwrstate")) >= 0) {
		const char* name = (const char*)fdt_getprop(gFDT, domain, "label",
			NULL);
		if (name != NULL && strcmp(name, label) == 0)
			return domain;
	}
	return -1;
}


bool
apple_pmgr_domain_is_on(int domain)
{
	volatile uint32* state;
	phys_addr_t address;
	area_id area = pmgr_map_domain(domain, &state, &address);
	if (area < 0)
		return false;
	bool on = ((*state & PMGR_PS_ACTUAL_MASK) >> PMGR_PS_ACTUAL_SHIFT)
		== PMGR_PS_ACTIVE;
	delete_area(area);
	return on;
}


status_t
apple_pmgr_domain_on(int domain, const char* name)
{
	status_t status = pmgr_domain_on(domain, 0);
	if (status != B_OK)
		dprintf("apple pmgr: %s: on again: %s\n", name, strerror(status));
	return status;
}


static status_t
pmgr_domain_off(int domain, const char* name, bool checkDependents)
{
	if (gFDT == NULL || domain < 0 || fdt_node_check_compatible(gFDT, domain,
			"apple,pmgr-pwrstate") != 0) {
		return B_BAD_DATA;
	}

	// a domain that depends on this one and is on keeps it on
	int length;
	const fdt32_t* phandle = checkDependents ? (const fdt32_t*)fdt_getprop(
		gFDT, domain, "phandle", &length) : NULL;
	int child = -1;
	while (phandle != NULL && (child = fdt_node_offset_by_compatible(gFDT,
			child, "apple,pmgr-pwrstate")) >= 0) {
		const fdt32_t* parents = (const fdt32_t*)fdt_getprop(gFDT, child,
			"power-domains", &length);
		for (int i = 0; parents != NULL && i < length / 4; i++) {
			if (parents[i] == *phandle && apple_pmgr_domain_is_on(child))
				return B_BUSY;
		}
	}

	volatile uint32* state;
	phys_addr_t address;
	area_id area = pmgr_map_domain(domain, &state, &address);
	if (area < 0)
		return area;

	// After Linux' pmgr-pwrstate.c ("GPL-2.0-only OR MIT", used under MIT):
	// such a domain gets its device disabled and its reset asserted, and
	// both have to be seen set, before it is gated.
	uint32 before = *state;
	uint32 extra = 0;
	if (fdt_getprop(gFDT, domain, "apple,force-disable", NULL) != NULL)
		extra |= PMGR_PS_DEV_DISABLE;
	if (fdt_getprop(gFDT, domain, "apple,force-reset", NULL) != NULL)
		extra |= PMGR_PS_DOMAIN_RESET;
	status_t status = B_OK;
	if (extra != 0) {
		*state = (before & ~(PMGR_PS_FLAGS | PMGR_PS_AUTO_ENABLE)) | extra;
		bigtime_t deadline = system_time() + PMGR_PS_TIMEOUT;
		while ((*state & extra) != extra) {
			if (system_time() > deadline) {
				status = B_TIMED_OUT;
				break;
			}
			spin(10);
		}
	}
	*state = (*state & ~(PMGR_PS_FLAGS | PMGR_PS_AUTO_ENABLE
		| PMGR_PS_DEV_DISABLE | PMGR_PS_DOMAIN_RESET | PMGR_PS_TARGET_MASK))
		| PMGR_PS_PWRGATE;
	bigtime_t deadline = system_time() + PMGR_PS_TIMEOUT;
	while (((*state & PMGR_PS_ACTUAL_MASK) >> PMGR_PS_ACTUAL_SHIFT)
			!= PMGR_PS_PWRGATE) {
		if (system_time() > deadline) {
			status = B_TIMED_OUT;
			break;
		}
		spin(10);
	}
	if (status != B_OK) {
		dprintf("apple pmgr: %s: power domain at %#" B_PRIxPHYSADDR
			" did not go off: %#" B_PRIx32 " -> %#" B_PRIx32 "\n", name,
			address, before, *state);
	}
	delete_area(area);
	return status;
}


status_t
apple_pmgr_domain_off(int domain, const char* name)
{
	return pmgr_domain_off(domain, name, true);
}


status_t
apple_pmgr_power_off_index(int node, int index, const char* name)
{
	if (gFDT == NULL || node < 0 || index < 0)
		return B_BAD_VALUE;
	int length;
	const fdt32_t* domains = (const fdt32_t*)fdt_getprop(gFDT, node,
		"power-domains", &length);
	if (domains == NULL || index >= length / 4)
		return B_ENTRY_NOT_FOUND;
	int domain = fdt_node_offset_by_phandle(gFDT,
		fdt32_to_cpu(domains[index]));
	return pmgr_domain_off(domain, name, false);
}


status_t
apple_pmgr_reset(int node, const char* name)
{
	if (gFDT == NULL || node < 0)
		return B_BAD_VALUE;
	int length;
	const fdt32_t* resets = (const fdt32_t*)fdt_getprop(gFDT, node, "resets",
		&length);
	if (resets == NULL)
		return B_ENTRY_NOT_FOUND;

	// "#reset-cells" is 0 for these domains: a list of phandles
	for (int i = 0; i < length / 4; i++) {
		int domain = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(resets[i]));
		if (domain < 0 || fdt_node_check_compatible(gFDT, domain,
				"apple,pmgr-pwrstate") != 0) {
			return B_BAD_DATA;
		}
		volatile uint32* state;
		phys_addr_t address;
		area_id area = pmgr_map_domain(domain, &state, &address);
		if (area < 0)
			return area;

		uint32 before = *state;
		if (((before & PMGR_PS_ACTUAL_MASK) >> PMGR_PS_ACTUAL_SHIFT)
				!= PMGR_PS_ACTIVE) {
			dprintf("apple pmgr: %s: domain at %#" B_PRIxPHYSADDR " is off (%#"
				B_PRIx32 "), not reset\n", name, address, before);
			delete_area(area);
			return B_NOT_ALLOWED;
		}
		*state = (*state & ~PMGR_PS_FLAGS) | PMGR_PS_DEV_DISABLE;
		*state = (*state & ~PMGR_PS_FLAGS) | PMGR_PS_RESET;
		spin(10);
		*state = *state & ~(PMGR_PS_FLAGS | PMGR_PS_RESET);
		*state = *state & ~(PMGR_PS_FLAGS | PMGR_PS_DEV_DISABLE);
		dprintf("apple pmgr: %s: reset of the domain at %#" B_PRIxPHYSADDR
			": %#" B_PRIx32 " -> %#" B_PRIx32 "\n", name, address, before,
			*state);
		delete_area(area);
	}
	return B_OK;
}


//	#pragma mark - DART


status_t
apple_dart_bypass(int node, const char* name)
{
	if (gFDT == NULL || node < 0)
		return B_BAD_VALUE;
	int length;
	const fdt32_t* iommus = (const fdt32_t*)fdt_getprop(gFDT, node, "iommus",
		&length);
	if (iommus == NULL)
		return B_OK;

	// "#iommu-cells" is 1 for a DART: pairs of phandle and stream
	if (length % 8 != 0)
		return B_BAD_DATA;
	for (int i = 0; i < length / 4; i += 2) {
		int dart = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(iommus[i]));
		uint32 stream = fdt32_to_cpu(iommus[i + 1]);
		phys_addr_t base;
		size_t size;
		if (dart < 0 || stream >= DART_T8020_STREAMS
			|| !node_reg(dart, &base, &size) || size < DART_REGISTER_SIZE) {
			return B_BAD_DATA;
		}
		if (fdt_node_check_compatible(gFDT, dart, "apple,t8103-dart") != 0) {
			dprintf("apple dart: %s: DART at %#" B_PRIxPHYSADDR " is of an "
				"unsupported type\n", name, base);
			return B_NOT_SUPPORTED;
		}

		// the DART has a power domain of its own
		status_t status = apple_pmgr_power_on(dart, name);
		if (status != B_OK)
			return status;

		void* mapped;
		area_id area = map_physical_memory("apple dart", base,
			DART_REGISTER_SIZE, B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &mapped);
		if (area < 0)
			return area;
		volatile uint32* registers = (volatile uint32*)mapped;

		if ((registers[DART_PARAMS2 / 4] & DART_PARAMS2_BYPASS_SUPPORT) == 0) {
			dprintf("apple dart: %s: DART at %#" B_PRIxPHYSADDR " cannot "
				"bypass\n", name, base);
			status = B_NOT_SUPPORTED;
		} else {
			uint32 before = registers[DART_T8020_TCR(stream) / 4];
			registers[DART_T8020_TCR(stream) / 4]
				= DART_T8020_TCR_BYPASS_DART | DART_T8020_TCR_BYPASS_DAPF;
			dprintf("apple dart: %s: DART at %#" B_PRIxPHYSADDR " stream %"
				B_PRIu32 ": bypass (TCR %#" B_PRIx32 " -> %#" B_PRIx32 ")\n",
				name, base, stream, before,
				registers[DART_T8020_TCR(stream) / 4]);
		}
		delete_area(area);
		if (status != B_OK)
			return status;
	}
	return B_OK;
}


//	#pragma mark - pins


/*!	Maps the register of pin \a pin of the pin controller \a controller,
	which is switched on first.
*/
static area_id
pinctrl_map_pin(int controller, uint32 pin, volatile uint32** _register)
{
	phys_addr_t base;
	size_t size;
	if (fdt_node_check_compatible(gFDT, controller, "apple,pinctrl") != 0)
		return B_NOT_SUPPORTED;
	if (!node_reg(controller, &base, &size) || (pin + 1) * 4 > size)
		return B_BAD_DATA;
	int length;
	const fdt32_t* pins = (const fdt32_t*)fdt_getprop(gFDT, controller,
		"apple,npins", &length);
	if (pins != NULL && length == 4 && pin >= fdt32_to_cpu(*pins))
		return B_BAD_DATA;

	status_t status = apple_pmgr_power_on(controller, "pinctrl");
	if (status != B_OK)
		return status;

	phys_addr_t address = base + pin * 4;
	void* mapped;
	area_id area = map_physical_memory("apple pinctrl pin",
		address & ~(phys_addr_t)(B_PAGE_SIZE - 1), B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (area < 0)
		return area;
	*_register = (volatile uint32*)((addr_t)mapped
		+ (address & (B_PAGE_SIZE - 1)));
	return area;
}


status_t
apple_gpio_output(const void* _spec, bool asserted)
{
	const fdt32_t* spec = (const fdt32_t*)_spec;
	if (gFDT == NULL || spec == NULL)
		return B_BAD_VALUE;
	int controller = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(spec[0]));
	if (controller < 0)
		return B_BAD_DATA;
	uint32 pin = fdt32_to_cpu(spec[1]);
	bool high = asserted != ((fdt32_to_cpu(spec[2]) & 1) != 0);

	if (fdt_node_check_compatible(gFDT, controller, "apple,smc-gpio") == 0) {
		// a pin of the system management controller: its module has it
		apple_smc_module_info* smc;
		status_t status = get_module(APPLE_SMC_MODULE_NAME,
			(module_info**)&smc);
		if (status != B_OK)
			return B_NOT_SUPPORTED;
		status = smc->set_gpio(pin, high);
		put_module(APPLE_SMC_MODULE_NAME);
		return status;
	}

	volatile uint32* pinRegister;
	area_id area = pinctrl_map_pin(controller, pin, &pinRegister);
	if (area < 0)
		return area;

	// the level first, so that the pin does not start with the wrong one
	uint32 value = *pinRegister;
	value = high ? value | GPIO_PIN_DATA : value & ~GPIO_PIN_DATA;
	*pinRegister = value;
	value &= ~(GPIO_PIN_FUNC_MASK | GPIO_PIN_MODE_MASK);
	*pinRegister = value | GPIO_PIN_MODE_OUTPUT;

	delete_area(area);
	return B_OK;
}


//	#pragma mark - pin interrupts


status_t
apple_gpio_interrupt_init(int node, int index,
	apple_gpio_interrupt* _interrupt, const char* name)
{
	if (gFDT == NULL || node < 0 || index < 0 || _interrupt == NULL)
		return B_BAD_VALUE;

	// the controller: the "interrupt-parent" of the node, or of the first
	// node above it that names one
	int controller = -1;
	for (int from = node; from >= 0; from = fdt_parent_offset(gFDT, from)) {
		int length;
		const fdt32_t* parent = (const fdt32_t*)fdt_getprop(gFDT, from,
			"interrupt-parent", &length);
		if (parent != NULL && length == 4) {
			controller = fdt_node_offset_by_phandle(gFDT,
				fdt32_to_cpu(*parent));
			break;
		}
	}
	if (controller < 0)
		return B_BAD_DATA;
	if (fdt_node_check_compatible(gFDT, controller, "apple,pinctrl") != 0)
		return B_NOT_SUPPORTED;
	if (cell_count(controller, "#interrupt-cells", 0) != 2)
		return B_BAD_DATA;

	int length;
	const fdt32_t* cells = (const fdt32_t*)fdt_getprop(gFDT, node,
		"interrupts", &length);
	if (cells == NULL || length < (index + 1) * 8)
		return B_BAD_DATA;
	uint32 pin = fdt32_to_cpu(cells[index * 2]);
	uint32 trigger = fdt32_to_cpu(cells[index * 2 + 1]);
	uint32 mode;
	switch (trigger) {
		case 1:
			mode = GPIO_PIN_MODE_IRQ_RISING;
			break;
		case 2:
			mode = GPIO_PIN_MODE_IRQ_FALLING;
			break;
		case 3:
			mode = GPIO_PIN_MODE_IRQ_ANY;
			break;
		case 4:
			mode = GPIO_PIN_MODE_IRQ_HIGH;
			break;
		case 8:
			mode = GPIO_PIN_MODE_IRQ_LOW;
			break;
		default:
			return B_BAD_DATA;
	}

	phys_addr_t base;
	size_t size;
	if (!node_reg(controller, &base, &size) || size < GPIO_INTERRUPT_MAPPED
		|| pin >= 256) {
		return B_BAD_DATA;
	}
	const fdt32_t* pins = (const fdt32_t*)fdt_getprop(gFDT, controller,
		"apple,npins", &length);
	if (pins != NULL && length == 4 && pin >= fdt32_to_cpu(*pins))
		return B_BAD_DATA;

	// The controller's own interrupts go to the SoC's interrupt controller,
	// three or four cells each: the kind (0: a device interrupt), the
	// input, the trigger. The first is group 0's; input n is vector 32 + n.
	int interruptCells = 0;
	{
		const fdt32_t* parent = (const fdt32_t*)fdt_getprop(gFDT, controller,
			"interrupt-parent", &length);
		int aic = parent != NULL && length == 4
			? fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(*parent)) : -1;
		if (aic >= 0)
			interruptCells = cell_count(aic, "#interrupt-cells", 0);
	}
	cells = (const fdt32_t*)fdt_getprop(gFDT, controller, "interrupts",
		&length);
	if (cells == NULL || interruptCells < 3 || interruptCells > 4
		|| length < interruptCells * 4 || fdt32_to_cpu(cells[0]) != 0) {
		return B_BAD_DATA;
	}
	int32 vector = 32 + fdt32_to_cpu(cells[1]);

	status_t status = apple_pmgr_power_on(controller, "pinctrl");
	if (status != B_OK)
		return status;

	void* mapped;
	area_id area = map_physical_memory("apple pinctrl interrupt", base,
		GPIO_INTERRUPT_MAPPED, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &mapped);
	if (area < 0)
		return area;

	_interrupt->area = area;
	_interrupt->registers = (volatile uint32*)mapped;
	_interrupt->pin = pin;
	_interrupt->mode = mode;
	_interrupt->vector = vector;

	// a plain input (function 0) in group 0, its interrupt off for now
	uint32 before = _interrupt->registers[pin];
	uint32 value = before & ~(GPIO_PIN_DATA | GPIO_PIN_FUNC_MASK
		| GPIO_PIN_MODE_MASK | GPIO_PIN_GROUP_MASK);
	value |= GPIO_PIN_MODE_IRQ_OFF | GPIO_PIN_INPUT_ENABLE;
	_interrupt->registers[pin] = value;
	apple_gpio_interrupt_acknowledge(_interrupt);

	dprintf("apple pinctrl: %s: interrupt of pin %" B_PRIu32 " (trigger %"
		B_PRIu32 ") in group 0, vector %" B_PRId32 "; pin register %#"
		B_PRIx32 " -> %#" B_PRIx32 "\n", name, pin, trigger, vector, before,
		_interrupt->registers[pin]);
	return B_OK;
}


void
apple_gpio_interrupt_uninit(apple_gpio_interrupt* interrupt)
{
	if (interrupt->area < 0)
		return;
	apple_gpio_interrupt_disable(interrupt);
	delete_area(interrupt->area);
	interrupt->area = -1;
	interrupt->registers = NULL;
}


void
apple_gpio_interrupt_enable(apple_gpio_interrupt* interrupt)
{
	uint32 value = interrupt->registers[interrupt->pin];
	interrupt->registers[interrupt->pin] = (value & ~GPIO_PIN_MODE_MASK)
		| interrupt->mode;
}


void
apple_gpio_interrupt_disable(apple_gpio_interrupt* interrupt)
{
	uint32 value = interrupt->registers[interrupt->pin];
	interrupt->registers[interrupt->pin] = (value & ~GPIO_PIN_MODE_MASK)
		| GPIO_PIN_MODE_IRQ_OFF;
}


bool
apple_gpio_interrupt_pending(apple_gpio_interrupt* interrupt)
{
	return (interrupt->registers[GPIO_IRQ_STATUS(0, interrupt->pin) / 4]
		& (1u << (interrupt->pin & 31))) != 0;
}


void
apple_gpio_interrupt_acknowledge(apple_gpio_interrupt* interrupt)
{
	interrupt->registers[GPIO_IRQ_STATUS(0, interrupt->pin) / 4]
		= 1u << (interrupt->pin & 31);
}


bool
apple_gpio_interrupt_level(apple_gpio_interrupt* interrupt)
{
	return (interrupt->registers[interrupt->pin] & GPIO_PIN_DATA) != 0;
}


status_t
apple_pinctrl_select(int node, const char* name)
{
	if (gFDT == NULL || node < 0)
		return B_BAD_VALUE;
	int length;
	const fdt32_t* states = (const fdt32_t*)fdt_getprop(gFDT, node,
		"pinctrl-0", &length);
	if (states == NULL)
		return B_OK;

	for (int i = 0; i < length / 4; i++) {
		int state = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(states[i]));
		int controller = state < 0 ? -1 : fdt_parent_offset(gFDT, state);
		int muxLength;
		const fdt32_t* pinmux = state < 0 ? NULL
			: (const fdt32_t*)fdt_getprop(gFDT, state, "pinmux", &muxLength);
		if (controller < 0 || pinmux == NULL) {
			dprintf("apple pinctrl: %s: state %d has no pins\n", name, i);
			return B_BAD_DATA;
		}
		for (int j = 0; j < muxLength / 4; j++) {
			// a cell is the function in the upper and the pin in the lower
			// half
			uint32 pin = fdt32_to_cpu(pinmux[j]) & 0xffff;
			uint32 function = fdt32_to_cpu(pinmux[j]) >> 16;
			volatile uint32* pinRegister;
			area_id area = pinctrl_map_pin(controller, pin, &pinRegister);
			if (area < 0) {
				dprintf("apple pinctrl: %s: pin %" B_PRIu32 ": %s\n", name,
					pin, strerror(area));
				return area;
			}
			uint32 before = *pinRegister;
			uint32 value = (before & ~GPIO_PIN_FUNC_MASK)
				| ((function << GPIO_PIN_FUNC_SHIFT) & GPIO_PIN_FUNC_MASK);
			if (value != before)
				*pinRegister = value;
			dprintf("apple pinctrl: %s: pin %" B_PRIu32 " function %" B_PRIu32
				" (%#" B_PRIx32 " -> %#" B_PRIx32 ")\n", name, pin, function,
				before, *pinRegister);
			delete_area(area);
		}
	}
	return B_OK;
}


//	#pragma mark - PCI


static int
pci_node_below(int parent, uint32 address, int depth)
{
	if (depth > 4)
		return -1;
	int child;
	fdt_for_each_subnode(child, gFDT, parent) {
		int length;
		const fdt32_t* reg = (const fdt32_t*)fdt_getprop(gFDT, child, "reg",
			&length);
		if (reg == NULL || length < 20)
			continue;
		if (fdt32_to_cpu(reg[0]) == address)
			return child;
		int found = pci_node_below(child, address, depth + 1);
		if (found >= 0)
			return found;
	}
	return -1;
}


int
apple_fdt_pci_node(uint8 bus, uint8 device, uint8 function)
{
	if (gFDT == NULL)
		return -1;
	uint32 address = (uint32)bus << 16 | (uint32)device << 11
		| (uint32)function << 8;
	int bridge = -1;
	while ((bridge = fdt_node_offset_by_compatible(gFDT, bridge,
			"apple,pcie")) >= 0) {
		int found = pci_node_below(bridge, address, 0);
		if (found >= 0)
			return found;
	}
	return -1;
}


int
apple_pci_fdt_getprop(uint8 bus, uint8 device, uint8 function,
	const char* name, void* buffer, int size)
{
	if (!apple_soc_present() || name == NULL || size < 0)
		return -1;

	// The device tree has the bus number of the hardware, the PCI module a
	// virtual one.
	pci_dma_module_info* pci;
	if (get_module(B_PCI_DMA_MODULE_NAME, (module_info**)&pci) != B_OK)
		return -1;
	uint8 domain;
	uint8 hardwareBus;
	status_t status = pci->get_address(bus, device, function, &domain,
		&hardwareBus);
	put_module(B_PCI_DMA_MODULE_NAME);
	if (status != B_OK)
		return -1;

	int node = apple_fdt_pci_node(hardwareBus, device, function);
	int length;
	const void* property = node < 0 ? NULL
		: fdt_getprop(gFDT, node, name, &length);
	if (property == NULL || length < 0)
		return -1;
	if (buffer != NULL)
		memcpy(buffer, property, length < size ? length : size);
	return length;
}
