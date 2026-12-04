/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef EFI_APPLE_PLATFORM_H
#define EFI_APPLE_PLATFORM_H


/*!	Whether an Apple Silicon Mac's device tree describes a machine the kernel
	can run on, for the EFI loader (dtb.cpp, dtb_platform_supported()). Only
	libfdt and the string functions of the boot loader's libc: a host test
	runs it on every Mac's tree (tools/apple-silicon/dtb-check.sh).

	air/OS runs on the Macs with an M1 (t8103), whose interrupt controller is
	the first AIC ("apple,aic"). The M1 Pro, Max and Ultra and every later
	chip have the AIC2 or AIC3 ("apple,aic2", "apple,t8122-aic3"), for which
	the kernel has no driver: it would stop without a word, as these Macs
	have no console for it. Their other blocks differ too (the IOMMUs, the
	GPU, the display coprocessor's firmware). The test is the interrupt
	controller in the tree, not a list of machines.
*/


#include <string.h>

#include <libfdt.h>


struct apple_platform_info {
	bool		apple;			// "apple,arm-platform"
	bool		supported;		// not Apple, or an "apple,aic" node
	const char*	model;			// "Apple MacBook Air (M2, 2022)", or NULL
	const char*	soc;			// "apple,t8112", or NULL
	const char*	chip;			// "M2", or NULL if unknown
	const char*	controller;		// the AIC's first "compatible", or NULL
};


static inline const char*
apple_chip_name(const char* soc)
{
	static const struct {
		const char*	soc;
		const char*	name;
	} kChips[] = {
		{ "apple,t8103", "M1" },
		{ "apple,t6000", "M1 Pro" },
		{ "apple,t6001", "M1 Max" },
		{ "apple,t6002", "M1 Ultra" },
		{ "apple,t8112", "M2" },
		{ "apple,t6020", "M2 Pro" },
		{ "apple,t6021", "M2 Max" },
		{ "apple,t6022", "M2 Ultra" },
		{ "apple,t8122", "M3" },
		{ "apple,t6030", "M3 Pro" },
		{ "apple,t6031", "M3 Max" },
		{ "apple,t6032", "M3 Ultra" },
		{ "apple,t6034", "M3 Max" },
		{ "apple,t8132", "M4" },
		{ "apple,t6040", "M4 Pro" },
		{ "apple,t6041", "M4 Max" },
		{ "apple,t8142", "M5" },
	};
	for (size_t i = 0; i < sizeof(kChips) / sizeof(kChips[0]); i++) {
		if (strcmp(soc, kChips[i].soc) == 0)
			return kChips[i].name;
	}
	return NULL;
}


static inline void
apple_platform_check(const void* fdt, apple_platform_info& info)
{
	memset(&info, 0, sizeof(info));
	info.supported = true;
	if (fdt == NULL
		|| fdt_node_check_compatible(fdt, 0, "apple,arm-platform") != 0) {
		return;
	}
	info.apple = true;

	// the root's "compatible": "apple,j313", "apple,t8103",
	// "apple,arm-platform"
	int length;
	const char* compatible = (const char*)fdt_getprop(fdt, 0, "compatible",
		&length);
	if (compatible != NULL && length > 0) {
		size_t first = strnlen(compatible, length) + 1;
		if ((int)first < length && compatible[length - 1] == '\0')
			info.soc = compatible + first;
	}
	info.chip = info.soc != NULL ? apple_chip_name(info.soc) : NULL;
	info.model = (const char*)fdt_getprop(fdt, 0, "model", NULL);

	// the interrupt controller: "apple,t8103-aic", "apple,t8112-aic",
	// "apple,t8122-aic3" (not the pin controllers, which are interrupt
	// controllers too)
	int node = -1;
	while (info.controller == NULL
		&& (node = fdt_node_offset_by_prop_value(fdt, node,
			"interrupt-controller", NULL, 0)) >= 0) {
		const char* name = (const char*)fdt_getprop(fdt, node, "compatible",
			NULL);
		if (name == NULL || strncmp(name, "apple,", 6) != 0)
			continue;
		for (const char* c = name; *c != '\0'; c++) {
			if (strncmp(c, "-aic", 4) == 0)
				info.controller = name;
		}
	}

	info.supported = fdt_node_offset_by_compatible(fdt, -1, "apple,aic") >= 0;
}


#endif	// EFI_APPLE_PLATFORM_H
