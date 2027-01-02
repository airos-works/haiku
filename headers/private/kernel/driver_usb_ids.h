/*
 * Copyright 2027, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_DRIVER_USB_IDS_H
#define _KERNEL_DRIVER_USB_IDS_H

#include <driver_pci_ids.h>


// Declare every USB table used by a legacy driver. Use SetDriverUsbIds
// in its Jamfile, with the "pci" option if it also declares PCI tables.
// Add "sdio" for a driver that also probes the MMC bus.
// The driver name used for rescans must be the file name.
#define DRIVER_USB_IDS_SECTION		"driver_usb_ids"
#define DRIVER_USB_IDS(name, format, table) \
	static struct driver_pci_ids_table __driver_usb_ids_##name \
		__attribute__((used, section(DRIVER_USB_IDS_SECTION))) = { \
		DRIVER_PCI_IDS_MAGIC, sizeof((table)[0]), format, table, \
		sizeof(table) / sizeof((table)[0]) \
	}

// Keep both lists in one attribute. A kernel that only understands
// haiku:pci_ids must still load a combined PCI/USB driver.
#define DRIVER_USB_IDS_ATTRIBUTE	"haiku:usb_ids"
#define DRIVER_USB_IDS_MAGIC		0x55534231	/* USB1 */
#define DRIVER_USB_IDS_MAX			1024

#define DRIVER_CHECK_MMC			1

struct driver_usb_ids_header {
	uint32	magic;
	uint32	flags;
	uint16	usb_count;
	uint16	pci_count;
	// Followed by usb_count usb_support_descriptor and pci_count driver_pci_id.
};

#endif
