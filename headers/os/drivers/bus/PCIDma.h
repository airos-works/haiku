/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _DRIVERS_BUS_PCI_DMA_H
#define _DRIVERS_BUS_PCI_DMA_H

#include <module.h>


// An optional interface for host bridges whose devices do not see physical
// addresses: an IOMMU that cannot be bypassed stands between a device and the
// memory (Apple Silicon). A driver asks whether its device is "translated";
// if so, every piece of memory the device is to reach has to be mapped, and
// the device is given the address map() returns instead of the physical one.
// On every other host get_info() says "not translated" and nothing changes.
// Existing PCI module ABIs are unchanged.
#define B_PCI_DMA_MODULE_NAME "bus_managers/pci/dma/v1"
#define B_PCI_DMA_CONTROLLER_MODULE "pci/dma/controller_module"

typedef struct pci_dma_info {
	bool	translated;
		// false: a device address is the physical address, no map() needed
	uint32	granule;
		// the address and the size given to map() are multiples of this
	uint64	address_limit;
		// the highest device address map() returns
} pci_dma_info;

typedef struct pci_dma_module_info {
	module_info info;
	status_t (*get_info)(uint8 bus, uint8 device, uint8 function,
		pci_dma_info* info);
	// Lets the device at size bytes of physically contiguous memory. To be
	// called with interrupts enabled; meant for memory that lives long (rings,
	// buffer pools), not for single packets.
	status_t (*map)(uint8 bus, uint8 device, uint8 function,
		phys_addr_t physicalAddress, size_t size, uint32 flags,
		uint64* _deviceAddress);
	status_t (*unmap)(uint8 bus, uint8 device, uint8 function,
		uint64 deviceAddress, size_t size);
	// The device's place as its host bridge and the firmware's tables (a
	// device tree's "reg" and "iommu-map") name it: the bus numbers of the
	// legacy PCI module are virtual ones.
	status_t (*get_address)(uint8 bus, uint8 device, uint8 function,
		uint8* _domain, uint8* _hardwareBus);
} pci_dma_module_info;


// A host controller advertises this module by a string attribute named
// B_PCI_DMA_CONTROLLER_MODULE. The cookie and BDF belong to that controller;
// the public interface above uses the legacy PCI module's virtual bus numbers.
typedef struct pci_dma_controller_module_info {
	module_info info;
	status_t (*get_info)(void* cookie, uint8 bus, uint8 device, uint8 function,
		pci_dma_info* info);
	status_t (*map)(void* cookie, uint8 bus, uint8 device, uint8 function,
		phys_addr_t physicalAddress, size_t size, uint32 flags,
		uint64* _deviceAddress);
	status_t (*unmap)(void* cookie, uint8 bus, uint8 device, uint8 function,
		uint64 deviceAddress, size_t size);
} pci_dma_controller_module_info;

#endif
