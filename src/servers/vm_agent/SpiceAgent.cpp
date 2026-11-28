/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The SPICE guest agent ("vdagent"), on the VirtIO port
	com.redhat.spice.0. The same protocol serves a SPICE client (virt-viewer,
	virt-manager, remote-viewer, UTM) through QEMU's SPICE server, and QEMU's
	own displays (GTK, VNC) through its "qemu-vdagent" character device.

	- The clipboard: the side that copies something "grabs" the clipboard,
	  naming the types it has; the other side asks for one type when it
	  needs the data. Haiku's clipboard holds the data itself, so a grab by
	  the host is answered at once with requests for everything vm_agent can
	  use, and the guest's clipboard is set when the data has arrived.
	- Files the host copied (a SPICE client with a WebDAV channel): their
	  paths go on the clipboard as promised files; Tracker's Paste asks for
	  them and they are fetched over the WebDAV channel then.
	- Files dropped onto the client's window are written to the Desktop.
*/


#include "SpiceAgent.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include <string>

#include <Autolock.h>
#include <ByteOrder.h>
#include <Catalog.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Mime.h>
#include <Notification.h>
#include <Path.h>
#include <Volume.h>

#include <PromisedFiles.h>
#include <virtio_console_driver.h>

#include "SpiceProtocol.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "vm_agent"


static const uint32 kMaxMessageSize = 128 * 1024 * 1024;


struct SpiceAgent::Transfer {
	uint32		id;
	int			fd;
	BString		path;
	BString		name;
	uint64		size;
	uint64		received;
	bigtime_t	lastNotification;
};


static status_t
read_fully(int fd, void* buffer, size_t size)
{
	uint8* bytes = (uint8*)buffer;
	while (size > 0) {
		ssize_t bytesRead = read(fd, bytes, size);
		if (bytesRead < 0) {
			if (errno == B_INTERRUPTED)
				continue;
			return errno;
		}
		if (bytesRead == 0)
			return B_FILE_ERROR;
		bytes += bytesRead;
		size -= bytesRead;
	}
	return B_OK;
}


static status_t
write_fully(int fd, const void* buffer, size_t size)
{
	const uint8* bytes = (const uint8*)buffer;
	while (size > 0) {
		ssize_t written = write(fd, bytes, size);
		if (written < 0) {
			if (errno == B_INTERRUPTED)
				continue;
			return errno;
		}
		bytes += written;
		size -= written;
	}
	return B_OK;
}


static uint32
read_uint32(const uint8* data)
{
	uint32 value;
	memcpy(&value, data, sizeof(value));
	return B_LENDIAN_TO_HOST_INT32(value);
}


static const char*
image_mime_type(uint32 type)
{
	switch (type) {
		case VD_AGENT_CLIPBOARD_IMAGE_PNG:
			return "image/png";
		case VD_AGENT_CLIPBOARD_IMAGE_BMP:
			return "image/bmp";
		case VD_AGENT_CLIPBOARD_IMAGE_TIFF:
			return "image/tiff";
		case VD_AGENT_CLIPBOARD_IMAGE_JPG:
			return "image/jpeg";
	}
	return NULL;
}


/*!	A name for a new entry in \a directory that is not taken yet, in
	Tracker's manner: "name copy.ext", "name copy 2.ext", ...
*/
static BString
unique_name(BDirectory& directory, const char* name, bool isFolder)
{
	if (!directory.Contains(name))
		return name;

	BString base(name);
	BString extension;
	int32 dot = base.FindLast('.');
	if (!isFolder && dot > 0) {
		extension = base.String() + dot;
		base.Truncate(dot);
	}

	for (int32 i = 1; ; i++) {
		BString candidate(base);
		candidate << " copy";
		if (i > 1)
			candidate << " " << i;
		candidate << extension;
		if (!directory.Contains(candidate.String()))
			return candidate;
	}
}


static BString
safe_name(const char* name)
{
	BString safe(name);
	safe.ReplaceAll('/', '_');
	if (safe.IsEmpty() || safe == "." || safe == "..")
		safe = "file";
	if (safe.Length() >= B_FILE_NAME_LENGTH)
		safe.Truncate(B_FILE_NAME_LENGTH - 1);
	return safe;
}


SpiceAgent::SpiceAgent(const BMessenger& application)
	:
	fApplication(application),
	fFD(-1),
	fReader(-1),
	fConnectionWatcher(-1),
	fWriteLock("spice agent write"),
	fHostCaps(0),
	fMaxClipboard(-1),
	fQuit(false),
	fLock("spice agent"),
	fGrabCount(0),
	fGrabNext(0),
	fRequested(VD_AGENT_CLIPBOARD_NONE),
	fPending(NULL),
	fGuestOwns(false),
	fFilesToken(0)
{
}


