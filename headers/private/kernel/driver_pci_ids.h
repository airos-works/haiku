/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_DRIVER_PCI_IDS_H
#define _KERNEL_DRIVER_PCI_IDS_H


/*!	Lets the kernel know which PCI devices a driver (of the old kind, in
	drivers/dev) is for without loading it.

	The driver declares the table it looks its devices up in with
	DRIVER_PCI_IDS(), and its Jamfile invokes SetDriverPciIds on it. That puts
	the IDs in an attribute of the file when it is built. If a driver from a
	package has this attribute, it is only loaded if one of the devices is there.

	Only do that for a driver that has nothing else to look for: it must find
	all its devices by the vendor and device IDs of the declared tables.
*/


#include <SupportDefs.h>


#define DRIVER_PCI_IDS_ATTRIBUTE	"haiku:pci_ids"
	// B_RAW_TYPE, an array of driver_pci_id

struct driver_pci_id {
	uint16		vendor;
	uint16		device;
		// DRIVER_PCI_ID_ANY matches all
};

#define DRIVER_PCI_ID_ANY			0xffff


/*!	What DRIVER_PCI_IDS() leaves in the section for the build tool. */
struct driver_pci_ids_table {
	uint32		magic;
	uint32		entry_size;
	const char*	format;
	const void*	entries;
	size_t		count;
};

#define DRIVER_PCI_IDS_SECTION		"driver_pci_ids"
#define DRIVER_PCI_IDS_MAGIC		0x50434964	/* 'PCId' */


/*!	\a format says how an entry of the array \a table starts, in the notation
	of FreeBSD's MODULE_PNP_INFO(): "U16:vendor;U16:device", for example. Other
	members in between are named "#", and "T:vendor=0x8086" stands for a value
	that is the same for all entries.
*/
#define DRIVER_PCI_IDS(name, format, table, count) \
	static struct driver_pci_ids_table __driver_pci_ids_##name \
		__attribute__((used, section(DRIVER_PCI_IDS_SECTION))) = { \
		DRIVER_PCI_IDS_MAGIC, sizeof((table)[0]), format, table, count \
	}


#endif	// _KERNEL_DRIVER_PCI_IDS_H
