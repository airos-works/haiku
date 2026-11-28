/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "WebDAV.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include <algorithm>
#include <string>

#include <Autolock.h>
#include <ByteOrder.h>
#include <OS.h>


static const bigtime_t kReadTimeout = 60000000;
static const size_t kMaxFrame = 65535;


struct WebDAVChannel::Client {
	int64			id;
	std::string		buffer;
	size_t			offset;
	bool			closed;
	pthread_cond_t	condition;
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


WebDAVChannel::WebDAVChannel()
	:
	fFD(-1),
	fReader(-1),
	fWriteLock("webdav write"),
	fNextClient(0),
	fFailed(false)
{
	pthread_mutex_init(&fLock, NULL);
}


WebDAVChannel::~WebDAVChannel()
{
	Close();
	pthread_mutex_destroy(&fLock);
}


status_t
WebDAVChannel::Open(const char* devicePath)
{
	fFD = open(devicePath, O_RDWR | O_CLOEXEC);
	if (fFD < 0)
		return errno;

	// Numbers of an earlier run may still be known to the client.
	fNextClient = (int64)(system_time() & 0xffffffffLL) << 16;
	fFailed = false;

	fReader = spawn_thread(_ReaderEntry, "webdav reader", B_NORMAL_PRIORITY,
		this);
	if (fReader < 0) {
		close(fFD);
		fFD = -1;
		return fReader;
	}
	resume_thread(fReader);
	return B_OK;
}


void
WebDAVChannel::Close()
{
	if (fFD < 0)
		return;

	// closing the port ends the reader's read()
	close(fFD);
	fFD = -1;
	if (fReader >= 0) {
		status_t result;
		wait_for_thread(fReader, &result);
		fReader = -1;
	}
}


status_t
WebDAVChannel::_ReaderEntry(void* self)
{
	((WebDAVChannel*)self)->_Reader();
	return B_OK;
}


void
WebDAVChannel::_Reader()
{
	uint8* payload = (uint8*)malloc(kMaxFrame);
	while (payload != NULL) {
		uint8 header[10];
		if (read_fully(fFD, header, sizeof(header)) != B_OK)
			break;

		int64 id;
		uint16 size;
		memcpy(&id, header, sizeof(id));
		memcpy(&size, header + 8, sizeof(size));
		id = B_LENDIAN_TO_HOST_INT64(id);
		size = B_LENDIAN_TO_HOST_INT16(size);

		if (size > 0 && read_fully(fFD, payload, size) != B_OK)
			break;

		pthread_mutex_lock(&fLock);
		std::map<int64, Client*>::iterator found = fClients.find(id);
		if (found != fClients.end()) {
			Client* client = found->second;
			if (size == 0)
				client->closed = true;
			else
				client->buffer.append((const char*)payload, size);
			pthread_cond_broadcast(&client->condition);
		}
		pthread_mutex_unlock(&fLock);
	}

	free(payload);

	pthread_mutex_lock(&fLock);
	fFailed = true;
	for (std::map<int64, Client*>::iterator it = fClients.begin();
			it != fClients.end(); it++) {
		it->second->closed = true;
		pthread_cond_broadcast(&it->second->condition);
	}
	pthread_mutex_unlock(&fLock);
}


WebDAVChannel::Client*
WebDAVChannel::_NewClient()
{
	Client* client = new Client;
	client->offset = 0;
	client->closed = false;
	pthread_cond_init(&client->condition, NULL);

	pthread_mutex_lock(&fLock);
	client->id = ++fNextClient;
	fClients[client->id] = client;
	pthread_mutex_unlock(&fLock);
	return client;
}


void
WebDAVChannel::_RemoveClient(Client* client)
{
	pthread_mutex_lock(&fLock);
	bool closed = client->closed || fFailed;
	fClients.erase(client->id);
	pthread_mutex_unlock(&fLock);

	if (!closed)
		_SendFrame(client->id, NULL, 0);

	pthread_cond_destroy(&client->condition);
	delete client;
}


status_t
WebDAVChannel::_SendFrame(int64 id, const void* data, uint16 size)
{
	BAutolock locker(fWriteLock);
	if (fFD < 0)
		return B_FILE_ERROR;

	uint8 header[10];
	int64 leID = B_HOST_TO_LENDIAN_INT64(id);
	uint16 leSize = B_HOST_TO_LENDIAN_INT16(size);
	memcpy(header, &leID, sizeof(leID));
	memcpy(header + 8, &leSize, sizeof(leSize));

	// one write per frame, so frames of different clients don't mix
	uint8 frame[sizeof(header) + kMaxFrame];
	memcpy(frame, header, sizeof(header));
	if (size > 0)
		memcpy(frame + sizeof(header), data, size);
	return write_fully(fFD, frame, sizeof(header) + size);
}


status_t
WebDAVChannel::_Read(Client* client, void* buffer, size_t size,
	size_t* _read, bool exactly)
{
	uint8* bytes = (uint8*)buffer;
	size_t done = 0;

	pthread_mutex_lock(&fLock);
	while (done < size) {
		size_t available = client->buffer.size() - client->offset;
		if (available > 0) {
			size_t chunk = std::min(available, size - done);
			memcpy(bytes + done, client->buffer.data() + client->offset,
				chunk);
			client->offset += chunk;
			done += chunk;
			if (client->offset == client->buffer.size()) {
				client->buffer.clear();
				client->offset = 0;
			}
			if (!exactly)
				break;
			continue;
		}

		if (client->closed)
			break;

		struct timespec deadline;
		clock_gettime(CLOCK_REALTIME, &deadline);
		deadline.tv_sec += kReadTimeout / 1000000;
		if (pthread_cond_timedwait(&client->condition, &fLock, &deadline)
				== ETIMEDOUT) {
			pthread_mutex_unlock(&fLock);
			*_read = done;
			return B_TIMED_OUT;
		}
	}
	pthread_mutex_unlock(&fLock);

	*_read = done;
	if (exactly && done < size)
		return B_PARTIAL_READ;
	return B_OK;
}


status_t
WebDAVChannel::_ReadLine(Client* client, BString& line)
{
	line.Truncate(0);
	while (true) {
		char c;
		size_t bytesRead;
		status_t status = _Read(client, &c, 1, &bytesRead, true);
		if (status != B_OK)
			return status;
		if (c == '\n')
			break;
		if (c != '\r')
			line.Append(c, 1);
		if (line.Length() > 16384)
			return B_BAD_DATA;
	}
	return B_OK;
}


status_t
WebDAVChannel::_Exchange(const BString& request, int32& statusCode,
	BDataIO& body, ProgressFunction progress, void* cookie)
{
	statusCode = 0;
	if (fFD < 0 || fFailed)
		return B_NO_INIT;

	Client* client = _NewClient();

	status_t status = B_OK;
	for (int32 offset = 0; offset < request.Length() && status == B_OK;
			offset += kMaxFrame) {
		size_t size = std::min((size_t)(request.Length() - offset), kMaxFrame);
		status = _SendFrame(client->id, request.String() + offset, size);
	}

	BString line;
	if (status == B_OK)
		status = _ReadLine(client, line);
	if (status == B_OK) {
		// HTTP/1.1 200 OK
		int32 space = line.FindFirst(' ');
		statusCode = space > 0 ? atoi(line.String() + space + 1) : 0;
		if (statusCode == 0)
			status = B_BAD_DATA;
	}

	off_t contentLength = -1;
	bool chunked = false;
	while (status == B_OK) {
		status = _ReadLine(client, line);
		if (status != B_OK || line.IsEmpty())
			break;
		if (line.IFindFirst("content-length:") == 0)
			contentLength = strtoll(line.String() + 15, NULL, 10);
		else if (line.IFindFirst("transfer-encoding:") == 0
			&& line.IFindFirst("chunked") > 0) {
			chunked = true;
		}
	}

	// an error's explanation is not the file asked for
	BMallocIO discarded;
	BDataIO& sink = statusCode >= 200 && statusCode < 300
		? body : (BDataIO&)discarded;

	off_t total = 0;
	char buffer[16384];
	while (status == B_OK) {
		off_t wanted;
		if (chunked) {
			status = _ReadLine(client, line);
			if (status != B_OK)
				break;
			wanted = strtoll(line.String(), NULL, 16);
			if (wanted == 0) {
				// trailers end with an empty line
				while (_ReadLine(client, line) == B_OK && !line.IsEmpty())
					;
				break;
			}
		} else if (contentLength >= 0) {
			wanted = contentLength - total;
			if (wanted == 0)
				break;
		} else
			wanted = -1;

		// one chunk, the rest of the content, or everything until the
		// server closes the connection
		while (status == B_OK && (wanted < 0 || wanted > 0)) {
			size_t size = sizeof(buffer);
			if (wanted > 0 && wanted < (off_t)size)
				size = wanted;
			size_t bytesRead;
			status = _Read(client, buffer, size, &bytesRead, wanted >= 0);
			if (bytesRead > 0) {
				ssize_t written = sink.Write(buffer, bytesRead);
				if (written < 0)
					status = written;
				else if ((size_t)written != bytesRead)
					status = B_IO_ERROR;
				total += bytesRead;
				if (wanted > 0)
					wanted -= bytesRead;
				if (progress != NULL && !progress(cookie, total))
					status = B_CANCELED;
			}
			if (wanted < 0 && bytesRead == 0)
				break;
		}
		if (wanted < 0)
			break;
		if (chunked && status == B_OK)
			status = _ReadLine(client, line);
				// the line break after a chunk
		if (!chunked)
			break;
	}

	_RemoveClient(client);
	return status;
}


BString
WebDAVChannel::EncodePath(const char* path)
{
	static const char* kHex = "0123456789ABCDEF";
	BString encoded;
	for (const uint8* c = (const uint8*)path; *c != '\0'; c++) {
		if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z')
			|| (*c >= '0' && *c <= '9') || strchr("/-._~", *c) != NULL) {
			encoded.Append((const char*)c, 1);
		} else {
			char escaped[4] = { '%', kHex[*c >> 4], kHex[*c & 15], 0 };
			encoded.Append(escaped);
		}
	}
	return encoded;
}