SpiceAgent::~SpiceAgent()
{
	fQuit = true;
	if (fFD >= 0) {
		close(fFD);
		fFD = -1;
	}
	status_t result;
	if (fReader >= 0)
		wait_for_thread(fReader, &result);
	if (fConnectionWatcher >= 0)
		wait_for_thread(fConnectionWatcher, &result);
	fWebDAV.Close();
	_CancelTransfers();
	delete fPending;
}


status_t
SpiceAgent::Start(const char* agentPort, const char* webdavPort)
{
	fFD = open(agentPort, O_RDWR | O_CLOEXEC);
	if (fFD < 0)
		return errno;

	if (webdavPort != NULL) {
		status_t status = fWebDAV.Open(webdavPort);
		if (status != B_OK) {
			syslog(LOG_WARNING, "vm_agent: %s: %s", webdavPort,
				strerror(status));
		}
	}

	fReader = spawn_thread(_ReaderEntry, "spice agent", B_NORMAL_PRIORITY,
		this);
	fConnectionWatcher = spawn_thread(_ConnectionEntry, "spice connection",
		B_LOW_PRIORITY, this);
	if (fReader < 0 || fConnectionWatcher < 0)
		return B_NO_MORE_THREADS;

	resume_thread(fReader);
	resume_thread(fConnectionWatcher);
	return B_OK;
}


status_t
SpiceAgent::_ConnectionEntry(void* self)
{
	((SpiceAgent*)self)->_WatchConnection();
	return B_OK;
}


/*!	Says hello whenever the host side connects: QEMU's agent device is
	there from the start, a SPICE server's agent when a client connects.
*/
void
SpiceAgent::_WatchConnection()
{
	uint32 connected = 0;
	if (ioctl(fFD, VIRTIO_PORT_GET_HOST_CONNECTED, &connected,
			sizeof(connected)) != 0) {
		connected = 1;
	}
	if (connected != 0)
		_AnnounceCapabilities(true);

	while (!fQuit) {
		uint32 state = connected;
		if (ioctl(fFD, VIRTIO_PORT_WAIT_HOST_CONNECTED, &state,
				sizeof(state)) != 0) {
			if (errno == B_INTERRUPTED && !fQuit)
				continue;
			break;
		}
		connected = state;
		if (connected != 0) {
			syslog(LOG_INFO, "vm_agent: the host's agent connected");
			_AnnounceCapabilities(true);
		} else {
			BAutolock locker(fLock);
			fGuestOwns = false;
			fGrabCount = 0;
		}
	}
}


status_t
SpiceAgent::_ReaderEntry(void* self)
{
	((SpiceAgent*)self)->_Reader();
	return B_OK;
}


void
SpiceAgent::_Reader()
{
	std::string stream;
	uint8 chunk[65536];

	while (!fQuit) {
		VDIChunkHeader header;
		status_t status = read_fully(fFD, &header, sizeof(header));
		if (status != B_OK) {
			if (!fQuit)
				syslog(LOG_ERR, "vm_agent: agent port: %s", strerror(status));
			break;
		}

		uint32 size = B_LENDIAN_TO_HOST_INT32(header.size);
		if (size > sizeof(chunk)) {
			syslog(LOG_ERR, "vm_agent: chunk of %" B_PRIu32 " bytes", size);
			break;
		}
		if (read_fully(fFD, chunk, size) != B_OK)
			break;
		stream.append((const char*)chunk, size);

		while (stream.size() >= sizeof(VDAgentMessage)) {
			VDAgentMessage message;
			memcpy(&message, stream.data(), sizeof(message));
			uint32 protocol = B_LENDIAN_TO_HOST_INT32(message.protocol);
			uint32 type = B_LENDIAN_TO_HOST_INT32(message.type);
			uint32 messageSize = B_LENDIAN_TO_HOST_INT32(message.size);
			if (protocol != kVDAgentProtocol || messageSize > kMaxMessageSize) {
				syslog(LOG_ERR, "vm_agent: bad message (protocol %" B_PRIu32
					", %" B_PRIu32 " bytes)", protocol, messageSize);
				stream.clear();
				break;
			}
			if (stream.size() < sizeof(message) + messageSize)
				break;

			_HandleMessage(type,
				(const uint8*)stream.data() + sizeof(message), messageSize);
			stream.erase(0, sizeof(message) + messageSize);
		}
	}
}


status_t
SpiceAgent::_Send(uint32 type, const void* data, size_t size)
{
	return _Send(type, NULL, 0, data, size);
}


