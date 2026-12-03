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


#include <OS.h>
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

/*!	The same for the one domain at \a index of the node's "power-domains":
	for a device whose domains come up in an order of its own (a cluster of
	the audio interface only once its clock runs).
*/
status_t apple_pmgr_power_on_index(int node, int index, const char* name);

/*!	Switches the one domain at \a index of the node's "power-domains" off
	again (power gated), for a device that is only powered while it is used
	(the camera's image processor). A domain marked "apple,force-disable" or
	"apple,force-reset" in the device tree has its device disabled or held
	in reset first, as the power manager wants it. Its parents stay on.
*/
status_t apple_pmgr_power_off_index(int node, int index, const char* name);

/*!	Writes the labels of the power manager's domains that are switched on
	(their actual state "active"; "apple,always-on" ones left out) into
	\a buffer, separated by spaces, and returns how many there are (-1 if the
	power manager could not be read). For a sleep's log: what still has
	power.
*/
int32 apple_pmgr_list_on(char* buffer, size_t size);

/*!	The power manager's domain with the label \a label ("ane_sys"): its node,
	or -1. */
int apple_pmgr_find_domain(const char* label);

//! Whether the domain at \a domain (a node) is switched on (actually active).
bool apple_pmgr_domain_is_on(int domain);

/*!	Switches the domain at \a domain (a node) off, as
	apple_pmgr_power_off_index() does; B_BUSY (and nothing done) while a
	domain that depends on it is on. */
status_t apple_pmgr_domain_off(int domain, const char* name);

//!	Switches the domain at \a domain (a node) on again, parents first.
status_t apple_pmgr_domain_on(int domain, const char* name);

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

/*!	An interrupt of a pin of one of the SoC's pin controllers
	("apple,pinctrl"), which is how a chip on a board signals (the USB
	Type-C port controllers, the audio codec). Every controller gathers its
	pins' interrupts in groups with one interrupt of the SoC each; a pin
	used here is put in group 0, as OpenBSD does.
*/
struct apple_gpio_interrupt {
	area_id				area;
	volatile uint32*	registers;
	uint32				pin;
	uint32				mode;
		// the pin's mode bits while its interrupt is enabled
	int32				vector;
		// of group 0: for install_io_interrupt_handler()
};

/*!	Reads the entry \a index of the "interrupts" of \a node, whose
	"interrupt-parent" has to be a pin controller (B_NOT_SUPPORTED if it is
	anything else), switches that controller on, and makes the pin an input
	in group 0 with its interrupt disabled. The handler installed on
	\a _interrupt->vector shares it with every other pin of the group: it
	asks apple_gpio_interrupt_pending().
	Enabling, disabling and acknowledging change the pin's register and are
	the caller's to serialize.
*/
status_t apple_gpio_interrupt_init(int node, int index,
	apple_gpio_interrupt* _interrupt, const char* name);
void apple_gpio_interrupt_uninit(apple_gpio_interrupt* interrupt);
void apple_gpio_interrupt_enable(apple_gpio_interrupt* interrupt);
void apple_gpio_interrupt_disable(apple_gpio_interrupt* interrupt);
//!	Whether the pin has raised its group's interrupt.
bool apple_gpio_interrupt_pending(apple_gpio_interrupt* interrupt);
void apple_gpio_interrupt_acknowledge(apple_gpio_interrupt* interrupt);
//!	The level at the pin.
bool apple_gpio_interrupt_level(apple_gpio_interrupt* interrupt);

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
