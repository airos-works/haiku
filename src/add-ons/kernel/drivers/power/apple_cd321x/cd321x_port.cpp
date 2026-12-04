/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "cd321x_port.h"

#include <stdio.h>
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


char
cd321x_dp_pin_assignment(uint32_t dataStatus)
{
	if ((dataStatus & TPS_DATA_STATUS_DP_CONNECTION) == 0)
		return 0;
	uint32_t code = (TPS_DATA_STATUS_DP_PIN(dataStatus) << 1)
		| ((dataStatus & TPS_DATA_STATUS_USB3) != 0 ? 1 : 0);
	static const char kPins[8] = { 'E', 'F', 'C', 'D', 'A', 0, 'B', 0 };
	return kPins[code];
}


static uint32_t
le32(const uint8_t* bytes)
{
	return bytes[0] | (bytes[1] << 8) | (bytes[2] << 16)
		| ((uint32_t)bytes[3] << 24);
}


void
cd321x_parse_dp_sid(const uint8_t* bytes, cd321x_dp_sid_status* status)
{
	status->mode_status = bytes[0];
	status->status_tx = le32(bytes + 1);
	status->status_rx = le32(bytes + 5);
	status->configure = le32(bytes + 9);
	status->mode_data = le32(bytes + 13);
}


static void
pin_letters(uint32_t pins, char* buffer)
{
	int count = 0;
	for (int i = 0; i < 6; i++) {
		if ((pins & (1u << i)) != 0)
			buffer[count++] = 'A' + i;
	}
	if (count == 0)
		buffer[count++] = '-';
	buffer[count] = '\0';
}


void
cd321x_describe_dp(uint32_t dataStatus, const cd321x_dp_sid_status* sid,
	char* buffer, size_t size)
{
	char pin = cd321x_dp_pin_assignment(dataStatus);
	int length;
	if (pin == 0) {
		length = snprintf(buffer, size, "no DisplayPort connection%s%s",
			(dataStatus & TPS_DATA_STATUS_TBT_CONNECTION) != 0
				? ", Thunderbolt" : "",
			(dataStatus & CD321X_DATA_STATUS_USB4) != 0 ? ", USB4" : "");
	} else {
		length = snprintf(buffer, size, "DisplayPort alternate mode, pin "
			"assignment %c (%s), we are its %s; HPD %s%s", pin,
			pin == 'C' || pin == 'E' ? "four lanes" : pin == 'D'
				? "two lanes, USB 3 on the others" : "two lanes, old cable",
			(dataStatus & TPS_DATA_STATUS_DP_SINK) != 0 ? "sink" : "source",
			(dataStatus & CD321X_DATA_STATUS_HPD_LEVEL) != 0
				? "high (a display)" : "low (no display)",
			(dataStatus & CD321X_DATA_STATUS_HPD_IRQ) != 0 ? ", HPD IRQ" : "");
	}
	if (sid == NULL || length < 0 || (size_t)length >= size)
		return;

	// Without a receptacle (a plug: an adapter, a captive cable) the two
	// pin fields of the capabilities change places (VESA 5.2.1)
	char configured[8], dfp[8], ufp[8];
	bool receptacle = (sid->mode_data & DP_CAPS_RECEPTACLE) != 0;
	pin_letters(DP_CONFIGURE_PINS(sid->configure), configured);
	pin_letters(receptacle ? DP_CAPS_DFP_D_PINS(sid->mode_data)
		: DP_CAPS_UFP_D_PINS(sid->mode_data), dfp);
	pin_letters(receptacle ? DP_CAPS_UFP_D_PINS(sid->mode_data)
		: DP_CAPS_DFP_D_PINS(sid->mode_data), ufp);
	// the Status VDO's "connected" and the Capabilities VDO's "port
	// capability" give the two roles the other way round
	static const char* const kConnected[4] = { "nothing", "DFP_D",
		"UFP_D", "both" };
	static const char* const kCapable[4] = { "nothing", "UFP_D capable",
		"DFP_D capable", "both" };
	snprintf(buffer + length, size - length, "; DP SID: mode status %#x, "
		"partner status %#x (connected %s%s%s%s, HPD %s%s), configure %#x "
		"(%s, pins %s, signalling %u), partner capabilities %#x (%s, "
		"pins as DFP_D %s, as UFP_D %s%s)", sid->mode_status, sid->status_rx,
		kConnected[DP_STATUS_CONNECTED(sid->status_rx)],
		(sid->status_rx & DP_STATUS_ENABLED) != 0 ? ", enabled" : "",
		(sid->status_rx & DP_STATUS_MULTI_FUNCTION) != 0
			? ", prefers USB too" : "",
		(sid->status_rx & DP_STATUS_EXIT_REQUEST) != 0 ? ", wants out" : "",
		(sid->status_rx & DP_STATUS_HPD_STATE) != 0 ? "high" : "low",
		(sid->status_rx & DP_STATUS_IRQ_HPD) != 0 ? ", IRQ" : "",
		sid->configure, DP_CONFIGURE_SELECT(sid->configure) == 1
			? "the partner as DFP_D" : DP_CONFIGURE_SELECT(sid->configure) == 2
			? "the partner as UFP_D" : "USB", configured,
		DP_CONFIGURE_SIGNALLING(sid->configure), sid->mode_data,
		kCapable[DP_CAPS_PORT(sid->mode_data)], dfp, ufp,
		receptacle ? ", receptacle" : ", plug");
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