/*!	Sends a message whose data is \a header followed by \a data, in chunks
	of at most kVDAgentMaxDataSize bytes.
*/
status_t
SpiceAgent::_Send(uint32 type, const void* header, size_t headerSize,
	const void* data, size_t size)
{
	VDAgentMessage message;
	message.protocol = B_HOST_TO_LENDIAN_INT32(kVDAgentProtocol);
	message.type = B_HOST_TO_LENDIAN_INT32(type);
	message.opaque = 0;
	message.size = B_HOST_TO_LENDIAN_INT32(headerSize + size);

	struct Part {
		const uint8*	data;
		size_t			size;
	} parts[] = {
		{ (const uint8*)&message, sizeof(message) },
		{ (const uint8*)header, headerSize },
		{ (const uint8*)data, size },
	};

	BAutolock locker(fWriteLock);
	if (fFD < 0)
		return B_NO_INIT;

	uint8 chunk[sizeof(VDIChunkHeader) + kVDAgentMaxDataSize];
	size_t fill = 0;
	size_t total = sizeof(message) + headerSize + size;
	size_t sent = 0;
	for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
		size_t offset = 0;
		while (offset < parts[i].size) {
			size_t room = kVDAgentMaxDataSize - fill;
			size_t copy = std::min(room, parts[i].size - offset);
			memcpy(chunk + sizeof(VDIChunkHeader) + fill,
				parts[i].data + offset, copy);
			fill += copy;
			offset += copy;
			if (fill == kVDAgentMaxDataSize || sent + fill == total) {
				VDIChunkHeader chunkHeader;
				chunkHeader.port = B_HOST_TO_LENDIAN_INT32(VDP_CLIENT_PORT);
				chunkHeader.size = B_HOST_TO_LENDIAN_INT32(fill);
				memcpy(chunk, &chunkHeader, sizeof(chunkHeader));
				status_t status = write_fully(fFD, chunk,
					sizeof(chunkHeader) + fill);
				if (status != B_OK)
					return status;
				sent += fill;
				fill = 0;
			}
		}
	}
	return B_OK;
}


void
SpiceAgent::_AnnounceCapabilities(bool request)
{
	uint32 caps = (1 << VD_AGENT_CAP_CLIPBOARD_BY_DEMAND)
		| (1 << VD_AGENT_CAP_CLIPBOARD_SELECTION)
		| (1 << VD_AGENT_CAP_GUEST_LINEEND_LF)
		| (1 << VD_AGENT_CAP_MAX_CLIPBOARD)
		| (1 << VD_AGENT_CAP_CLIPBOARD_NO_RELEASE_ON_REGRAB);
	uint32 data[2] = {
		B_HOST_TO_LENDIAN_INT32(request ? 1 : 0),
		B_HOST_TO_LENDIAN_INT32(caps)
	};
	_Send(VD_AGENT_ANNOUNCE_CAPABILITIES, data, sizeof(data));
}


bool
SpiceAgent::_HostHas(uint32 capability) const
{
	return (fHostCaps & (1 << capability)) != 0;
}


void
SpiceAgent::_HandleMessage(uint32 type, const uint8* data, uint32 size)
{
	switch (type) {
		case VD_AGENT_ANNOUNCE_CAPABILITIES:
		{
			if (size < 8)
				break;
			bool request = read_uint32(data) != 0;
			fHostCaps = read_uint32(data + 4);
			syslog(LOG_INFO, "vm_agent: host capabilities %#" B_PRIx32,
				fHostCaps);
			if (request)
				_AnnounceCapabilities(false);

			// a guest clipboard the host has not heard of
			bool announce;
			{
				BAutolock locker(fLock);
				announce = !fGuestOwns;
			}
			if (announce && !GuestClipboard::IsFromHost())
				GuestClipboardChanged();
			break;
		}

		case VD_AGENT_CLIPBOARD_GRAB:
			_HostGrabbed(data, size);
			break;
		case VD_AGENT_CLIPBOARD:
			_HostData(data, size);
			break;
		case VD_AGENT_CLIPBOARD_REQUEST:
			_HostRequests(data, size);
			break;
		case VD_AGENT_CLIPBOARD_RELEASE:
		{
			// What was copied on the host stays on the guest's clipboard.
			BAutolock locker(fLock);
			fGrabCount = 0;
			fRequested = VD_AGENT_CLIPBOARD_NONE;
			break;
		}

		case VD_AGENT_MAX_CLIPBOARD:
			if (size >= 4)
				fMaxClipboard = (int32)read_uint32(data);
			break;

		case VD_AGENT_FILE_XFER_START:
			_TransferStart(data, size);
			break;
		case VD_AGENT_FILE_XFER_DATA:
			_TransferData(data, size);
			break;
		case VD_AGENT_FILE_XFER_STATUS:
			_TransferStatus(data, size);
			break;
		case VD_AGENT_CLIENT_DISCONNECTED:
		{
			_CancelTransfers();
			BAutolock locker(fLock);
			fGuestOwns = false;
			fGrabCount = 0;
			break;
		}

		default:
			// mouse state, monitors, display config: not used
			break;
	}
}