BString
WebDAVChannel::DecodePath(const char* path)
{
	BString decoded;
	for (const char* c = path; *c != '\0'; c++) {
		if (*c == '%' && isxdigit(c[1]) && isxdigit(c[2])) {
			char hex[3] = { c[1], c[2], 0 };
			char byte = (char)strtol(hex, NULL, 16);
			decoded.Append(&byte, 1);
			c += 2;
		} else
			decoded.Append(c, 1);
	}
	return decoded;
}


//	#pragma mark - PROPFIND


/*!	Finds the next element named \a name, with any namespace prefix, from
	\a from on. Returns the start of its content and sets \a _contentEnd and
	\a _end (behind the closing tag); an empty element has no content.
*/
static int32
find_element(const BString& xml, const char* name, int32 from,
	int32* _contentEnd, int32* _end)
{
	int32 nameLength = strlen(name);
	while ((from = xml.FindFirst('<', from)) >= 0) {
		int32 start = from + 1;
		if (xml[start] == '/' || xml[start] == '?' || xml[start] == '!') {
			from = start;
			continue;
		}
		int32 tagEnd = xml.FindFirst('>', start);
		if (tagEnd < 0)
			return -1;

		// the tag's name, without a prefix
		int32 nameEnd = start;
		while (nameEnd < tagEnd && !isspace(xml[nameEnd]) && xml[nameEnd] != '/')
			nameEnd++;
		int32 local = start;
		for (int32 i = start; i < nameEnd; i++) {
			if (xml[i] == ':')
				local = i + 1;
		}
		if (nameEnd - local != nameLength
			|| strncmp(xml.String() + local, name, nameLength) != 0) {
			from = tagEnd;
			continue;
		}

		if (xml[tagEnd - 1] == '/') {
			// <name/>
			*_contentEnd = tagEnd + 1;
			*_end = tagEnd + 1;
			return tagEnd + 1;
		}

		// the closing tag, with the same prefix
		BString closing("</");
		closing.Append(xml.String() + start, nameEnd - start);
		int32 close = xml.FindFirst(closing, tagEnd);
		if (close < 0)
			return -1;
		*_contentEnd = close;
		*_end = xml.FindFirst('>', close) + 1;
		return tagEnd + 1;
	}
	return -1;
}


