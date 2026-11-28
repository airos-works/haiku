/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef SPICE_PROTOCOL_H
#define SPICE_PROTOCOL_H


/*!	The SPICE guest agent protocol ("vdagent"), as spice-protocol's
	spice/vd_agent.h defines it. Everything is little-endian.

	The stream on the agent's port is a sequence of chunks, each a header and
	at most kVDAgentMaxDataSize bytes. The chunks' payloads, joined, are a
	sequence of messages: a VDAgentMessage header and its data.

	The WebDAV channel ("org.spice-space.webdav.0") multiplexes HTTP
	connections: each frame is a client number (int64), a size (uint16) and
	that many bytes; a frame of size 0 ends that client's connection.
*/


#include <SupportDefs.h>


#define VD_AGENT_PORT_NAME		"com.redhat.spice.0"
#define VD_WEBDAV_PORT_NAME		"org.spice-space.webdav.0"


enum {
	VDP_CLIENT_PORT = 1,
	VDP_SERVER_PORT = 2,
};

struct VDIChunkHeader {
	uint32	port;
	uint32	size;
} _PACKED;

struct VDAgentMessage {
	uint32	protocol;
	uint32	type;
	uint64	opaque;
	uint32	size;
} _PACKED;

static const uint32 kVDAgentProtocol = 1;
static const uint32 kVDAgentMaxDataSize = 2048;

enum {
	VD_AGENT_MOUSE_STATE = 1,
	VD_AGENT_MONITORS_CONFIG,
	VD_AGENT_REPLY,
	VD_AGENT_CLIPBOARD,
	VD_AGENT_DISPLAY_CONFIG,
	VD_AGENT_ANNOUNCE_CAPABILITIES,
	VD_AGENT_CLIPBOARD_GRAB,
	VD_AGENT_CLIPBOARD_REQUEST,
	VD_AGENT_CLIPBOARD_RELEASE,
	VD_AGENT_FILE_XFER_START,
	VD_AGENT_FILE_XFER_STATUS,
	VD_AGENT_FILE_XFER_DATA,
	VD_AGENT_CLIENT_DISCONNECTED,
	VD_AGENT_MAX_CLIPBOARD,
	VD_AGENT_AUDIO_VOLUME_SYNC,
	VD_AGENT_GRAPHICS_DEVICE_INFO,
};

enum {
	VD_AGENT_FILE_XFER_STATUS_CAN_SEND_DATA = 0,
	VD_AGENT_FILE_XFER_STATUS_CANCELLED,
	VD_AGENT_FILE_XFER_STATUS_ERROR,
	VD_AGENT_FILE_XFER_STATUS_SUCCESS,
	VD_AGENT_FILE_XFER_STATUS_NOT_ENOUGH_SPACE,
	VD_AGENT_FILE_XFER_STATUS_SESSION_LOCKED,
	VD_AGENT_FILE_XFER_STATUS_VDAGENT_NOT_CONNECTED,
	VD_AGENT_FILE_XFER_STATUS_DISABLED,
};

struct VDAgentFileXferStatusMessage {
	uint32	id;
	uint32	result;
} _PACKED;

struct VDAgentFileXferStartMessage {
	uint32	id;
	// followed by a GLib key file: [vdagent-file-xfer] name=, size=
} _PACKED;

struct VDAgentFileXferDataMessage {
	uint32	id;
	uint64	size;
	// followed by the data
} _PACKED;

enum {
	VD_AGENT_CLIPBOARD_NONE = 0,
	VD_AGENT_CLIPBOARD_UTF8_TEXT,
	VD_AGENT_CLIPBOARD_IMAGE_PNG,
	VD_AGENT_CLIPBOARD_IMAGE_BMP,
	VD_AGENT_CLIPBOARD_IMAGE_TIFF,
	VD_AGENT_CLIPBOARD_IMAGE_JPG,
	VD_AGENT_CLIPBOARD_FILE_LIST,
		// "copy" or "cut", then absolute paths on the client's WebDAV
		// server, each ending with a 0 byte
};

enum {
	VD_AGENT_CLIPBOARD_SELECTION_CLIPBOARD = 0,
	VD_AGENT_CLIPBOARD_SELECTION_PRIMARY,
	VD_AGENT_CLIPBOARD_SELECTION_SECONDARY,
};

enum {
	VD_AGENT_CAP_MOUSE_STATE = 0,
	VD_AGENT_CAP_MONITORS_CONFIG,
	VD_AGENT_CAP_REPLY,
	VD_AGENT_CAP_CLIPBOARD,
	VD_AGENT_CAP_DISPLAY_CONFIG,
	VD_AGENT_CAP_CLIPBOARD_BY_DEMAND,
	VD_AGENT_CAP_CLIPBOARD_SELECTION,
	VD_AGENT_CAP_SPARSE_MONITORS_CONFIG,
	VD_AGENT_CAP_GUEST_LINEEND_LF,
	VD_AGENT_CAP_GUEST_LINEEND_CRLF,
	VD_AGENT_CAP_MAX_CLIPBOARD,
	VD_AGENT_CAP_AUDIO_VOLUME_SYNC,
	VD_AGENT_CAP_MONITORS_CONFIG_POSITION,
	VD_AGENT_CAP_FILE_XFER_DISABLED,
	VD_AGENT_CAP_FILE_XFER_DETAILED_ERRORS,
	VD_AGENT_CAP_GRAPHICS_DEVICE_INFO,
	VD_AGENT_CAP_CLIPBOARD_NO_RELEASE_ON_REGRAB,
	VD_AGENT_CAP_CLIPBOARD_GRAB_SERIAL,
};


#endif	// SPICE_PROTOCOL_H