//	#pragma mark - clipboard


/*!	Takes the selection header off a clipboard message, if both sides use
	one. Only the clipboard is shared, not X11's primary selection.
*/
bool
SpiceAgent::_TakeSelection(const uint8*& data, uint32& size, uint8& selection)
{
	selection = VD_AGENT_CLIPBOARD_SELECTION_CLIPBOARD;
	if (!_HostHas(VD_AGENT_CAP_CLIPBOARD_SELECTION))
		return true;
	if (size < 4)
		return false;
	selection = data[0];
	data += 4;
	size -= 4;
	return true;
}


void
SpiceAgent::_HostGrabbed(const uint8* data, uint32 size)
{
	uint8 selection;
	if (!_TakeSelection(data, size, selection)
		|| selection != VD_AGENT_CLIPBOARD_SELECTION_CLIPBOARD) {
		return;
	}
	// A grab has a serial number only when both sides announce
	// VD_AGENT_CAP_CLIPBOARD_GRAB_SERIAL, and vm_agent does not.

	bool files = false, text = false;
	uint32 image = VD_AGENT_CLIPBOARD_NONE;
	for (uint32 offset = 0; offset + 4 <= size; offset += 4) {
		uint32 type = read_uint32(data + offset);
		switch (type) {
			case VD_AGENT_CLIPBOARD_FILE_LIST:
				files = fWebDAV.IsOpen();
				break;
			case VD_AGENT_CLIPBOARD_UTF8_TEXT:
				text = true;
				break;
			case VD_AGENT_CLIPBOARD_IMAGE_PNG:
				image = type;
				break;
			case VD_AGENT_CLIPBOARD_IMAGE_BMP:
			case VD_AGENT_CLIPBOARD_IMAGE_TIFF:
			case VD_AGENT_CLIPBOARD_IMAGE_JPG:
				if (image == VD_AGENT_CLIPBOARD_NONE)
					image = type;
				break;
		}
	}

	BAutolock locker(fLock);
	fGuestOwns = false;
	delete fPending;
	fPending = new HostClipboard;
	fGrabCount = 0;
	fGrabNext = 0;
	if (files)
		fGrabTypes[fGrabCount++] = VD_AGENT_CLIPBOARD_FILE_LIST;
	if (text)
		fGrabTypes[fGrabCount++] = VD_AGENT_CLIPBOARD_UTF8_TEXT;
	if (image != VD_AGENT_CLIPBOARD_NONE)
		fGrabTypes[fGrabCount++] = image;

	_RequestNext();
}


/*!	Asks for the next type of the host's clipboard, or puts what arrived on
	the guest's clipboard when all have. Called with fLock held.
*/
void
SpiceAgent::_RequestNext()
{
	if (fGrabNext < fGrabCount) {
		fRequested = fGrabTypes[fGrabNext++];
		uint32 request[2];
		size_t size = 0;
		if (_HostHas(VD_AGENT_CAP_CLIPBOARD_SELECTION))
			request[size++] = B_HOST_TO_LENDIAN_INT32(
				VD_AGENT_CLIPBOARD_SELECTION_CLIPBOARD);
		request[size++] = B_HOST_TO_LENDIAN_INT32(fRequested);
		_Send(VD_AGENT_CLIPBOARD_REQUEST, request, size * sizeof(uint32));
		return;
	}

	fRequested = VD_AGENT_CLIPBOARD_NONE;
	if (fPending == NULL)
		return;
	if (fPending->hasText || fPending->hasImage || fPending->hasFiles) {
		status_t status = GuestClipboard::Put(*fPending);
		if (status != B_OK) {
			syslog(LOG_ERR, "vm_agent: could not set the clipboard: %s",
				strerror(status));
		}
	}
	delete fPending;
	fPending = NULL;
}


