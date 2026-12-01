/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_SOC_H
#define APPLE_SOC_H


/*!	Helpers for drivers of Apple Silicon machines (M1 family), which every
	driver that needs them compiles in. They work on the kernel's copy of the
	device tree (gFDT), with node offsets as libfdt uses them.
*/


#include <SupportDefs.h>


//! Whether the kernel runs on an Apple Silicon machine ("apple,arm-platform").
bool apple_soc_present();

/*!	The offset in gFDT of the node at the physical address \a base that is
	compatible with \a compatible, or a negative value.
*/
int apple_fdt_node_at(const char* compatible, phys_addr_t base);

/*!	Switches on every power domain the node \a node names in "power-domains",
	and the domains those depend on, parents first. A domain is a power state
	register of the power manager (PMGR, "apple,pmgr-pwrstate"); nothing is
	ever switched off here. \a name is for the log.
*/
status_t apple_pmgr_power_on(int node, const char* name);

/*!	Lets the DMA of the device at \a node through its IOMMUs untranslated:
	every stream "iommus" names is put in bypass on its DART. Fails with
	B_NOT_SUPPORTED if one of the DARTs cannot bypass (those of PCIe and the
	display cannot); then the device's DMA needs real translation.
	With bypass the device sees physical addresses, which lie above 4 GB on
	these machines: the device has to take 64 bit addresses.
*/
status_t apple_dart_bypass(int node, const char* name);


#endif	// APPLE_SOC_H
