/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef BWFM_APPLE_H
#define BWFM_APPLE_H


/*	Apple Silicon Macs: the device tree describes the Wi-Fi module (board
	type, calibration data, MAC address), where other machines have an
	EEPROM. OpenBSD's driver reads it through its Open Firmware calls, under
	__HAVE_FDT; that switch would also change what the SDIO side does. So the
	Apple paths have their own switch here, and the two calls they need stand
	on apple_pci_fdt_getprop().

	A "node" is the PCI function's address plus one: 0 stays "no node", as
	the driver expects. */


#if defined(__HAIKU__) && defined(__aarch64__)

#include <apple_pci_fdt.h>

#define BWFM_APPLE_FDT 1


/*! The node of a PCI function, 0 if the device tree has none for it. */
static inline int
bwfm_apple_node(int bus, int device, int function)
{
	if (apple_pci_fdt_getprop(bus, device, function, "reg", NULL, 0) <= 0)
		return 0;
	return ((bus << 16) | (device << 8) | function) + 1;
}


static inline int
OF_getproplen(int node, const char* name)
{
	if (node == 0)
		return -1;
	node--;
	return apple_pci_fdt_getprop(node >> 16, (node >> 8) & 0xff, node & 0xff,
		name, NULL, 0);
}


/*! Returns the number of bytes copied: 0 if there is no such property
	(OpenBSD's returns the property's length, and -1 then).
*/
static inline int
OF_getprop(int node, const char* name, void* buffer, int size)
{
	int length;

	if (node == 0)
		return 0;
	node--;
	length = apple_pci_fdt_getprop(node >> 16, (node >> 8) & 0xff,
		node & 0xff, name, buffer, size);
	if (length <= 0)
		return 0;
	return length < size ? length : size;
}

#endif	/* __HAIKU__ && __aarch64__ */


#endif	/* BWFM_APPLE_H */