void
SpiceAgent::_HostData(const uint8* data, uint32 size)
{
	uint8 selection;
	if (!_TakeSelection(data, size, selection)
		|| selection != VD_AGENT_CLIPBOARD_SELECTION_CLIPBOARD || size < 4) {
		return;
	}

	uint32 type = read_uint32(data);
	data += 4;
	size -= 4;

	BAutolock locker(fLock);
	if (fPending == NULL || type != fRequested) {
		// an answer to an older grab
		return;
	}

	if (size > 0) {
		if (type == VD_AGENT_CLIPBOARD_UTF8_TEXT) {
			fPending->hasText = true;
			fPending->text.SetTo((const char*)data, size);
			// some clients send the terminating 0
			while (fPending->text.Length() > 0
				&& fPending->text[fPending->text.Length() - 1] == '\0') {
				fPending->text.Truncate(fPending->text.Length() - 1);
			}
		} else if (type == VD_AGENT_CLIPBOARD_FILE_LIST) {
			// "copy" or "cut", then the paths, each ending with a 0 byte
			const char* end = (const char*)data + size;
			const char* item = (const char*)data;
			item += strnlen(item, end - item) + 1;
			fFilePaths.MakeEmpty();
			while (item < end) {
				size_t length = strnlen(item, end - item);
				if (length > 0) {
					BString path(item, length);
					fFilePaths.Add(path);
					int32 slash = path.FindLast('/');
					fPending->fileNames.Add(path.String() + slash + 1);
				}
				item += length + 1;
			}
			if (!fFilePaths.IsEmpty()) {
				fPending->hasFiles = true;
				fPending->originator = fApplication;
				fPending->token = ++fFilesToken;
				if (!fPending->hasText) {
					// what an editor gets when pasting
					fPending->text = fPending->fileNames.Join("\n");
				}
			}
		} else if (image_mime_type(type) != NULL) {
			fPending->hasImage = true;
			fPending->imageType = image_mime_type(type);
			fPending->png.SetSize(0);
			fPending->png.Seek(0, SEEK_SET);
			fPending->png.Write(data, size);
		}
	}

	_RequestNext();
}


void
SpiceAgent::_HostRequests(const uint8* data, uint32 size)
{
	uint8 selection;
	if (!_TakeSelection(data, size, selection) || size < 4)
		return;

	uint32 type = read_uint32(data);
	if (selection != VD_AGENT_CLIPBOARD_SELECTION_CLIPBOARD
		|| GuestClipboard::IsFromHost()) {
		_SendClipboard(type, NULL, 0);
		return;
	}

	if (type == VD_AGENT_CLIPBOARD_UTF8_TEXT) {
		BString text;
		if (GuestClipboard::GetText(text) == B_OK) {
			_SendClipboard(type, text.String(), text.Length());
			return;
		}
	} else if (type == VD_AGENT_CLIPBOARD_IMAGE_PNG) {
		BMallocIO png;
		if (GuestClipboard::GetPNG(png) == B_OK) {
			_SendClipboard(type, png.Buffer(), png.BufferLength());
			return;
		}
	}

	_SendClipboard(type, NULL, 0);
}


void
SpiceAgent::_SendClipboard(uint32 type, const void* data, size_t size)
{
	if (fMaxClipboard >= 0 && size > (size_t)fMaxClipboard) {
		syslog(LOG_INFO, "vm_agent: %" B_PRIuSIZE " bytes are more than the "
			"host takes (%" B_PRId32 ")", size, fMaxClipboard);
		size = 0;
	}

	uint32 header[2];
	size_t headerSize = 0;
	if (_HostHas(VD_AGENT_CAP_CLIPBOARD_SELECTION))
		header[headerSize++] = B_HOST_TO_LENDIAN_INT32(
			VD_AGENT_CLIPBOARD_SELECTION_CLIPBOARD);
	header[headerSize++] = B_HOST_TO_LENDIAN_INT32(type);
	_Send(VD_AGENT_CLIPBOARD, header, headerSize * sizeof(uint32), data,
		size);
}


void
SpiceAgent::GuestClipboardChanged()
{
	if (GuestClipboard::IsFromHost())
		return;

	uint32 grab[4];
	size_t count = 0;
	if (_HostHas(VD_AGENT_CAP_CLIPBOARD_SELECTION))
		grab[count++] = B_HOST_TO_LENDIAN_INT32(
			VD_AGENT_CLIPBOARD_SELECTION_CLIPBOARD);
	size_t types = 0;
	if (GuestClipboard::HasText()) {
		grab[count++] = B_HOST_TO_LENDIAN_INT32(VD_AGENT_CLIPBOARD_UTF8_TEXT);
		types++;
	}
	if (GuestClipboard::HasImage()) {
		grab[count++] = B_HOST_TO_LENDIAN_INT32(VD_AGENT_CLIPBOARD_IMAGE_PNG);
		types++;
	}

	BAutolock locker(fLock);
	if (types == 0) {
		// nothing the host could use: it should stop offering the guest's
		// old clipboard
		if (fGuestOwns) {
			fGuestOwns = false;
			_Send(VD_AGENT_CLIPBOARD_RELEASE, grab,
				_HostHas(VD_AGENT_CAP_CLIPBOARD_SELECTION) ? 4 : 0);
		}
		return;
	}

	// a newer copy in the guest wins over a grab still being answered
	delete fPending;
	fPending = NULL;
	fGrabCount = 0;
	fRequested = VD_AGENT_CLIPBOARD_NONE;

	if (_Send(VD_AGENT_CLIPBOARD_GRAB, grab, count * sizeof(uint32)) == B_OK)
		fGuestOwns = true;
}


