/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef DMA_DEVICE_H
#define DMA_DEVICE_H


#include <stdint.h>


/* A device whose DMA goes through an IOMMU that cannot be bypassed: it does
 * not see physical addresses. Memory it is to reach is mapped for it when it
 * is allocated, and the device is given the address of that mapping
 * (bus/PCIDma.h). The PCI address is the one the PCI module uses. */
struct fbsd_dma_device {
	uint8_t		bus;
	uint8_t		device;
	uint8_t		function;
	uint32_t	granule;
	uint64_t	address_limit;
};


#endif	/* DMA_DEVICE_H */
