/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_SPMI_H
#define APPLE_SPMI_H


/*!	The few bytes an Apple Silicon Mac keeps across restarts and power cuts
	are registers of its power management chip (PMU), which sits on an SPMI
	bus: where the boot stands, whether the machine was switched off on
	purpose, the offset of the real time clock. The device tree names each
	as an "nvmem cell" (a register address, a size, sometimes a few bits of
	one byte); a node that uses cells lists them in "nvmem-cells" with their
	names in "nvmem-cell-names".

	These helpers read and write such a cell for the node that names it.
	They work on the kernel's copy of the device tree (gFDT) and poll the
	SPMI controller ("apple,spmi"): no interrupt, a few hundred microseconds
	per access. Not to be called with interrupts disabled.
*/


#include <SupportDefs.h>


/*!	Reads the cell \a name of \a consumer (a node offset in gFDT). A cell of
	a few bits comes shifted down, in one byte. \a length has to be the
	cell's size. B_NAME_NOT_FOUND if the node names no such cell.
*/
status_t apple_nvmem_read(int consumer, const char* name, uint8* data,
	size_t length);

/*!	Writes the cell; of a cell of a few bits, only those bits change. */
status_t apple_nvmem_write(int consumer, const char* name, const uint8* data,
	size_t length);


#endif	// APPLE_SPMI_H