//	#pragma mark - files dropped onto the client's window


static BString
key_file_value(const BString& keyFile, const char* key)
{
	BString prefix(key);
	prefix << "=";
	int32 start = 0;
	while (start < keyFile.Length()) {
		int32 end = keyFile.FindFirst('\n', start);
		if (end < 0)
			end = keyFile.Length();
		BString line(keyFile.String() + start, end - start);
		start = end + 1;
		if (!line.StartsWith(prefix))
			continue;

		// GLib's key file escapes
		BString value;
		const char* c = line.String() + prefix.Length();
		for (; *c != '\0'; c++) {
			if (*c != '\\' || c[1] == '\0') {
				value.Append(c, 1);
				continue;
			}
			c++;
			switch (*c) {
				case 's': value << ' '; break;
				case 'n': value << '\n'; break;
				case 't': value << '\t'; break;
				case 'r': value << '\r'; break;
				default: value.Append(c, 1); break;
			}
		}
		return value;
	}
	return BString();
}


void
SpiceAgent::_SendTransferStatus(uint32 id, uint32 result)
{
	VDAgentFileXferStatusMessage status;
	status.id = B_HOST_TO_LENDIAN_INT32(id);
	status.result = B_HOST_TO_LENDIAN_INT32(result);
	_Send(VD_AGENT_FILE_XFER_STATUS, &status, sizeof(status));
}


