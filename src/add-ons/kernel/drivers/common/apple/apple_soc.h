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

/*!	The "reg" entry \a index of \a node as a CPU physical address and a size.
	The SoC bus' "ranges" are the identity on these machines.
*/
bool apple_fdt_node_reg(int node, int index, phys_addr_t* _base,
	size_t* _size);

/*!	Switches on every power domain the node \a node names in "power-domains",
	and the domains those depend on, parents first. A domain is a power state
	register of the power manager (PMGR, "apple,pmgr-pwrstate"); nothing is
	ever switched off here. \a name is for the log.
*/
status_t apple_pmgr_power_on(int node, const char* name);

/*!	Resets the device at \a node: every power state register "resets" names
	has its reset asserted (the device held disabled meanwhile) and released
	again. Only a domain that is switched on is reset. What a coprocessor was
	doing is gone afterwards, which is the point: m1n1 and U-Boot leave one
	they have stopped this way.
*/
status_t apple_pmgr_reset(int node, const char* name);

/*!	Lets the DMA of the device at \a node through its IOMMUs untranslated:
	every stream "iommus" names is put in bypass on its DART. Fails with
	B_NOT_SUPPORTED if one of the DARTs cannot bypass (those of PCIe and the
	display cannot); then the device's DMA needs real translation.
	With bypass the device sees physical addresses, which lie above 4 GB on
	these machines: the device has to take 64 bit addresses.
*/
status_t apple_dart_bypass(int node, const char* name);

/*!	Drives a GPIO as an output. \a spec are the three cells of a "*-gpios"
	entry: the controller's phandle, the pin and the flags (bit 0: active
	low). \a asserted is the logical level. Works on the SoC's own pin
	controllers ("apple,pinctrl") and, through the apple_smc module, on the
	GPIOs of the system management controller ("apple,smc-gpio"). For any
	other controller, or without that module, it returns B_NOT_SUPPORTED
	and touches nothing.
*/
status_t apple_gpio_output(const void* spec, bool asserted);

/*!	Applies the pin configuration "pinctrl-0" of \a node: every pin named in
	a "pinmux" property of the nodes it lists is switched to its function.
*/
status_t apple_pinctrl_select(int node, const char* name);

/*!	The offset in gFDT of the node that describes the PCI function \a bus,
	\a device, \a function below an Apple PCIe host bridge, or a negative
	value. The numbers are the hardware's (the bridge's own bus is 0).
*/
int apple_fdt_pci_node(uint8 bus, uint8 device, uint8 function);


#endif	// APPLE_SOC_H
