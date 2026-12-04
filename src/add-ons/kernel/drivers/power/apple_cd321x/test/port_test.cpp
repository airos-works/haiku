/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Host test of the port controller driver's hardware independent part
	(cd321x_port.cpp): which role a pair of status registers means, and the
	way from a port controller's node to its USB controller's.

	port_test roles
	port_test tree <device tree blob> [<node name>=<USB controller's name or
		"none">[,<label>] ...]
		without expectations: every "apple,cd321x" node has to lead to a
		node that is compatible with "apple,t8103-dwc3" and have a label
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

extern "C" {
#include <libfdt.h>
}

#include "cd321x_port.h"


static int sFailures;


static void
expect_role(const char* what, uint32_t status, bool valid, uint32_t dataStatus,
	cd321x_role expected)
{
	cd321x_role role = cd321x_port_role(status, valid, dataStatus);
	if (role != expected) {
		printf("FAILED: %s: status %#x, data status %#x%s gives %d, not %d\n",
			what, status, dataStatus, valid ? "" : " (not read)", role,
			expected);
		sFailures++;
	}
}


static int
test_roles()
{
	const uint32_t plug = TPS_STATUS_PLUG_PRESENT;
	const uint32_t connected = TPS_CONNECTION_CONNECTED << 1;
	const uint32_t connectedRa = TPS_CONNECTION_CONNECTED_RA << 1;
	const uint32_t dfp = TPS_STATUS_DATA_ROLE_DFP;
	const uint32_t usb2 = TPS_DATA_STATUS_CONNECTION | TPS_DATA_STATUS_USB2;

	expect_role("nothing", 0, true, 0, CD321X_ROLE_NONE);
	expect_role("nothing, stale bits", connected | dfp, true, usb2,
		CD321X_ROLE_NONE);
	expect_role("a device on a host port", plug | connected | dfp
		| TPS_STATUS_PORT_ROLE_SOURCE, true, usb2, CD321X_ROLE_HOST);
	expect_role("the same through a cable with electronics",
		plug | connectedRa | dfp, true, usb2, CD321X_ROLE_HOST);
	expect_role("the same, plug flipped", plug | connected | dfp
		| TPS_STATUS_PLUG_FLIPPED, true, usb2, CD321X_ROLE_HOST);
	expect_role("downstream facing without a data connection yet",
		plug | connected | dfp, true, 0, CD321X_ROLE_HOST);

	// a host on the other end (the lab's tether): never "host"
	expect_role("a host on the other end", plug | connected, true,
		usb2 | TPS_DATA_STATUS_DATA_ROLE_UFP, CD321X_ROLE_DEVICE);
	expect_role("a host, the status register alone", plug | connected, true,
		usb2, CD321X_ROLE_DEVICE);
	expect_role("a host, the data status register alone",
		plug | connected | dfp, true, usb2 | TPS_DATA_STATUS_DATA_ROLE_UFP,
		CD321X_ROLE_DEVICE);
	expect_role("data status not read", plug | connected | dfp, false, 0,
		CD321X_ROLE_DEVICE);
	expect_role("data status not read, stale value", plug | connected | dfp,
		false, usb2, CD321X_ROLE_DEVICE);

	// plugged in, but no connection to speak of
	expect_role("an audio accessory", plug | (TPS_CONNECTION_AUDIO << 1) | dfp,
		true, 0, CD321X_ROLE_DEVICE);
	expect_role("a debug accessory", plug | (TPS_CONNECTION_DEBUG << 1) | dfp,
		true, usb2, CD321X_ROLE_DEVICE);
	expect_role("a cable with nothing behind it",
		plug | (TPS_CONNECTION_NONE_RA << 1) | dfp, true, 0,
		CD321X_ROLE_DEVICE);
	expect_role("a disabled port", plug | (TPS_CONNECTION_DISABLED << 1) | dfp,
		true, usb2, CD321X_ROLE_DEVICE);

	// every combination: "host" needs all four
	for (uint32_t status = 0; status < 0x100; status++) {
		for (uint32_t data = 0; data < 0x100; data++) {
			for (int valid = 0; valid < 2; valid++) {
				uint32_t state = TPS_STATUS_CONNECTION_STATE(status);
				bool host = (status & plug) != 0
					&& (state == TPS_CONNECTION_CONNECTED
						|| state == TPS_CONNECTION_CONNECTED_RA)
					&& (status & dfp) != 0 && valid != 0
					&& (data & TPS_DATA_STATUS_DATA_ROLE_UFP) == 0;
				cd321x_role expected = (status & plug) == 0 ? CD321X_ROLE_NONE
					: host ? CD321X_ROLE_HOST : CD321X_ROLE_DEVICE;
				expect_role("table", status, valid != 0, data, expected);
			}
		}
	}

	printf("roles: %s\n", sFailures == 0 ? "ok" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}


static int
test_tree(const char* path, int count, char** expectations)
{
	FILE* file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		return 2;
	}
	std::vector<char> blob;
	char buffer[65536];
	size_t got;
	while ((got = fread(buffer, 1, sizeof(buffer), file)) > 0)
		blob.insert(blob.end(), buffer, buffer + got);
	fclose(file);
	const void* fdt = blob.data();
	if (blob.size() < sizeof(fdt_header) || fdt_check_header(fdt) != 0
		|| fdt_totalsize(fdt) > blob.size()) {
		printf("FAILED: %s is no device tree\n", path);
		return 1;
	}

	int found = 0;
	int node = -1;
	while ((node = fdt_node_offset_by_compatible(fdt, node, "apple,cd321x"))
			>= 0) {
		found++;
		const char* name = fdt_get_name(fdt, node, NULL);
		int usb = cd321x_fdt_usb_controller(fdt, node);
		const char* usbName = usb >= 0 ? fdt_get_name(fdt, usb, NULL) : "none";
		const char* label = cd321x_fdt_label(fdt, node);
		printf("%s: USB controller %s, label %s\n", name, usbName,
			label != NULL ? label : "(none)");

		if (count == 0) {
			// A controller without a connector node is not one of a
			// Thunderbolt port (the four-port iMac's two other USB-C ports,
			// usb-pd@3b and @3c, whose USB is behind PCIe): the driver
			// reports it and tells no USB controller anything.
			if (fdt_subnode_offset(fdt, node, "connector") < 0) {
				if (usb >= 0) {
					printf("FAILED: %s has no connector but leads to %s\n",
						name, usbName);
					sFailures++;
				}
				continue;
			}
			if (usb < 0 || fdt_node_check_compatible(fdt, usb,
					"apple,t8103-dwc3") != 0) {
				printf("FAILED: %s does not lead to a DWC3 core\n", name);
				sFailures++;
			}
			if (label == NULL) {
				printf("FAILED: %s has no label\n", name);
				sFailures++;
			}
			continue;
		}

		bool expected = false;
		for (int i = 0; i < count; i++) {
			std::string expectation = expectations[i];
			size_t equals = expectation.find('=');
			if (equals == std::string::npos
				|| expectation.substr(0, equals) != name) {
				continue;
			}
			expected = true;
			std::string wantUSB = expectation.substr(equals + 1);
			std::string wantLabel;
			size_t comma = wantUSB.find(',');
			if (comma != std::string::npos) {
				wantLabel = wantUSB.substr(comma + 1);
				wantUSB.resize(comma);
			}
			if (wantUSB != usbName
				|| wantLabel != (label != NULL ? label : "")) {
				printf("FAILED: %s: expected %s, label \"%s\"\n", name,
					wantUSB.c_str(), wantLabel.c_str());
				sFailures++;
			}
		}
		if (!expected) {
			printf("FAILED: %s was not expected\n", name);
			sFailures++;
		}
	}

	if (found == 0 || (count != 0 && found != count)) {
		printf("FAILED: %d port controllers in %s\n", found, path);
		sFailures++;
	}
	printf("tree %s: %s\n", path, sFailures == 0 ? "ok" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}


int
main(int argc, char** argv)
{
	if (argc == 2 && strcmp(argv[1], "roles") == 0)
		return test_roles();
	if (argc >= 3 && strcmp(argv[1], "tree") == 0)
		return test_tree(argv[2], argc - 3, argv + 3);
	fprintf(stderr, "usage: port_test roles | tree <dtb> [<node>=<usb>"
		"[,<label>] ...]\n");
	return 2;
}