void
SpiceAgent::_TransferStart(const uint8* data, uint32 size)
{
	if (size < sizeof(VDAgentFileXferStartMessage))
		return;
	uint32 id = read_uint32(data);
	BString keyFile((const char*)data + 4, size - 4);
	BString name = safe_name(key_file_value(keyFile, "name").String());
	uint64 fileSize = strtoull(key_file_value(keyFile, "size").String(),
		NULL, 10);

	BPath desktop;
	if (find_directory(B_DESKTOP_DIRECTORY, &desktop, true) != B_OK) {
		_SendTransferStatus(id, VD_AGENT_FILE_XFER_STATUS_ERROR);
		return;
	}

	BDirectory directory(desktop.Path());
	node_ref nodeRef;
	directory.GetNodeRef(&nodeRef);
	BVolume volume(nodeRef.device);
	if (volume.InitCheck() == B_OK && volume.FreeBytes() >= 0
		&& (uint64)volume.FreeBytes() < fileSize) {
		_SendTransferStatus(id, VD_AGENT_FILE_XFER_STATUS_NOT_ENOUGH_SPACE);
		return;
	}

	BString fileName = unique_name(directory, name.String(), false);
	BPath path(desktop.Path(), fileName.String());
	int fd = open(path.Path(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
	if (fd < 0) {
		syslog(LOG_ERR, "vm_agent: %s: %s", path.Path(), strerror(errno));
		_SendTransferStatus(id, VD_AGENT_FILE_XFER_STATUS_ERROR);
		return;
	}

	Transfer* transfer = new Transfer;
	transfer->id = id;
	transfer->fd = fd;
	transfer->path = path.Path();
	transfer->name = fileName;
	transfer->size = fileSize;
	transfer->received = 0;
	transfer->lastNotification = 0;

	{
		BAutolock locker(fLock);
		fTransfers[id] = transfer;
	}
	syslog(LOG_INFO, "vm_agent: receiving %s (%" B_PRIu64 " bytes)",
		path.Path(), fileSize);

	if (fileSize == 0) {
		_EndTransfer(transfer, true);
		return;
	}
	_SendTransferStatus(id, VD_AGENT_FILE_XFER_STATUS_CAN_SEND_DATA);
}


void
SpiceAgent::_TransferData(const uint8* data, uint32 size)
{
	if (size < sizeof(VDAgentFileXferDataMessage))
		return;

	VDAgentFileXferDataMessage header;
	memcpy(&header, data, sizeof(header));
	uint32 id = B_LENDIAN_TO_HOST_INT32(header.id);
	uint64 length = B_LENDIAN_TO_HOST_INT64(header.size);
	data += sizeof(header);
	size -= sizeof(header);
	if (length > size)
		length = size;

	Transfer* transfer;
	{
		BAutolock locker(fLock);
		std::map<uint32, Transfer*>::iterator found = fTransfers.find(id);
		if (found == fTransfers.end())
			return;
		transfer = found->second;
	}

	if (write_fully(transfer->fd, data, length) != B_OK) {
		_SendTransferStatus(id, VD_AGENT_FILE_XFER_STATUS_ERROR);
		_EndTransfer(transfer, false);
		return;
	}
	transfer->received += length;

	if (transfer->received >= transfer->size) {
		_SendTransferStatus(id, VD_AGENT_FILE_XFER_STATUS_SUCCESS);
		_EndTransfer(transfer, true);
		return;
	}

	bigtime_t now = system_time();
	if (transfer->size > 8 * 1024 * 1024
		&& now - transfer->lastNotification > 500000) {
		transfer->lastNotification = now;
		BNotification notification(B_PROGRESS_NOTIFICATION);
		notification.SetGroup(B_TRANSLATE("Virtual machine"));
		notification.SetTitle(B_TRANSLATE("Receiving from the host"));
		notification.SetContent(transfer->name);
		notification.SetMessageID(BString("vm_agent-xfer-") << id);
		notification.SetProgress((float)transfer->received / transfer->size);
		notification.Send();
	}
}


void
SpiceAgent::_TransferStatus(const uint8* data, uint32 size)
{
	if (size < sizeof(VDAgentFileXferStatusMessage))
		return;
	uint32 id = read_uint32(data);
	uint32 result = read_uint32(data + 4);
	if (result == VD_AGENT_FILE_XFER_STATUS_CAN_SEND_DATA)
		return;

	Transfer* transfer;
	{
		BAutolock locker(fLock);
		std::map<uint32, Transfer*>::iterator found = fTransfers.find(id);
		if (found == fTransfers.end())
			return;
		transfer = found->second;
	}
	// the client cancelled it, or failed
	_EndTransfer(transfer, false);
}


void
SpiceAgent::_EndTransfer(Transfer* transfer, bool success)
{
	{
		BAutolock locker(fLock);
		fTransfers.erase(transfer->id);
	}

	close(transfer->fd);

	BNotification notification(success
		? B_INFORMATION_NOTIFICATION : B_ERROR_NOTIFICATION);
	notification.SetGroup(B_TRANSLATE("Virtual machine"));
	notification.SetMessageID(BString("vm_agent-xfer-") << transfer->id);
	if (success) {
		update_mime_info(transfer->path.String(), false, true, false);
		notification.SetTitle(B_TRANSLATE("Received from the host"));
		BString content(B_TRANSLATE("%name% is on the Desktop."));
		content.ReplaceFirst("%name%", transfer->name);
		notification.SetContent(content);
		entry_ref ref;
		if (get_ref_for_path(transfer->path.String(), &ref) == B_OK)
			notification.AddOnClickRef(&ref);
		syslog(LOG_INFO, "vm_agent: received %s", transfer->path.String());
	} else {
		unlink(transfer->path.String());
		notification.SetTitle(B_TRANSLATE("Not received from the host"));
		notification.SetContent(transfer->name);
		syslog(LOG_INFO, "vm_agent: %s not received", transfer->path.String());
	}
	notification.Send();

	delete transfer;
}


void
SpiceAgent::_CancelTransfers()
{
	while (true) {
		Transfer* transfer;
		{
			BAutolock locker(fLock);
			if (fTransfers.empty())
				return;
			transfer = fTransfers.begin()->second;
		}
		_EndTransfer(transfer, false);
	}
}


//	#pragma mark - promised files


struct PasteJob {
	SpiceAgent*		agent;
	BStringList		paths;
	entry_ref		directory;
};


void
SpiceAgent::PastePromisedFiles(const BMessage* request)
{
	int64 token;
	entry_ref directory;
	if (request->FindInt64("token", &token) != B_OK
		|| request->FindRef("directory", &directory) != B_OK) {
		return;
	}

	PasteJob* job = new PasteJob;
	job->agent = this;
	job->directory = directory;
	{
		BAutolock locker(fLock);
		if (token != fFilesToken || fFilePaths.IsEmpty()) {
			delete job;
			return;
		}
		job->paths = fFilePaths;
	}

	thread_id thread = spawn_thread(_PasteEntry, "paste host files",
		B_NORMAL_PRIORITY, job);
	if (thread < 0) {
		delete job;
		return;
	}
	resume_thread(thread);
}


status_t
SpiceAgent::_PasteEntry(void* data)
{
	PasteJob* job = (PasteJob*)data;
	job->agent->_Paste(job->paths, job->directory);
	delete job;
	return B_OK;
}


struct PasteProgress {
	BString		messageID;
	BString		name;
	off_t		done;		// bytes of earlier files
	off_t		total;		// -1: unknown
	bigtime_t	lastNotification;
};


static bool
paste_progress(void* cookie, off_t bytes)
{
	PasteProgress* progress = (PasteProgress*)cookie;
	bigtime_t now = system_time();
	if (now - progress->lastNotification < 500000)
		return true;
	progress->lastNotification = now;

	BNotification notification(B_PROGRESS_NOTIFICATION);
	notification.SetGroup(B_TRANSLATE("Virtual machine"));
	notification.SetTitle(B_TRANSLATE("Copying from the host"));
	notification.SetContent(progress->name);
	notification.SetMessageID(progress->messageID);
	if (progress->total > 0)
		notification.SetProgress((float)(progress->done + bytes) / progress->total);
	else
		notification.SetProgress(-1);
	notification.Send();
	return true;
}


static status_t
fetch_entry(WebDAVChannel& webdav, const WebDAVChannel::Entry& entry,
	BDirectory& target, PasteProgress& progress, int32& count)
{
	BString name = unique_name(target, safe_name(entry.name).String(),
		entry.isFolder);

	if (entry.isFolder) {
		BDirectory folder;
		status_t status = target.CreateDirectory(name.String(), &folder);
		if (status != B_OK)
			return status;

		WebDAVChannel::Entry self;
		WebDAVChannel::EntryList children;
		status = webdav.List(entry.path.String(), self, children);
		if (status != B_OK)
			return status;
		for (int32 i = 0; i < children.CountItems(); i++) {
			status = fetch_entry(webdav, *children.ItemAt(i), folder, progress,
				count);
			if (status != B_OK)
				return status;
		}
		return B_OK;
	}

	BFile file;
	status_t status = target.CreateFile(name.String(), &file, true);
	if (status != B_OK)
		return status;

	progress.name = name;
	status = webdav.Get(entry.path.String(), file, paste_progress, &progress);
	file.Unset();

	BEntry fileEntry(&target, name.String());
	if (status != B_OK) {
		fileEntry.Remove();
		return status;
	}
	BPath path;
	if (fileEntry.GetPath(&path) == B_OK)
		update_mime_info(path.Path(), false, true, false);
	if (entry.size > 0)
		progress.done += entry.size;
	count++;
	return B_OK;
}


void
SpiceAgent::_Paste(BStringList paths, entry_ref directory)
{
	BDirectory target(&directory);
	if (target.InitCheck() != B_OK)
		return;

	PasteProgress progress;
	progress.messageID = BString("vm_agent-paste-") << system_time();
	progress.done = 0;
	progress.total = 0;
	progress.lastNotification = 0;

	// what is it, and how much?
	WebDAVChannel::EntryList entries;
	status_t status = B_OK;
	for (int32 i = 0; i < paths.CountStrings() && status == B_OK; i++) {
		WebDAVChannel::Entry* entry = new WebDAVChannel::Entry;
		WebDAVChannel::EntryList children;
		status = fWebDAV.List(paths.StringAt(i).String(), *entry, children);
		if (status != B_OK) {
			delete entry;
			break;
		}
		if (entry->isFolder || entry->size < 0)
			progress.total = -1;
		else if (progress.total >= 0)
			progress.total += entry->size;
		entries.AddItem(entry);
	}

	int32 count = 0;
	for (int32 i = 0; i < entries.CountItems() && status == B_OK; i++)
		status = fetch_entry(fWebDAV, *entries.ItemAt(i), target, progress, count);

	BNotification notification(status == B_OK
		? B_INFORMATION_NOTIFICATION : B_ERROR_NOTIFICATION);
	notification.SetGroup(B_TRANSLATE("Virtual machine"));
	notification.SetMessageID(progress.messageID);
	if (status == B_OK) {
		notification.SetTitle(B_TRANSLATE("Copied from the host"));
		BString content;
		if (paths.CountStrings() == 1) {
			int32 slash = paths.StringAt(0).FindLast('/');
			content = paths.StringAt(0).String() + slash + 1;
		} else {
			content = B_TRANSLATE("%count% items");
			content.ReplaceFirst("%count%",
				BString() << paths.CountStrings());
		}
		notification.SetContent(content);
		syslog(LOG_INFO, "vm_agent: pasted %" B_PRId32 " files from the host",
			count);
	} else {
		notification.SetTitle(B_TRANSLATE("Could not copy from the host"));
		if (status == B_DEV_NOT_READY || status == B_NO_INIT) {
			notification.SetContent(B_TRANSLATE(
				"The virtual machine's viewer is not connected."));
		} else
			notification.SetContent(strerror(status));
		syslog(LOG_ERR, "vm_agent: paste from the host: %s", strerror(status));
	}
	notification.Send();
}
