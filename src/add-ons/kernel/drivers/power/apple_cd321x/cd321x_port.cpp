/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "cd321x_port.h"

#include <string.h>

extern "C" {
#include <libfdt.h>
}


cd321x_role
cd321x_port_role(uint32_t status, bool dataStatusValid, uint32_t dataStatus)
{
	if ((status & TPS_STATUS_PLUG_PRESENT) == 0)
		return CD321X_ROLE_NONE;

	uint32_t connection = TPS_STATUS_CONNECTION_STATE(status);
	if (connection != TPS_CONNECTION_CONNECTED
		&& connection != TPS_CONNECTION_CONNECTED_RA) {
		return CD321X_ROLE_DEVICE;
	}
	if ((status & TPS_STATUS_DATA_ROLE_DFP) == 0)
		return CD321X_ROLE_DEVICE;
	if (!dataStatusValid
		|| (dataStatus & TPS_DATA_STATUS_DATA_ROLE_UFP) != 0) {
		return CD321X_ROLE_DEVICE;
	}
	return CD321X_ROLE_HOST;
}


static int
connector_node(const void* fdt, int node)
{
	return fdt_subnode_offset(fdt, node, "connector");
}


int
cd321x_fdt_usb_controller(const void* fdt, int node)
{
	int connector = connector_node(fdt, node);
	if (connector < 0)
		return connector;
	int ports = fdt_subnode_offset(fdt, connector, "ports");
	if (ports < 0)
		return ports;

	// port 0 by its "reg", whatever the node is called
	int port = -1;
	int child;
	fdt_for_each_subnode(child, fdt, ports) {
		int length;
		const fdt32_t* reg = (const fdt32_t*)fdt_getprop(fdt, child, "reg",
			&length);
		if (reg != NULL && length == 4 && fdt32_to_cpu(*reg) == 0) {
			port = child;
			break;
		}
	}
	if (port < 0)
		return -FDT_ERR_NOTFOUND;

	int endpoint = fdt_subnode_offset(fdt, port, "endpoint");
	if (endpoint < 0)
		return endpoint;
	int length;
	const fdt32_t* remote = (const fdt32_t*)fdt_getprop(fdt, endpoint,
		"remote-endpoint", &length);
	if (remote == NULL || length != 4)
		return -FDT_ERR_NOTFOUND;
	int other = fdt_node_offset_by_phandle(fdt, fdt32_to_cpu(*remote));
	if (other < 0)
		return other;

	// endpoint, port, ports, controller: up to the first device
	for (int depth = 0; depth < 4; depth++) {
		other = fdt_parent_offset(fdt, other);
		if (other < 0)
			return other;
		if (fdt_getprop(fdt, other, "compatible", NULL) != NULL)
			return other;
	}
	return -FDT_ERR_NOTFOUND;
}


const char*
cd321x_fdt_label(const void* fdt, int node)
{
	int connector = connector_node(fdt, node);
	if (connector < 0)
		return NULL;
	int length;
	const char* label = (const char*)fdt_getprop(fdt, connector, "label",
		&length);
	if (label == NULL || length <= 1 || label[length - 1] != '\0')
		return NULL;
	return label;
}
