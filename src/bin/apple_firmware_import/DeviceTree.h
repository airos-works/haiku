/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef DEVICE_TREE_H
#define DEVICE_TREE_H


#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>


/*!	What the importer wants to know of a flattened device tree. */
struct DeviceTreeInfo {
	// "compatible" of the root node
	std::vector<std::string>	compatible;
	// /chosen "asahi,efi-system-partition": the GUID of the partition (not
	// of its type) that holds m1n1's second stage and the vendor firmware
	std::string					systemPartition;
	// every "brcm,board-type" there is: the Wi-Fi and the Bluetooth module's
	std::vector<std::string>	boardTypes;

	/*!	An Apple Silicon Mac started by m1n1. */
	bool IsApple() const;
};


/*!	Fills in \a info from the tree; false if \a blob is not a device tree. */
bool parse_device_tree(const uint8_t* blob, size_t size,
	DeviceTreeInfo& info);


#endif	// DEVICE_TREE_H