status_t
WebDAVChannel::List(const char* path, Entry& self, EntryList& children)
{
	BString body("<?xml version=\"1.0\" encoding=\"utf-8\"?>"
		"<D:propfind xmlns:D=\"DAV:\"><D:prop>"
		"<D:resourcetype/><D:getcontentlength/>"
		"</D:prop></D:propfind>");

	BString request;
	request.SetToFormat("PROPFIND %s HTTP/1.1\r\n"
		"Host: localhost\r\n"
		"Connection: close\r\n"
		"Depth: 1\r\n"
		"Content-Type: application/xml; charset=utf-8\r\n"
		"Content-Length: %" B_PRId32 "\r\n\r\n",
		EncodePath(path).String(), body.Length());
	request << body;

	BMallocIO output;
	int32 statusCode;
	status_t status = _Exchange(request, statusCode, output, NULL, NULL);
	if (status != B_OK)
		return status;
	if (statusCode == 404)
		return B_ENTRY_NOT_FOUND;
	if (statusCode != 207) {
		syslog(LOG_WARNING, "vm_agent: PROPFIND %s: HTTP %" B_PRId32, path,
			statusCode);
		return B_ERROR;
	}

	BString xml((const char*)output.Buffer(), output.BufferLength());
	BString selfPath(path);
	if (selfPath.EndsWith("/"))
		selfPath.Truncate(selfPath.Length() - 1);

	bool foundSelf = false;
	int32 from = 0;
	int32 contentEnd, end;
	int32 start;
	while ((start = find_element(xml, "response", from, &contentEnd, &end))
			>= 0) {
		BString response(xml.String() + start, contentEnd - start);
		from = end;

		int32 hrefEnd, hrefElementEnd;
		int32 href = find_element(response, "href", 0, &hrefEnd,
			&hrefElementEnd);
		if (href < 0)
			continue;
		BString entryPath(response.String() + href, hrefEnd - href);
		entryPath.Trim();
		// an absolute URL: keep the path
		int32 scheme = entryPath.FindFirst("://");
		if (scheme >= 0) {
			int32 slash = entryPath.FindFirst('/', scheme + 3);
			entryPath.Remove(0, slash >= 0 ? slash : entryPath.Length());
		}
		entryPath = DecodePath(entryPath);

		Entry* entry = new Entry;
		entry->isFolder = find_element(response, "collection", 0, &hrefEnd,
			&hrefElementEnd) >= 0;
		entry->size = -1;
		int32 lengthEnd, lengthElementEnd;
		int32 length = find_element(response, "getcontentlength", 0,
			&lengthEnd, &lengthElementEnd);
		if (length >= 0 && lengthEnd > length)
			entry->size = strtoll(response.String() + length, NULL, 10);

		if (entryPath.EndsWith("/"))
			entryPath.Truncate(entryPath.Length() - 1);
		entry->path = entryPath;
		int32 slash = entryPath.FindLast('/');
		entry->name = entryPath.String() + slash + 1;

		if (entryPath == selfPath) {
			self = *entry;
			delete entry;
			foundSelf = true;
		} else
			children.AddItem(entry);
	}

	if (!foundSelf) {
		self.path = selfPath;
		int32 slash = selfPath.FindLast('/');
		self.name = selfPath.String() + slash + 1;
		self.isFolder = !children.IsEmpty();
		self.size = -1;
	}
	return B_OK;
}


status_t
WebDAVChannel::Get(const char* path, BDataIO& output,
	ProgressFunction progress, void* cookie)
{
	BString request;
	request.SetToFormat("GET %s HTTP/1.1\r\n"
		"Host: localhost\r\n"
		"Connection: close\r\n\r\n", EncodePath(path).String());

	int32 statusCode;
	status_t status = _Exchange(request, statusCode, output, progress,
		cookie);
	if (status != B_OK)
		return status;
	if (statusCode == 404)
		return B_ENTRY_NOT_FOUND;
	if (statusCode != 200) {
		syslog(LOG_WARNING, "vm_agent: GET %s: HTTP %" B_PRId32, path,
			statusCode);
		return B_ERROR;
	}
	return B_OK;
}
