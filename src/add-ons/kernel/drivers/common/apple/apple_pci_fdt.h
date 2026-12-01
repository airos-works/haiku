/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_PCI_FDT_H
#define APPLE_PCI_FDT_H


/*	What the device tree of an Apple Silicon Mac says about a PCI device:
	Apple's devices have no EEPROM of their own, so their addresses and
	calibration data come from there. For C and C++; in apple_soc.cpp. */


#include <SupportDefs.h>


#ifdef __cplusplus
extern "C" {
#endif

/*!	Copies the property \a name of the device tree node of a PCI function to
	\a buffer (at most \a size bytes) and returns the property's length, or a
	negative value if there is no such node or property (always so on other
	machines). \a bus is the bus number the PCI module uses.
*/
int apple_pci_fdt_getprop(uint8 bus, uint8 device, uint8 function,
	const char* name, void* buffer, int size);

#ifdef __cplusplus
}
#endif


#endif	/* APPLE_PCI_FDT_H */
