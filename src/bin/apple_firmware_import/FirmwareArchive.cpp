/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*	The formats are the public ones: POSIX "ustar" with the pax and GNU ways
	of writing long names (IEEE 1003.1, pax), and the "new ASCII" cpio format
	(cpio(5)). Which of their features the Asahi installer uses is in its
	firmware packaging code (asahi_firmware/core.py and cpio.py, MIT): the
	tar is written by Python's tarfile with hard links (type '1') for files
	whose contents are already in the archive; the cpio gives such files the
	inode of the first one, which is the entry that has the data, and puts
	"vendorfw/" in front of every name. */


#include "FirmwareArchive.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static const uint32_t kTarBlock = 512;
static const size_t kMaxEntries = 200000;
static const uint64_t kMaxNameData = 1024 * 1024;
static const int kMaxLinkDepth = 32;


/*!	"./a//b/../c" as "a/c". Empty if the name leaves the archive's root. */
static std::string
clean_name(const std::string& name)
{
	std::vector<std::string> parts;
	size_t start = 0;
	while (start <= name.length()) {
		size_t end = name.find('/', start);
		if (end == std::string::npos)
			end = name.length();
		std::string part = name.substr(start, end - start);
		if (part == "..") {
			if (parts.empty())
				return "";
			parts.pop_back();
		} else if (!part.empty() && part != ".")
			parts.push_back(part);
		start = end + 1;
	}

	std::string result;
	for (size_t i = 0; i < parts.size(); i++) {
		if (i > 0)
			result += '/';
		result += parts[i];
	}
	return result;
}


static std::string
directory_of(const std::string& name)
{
	size_t slash = name.rfind('/');
	return slash == std::string::npos ? "" : name.substr(0, slash);
}


static std::string
field_string(const uint8_t* field, size_t length)
{
	size_t used = 0;
	while (used < length && field[used] != '\0')
		used++;
	return std::string((const char*)field, used);
}


/*!	A number of a tar header: octal digits, or binary when the first bit is
	set (GNU, for what does not fit).
*/
static bool
tar_number(const uint8_t* field, size_t length, uint64_t& _value)
{
	uint64_t value = 0;
	if ((field[0] & 0x80) != 0) {
		for (size_t i = 0; i < length; i++) {
			uint8_t byte = i == 0 ? field[i] & 0x7f : field[i];
			if ((value >> 56) != 0)
				return false;
			value = (value << 8) | byte;
		}
		_value = value;
		return true;
	}

	size_t i = 0;
	while (i < length && field[i] == ' ')
		i++;
	for (; i < length && field[i] != '\0' && field[i] != ' '; i++) {
		if (field[i] < '0' || field[i] > '7' || (value >> 61) != 0)
			return false;
		value = (value << 3) | (field[i] - '0');
	}
	_value = value;
	return true;
}


static bool
hex_number(const uint8_t* field, uint32_t& _value)
{
	uint32_t value = 0;
	for (int i = 0; i < 8; i++) {
		uint8_t c = field[i];
		uint32_t digit;
		if (c >= '0' && c <= '9')
			digit = c - '0';
		else if (c >= 'a' && c <= 'f')
			digit = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F')
			digit = c - 'A' + 10;
		else
			return false;
		value = (value << 4) | digit;
	}
	_value = value;
	return true;
}


/*!	The records of a pax extended header: "<length> <key>=<value>\n". */
static void
parse_pax(const std::vector<uint8_t>& data, std::string& path,
	std::string& linkPath, bool& haveSize, uint64_t& size)
{
	size_t offset = 0;
	while (offset < data.size()) {
		size_t length = 0;
		size_t i = offset;
		while (i < data.size() && data[i] >= '0' && data[i] <= '9'
			&& length < kMaxNameData) {
			length = length * 10 + (data[i] - '0');
			i++;
		}
		if (i >= data.size() || data[i] != ' ' || length == 0
			|| length > data.size() - offset || offset + length <= i + 1) {
			return;
		}

		// without the length, the blank and the newline
		std::string record((const char*)data.data() + i + 1,
			offset + length - (i + 1));
		if (!record.empty() && record[record.length() - 1] == '\n')
			record.erase(record.length() - 1);
		size_t equals = record.find('=');
		if (equals != std::string::npos) {
			std::string key = record.substr(0, equals);
			std::string value = record.substr(equals + 1);
			if (key == "path")
				path = value;
			else if (key == "linkpath")
				linkPath = value;
			else if (key == "size") {
				char* end;
				size = strtoull(value.c_str(), &end, 10);
				haveSize = *end == '\0' && !value.empty();
			}
		}
		offset += length;
	}
}


//	#pragma mark -


FirmwareArchive::FirmwareArchive()
	:
	fFormat("none")
{
}


bool
FirmwareArchive::Open(ByteReader& reader)
{
	fEntries.clear();
	fIndex.clear();
	fError.clear();

	uint8_t magic[6];
	if (reader.Size() < sizeof(magic)
		|| !reader.ReadAt(0, magic, sizeof(magic))) {
		return _Fail("cannot be read");
	}

	bool ok;
	if (memcmp(magic, "07070", 5) == 0)
		ok = _OpenCpio(reader);
	else
		ok = _OpenTar(reader);
	if (ok && fEntries.empty())
		return _Fail("has no files");
	return ok;
}


const FirmwareArchive::Entry*
FirmwareArchive::Find(const std::string& name) const
{
	std::map<std::string, size_t>::const_iterator found = fIndex.find(name);
	if (found == fIndex.end())
		return NULL;
	return &fEntries[found->second];
}


const FirmwareArchive::Entry*
FirmwareArchive::Resolve(const Entry& _entry) const
{
	const Entry* entry = &_entry;
	for (int depth = 0; depth < kMaxLinkDepth; depth++) {
		if (entry->link.empty())
			return entry;
		entry = Find(entry->link);
		if (entry == NULL)
			return NULL;
	}
	return NULL;
}


bool
FirmwareArchive::_Add(const std::string& name, uint64_t offset, uint64_t size,
	const std::string& link)
{
	if (name.empty())
		return true;
	if (fEntries.size() >= kMaxEntries)
		return _Fail("has too many entries");

	Entry entry;
	entry.name = name;
	entry.offset = offset;
	entry.size = size;
	entry.link = link;

	// a name that comes again replaces what was there, as on extraction
	std::map<std::string, size_t>::iterator found = fIndex.find(name);
	if (found != fIndex.end()) {
		fEntries[found->second] = entry;
		return true;
	}
	fIndex[name] = fEntries.size();
	fEntries.push_back(entry);
	return true;
}


bool
FirmwareArchive::_Fail(const char* format, ...)
{
	char buffer[256];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	fError = buffer;
	fEntries.clear();
	fIndex.clear();
	return false;
}


bool
FirmwareArchive::_OpenTar(ByteReader& reader)
{
	fFormat = "tar";
	const uint64_t total = reader.Size();
	uint64_t offset = 0;
	uint32_t headers = 0;

	// what a pax header or a GNU long name entry said about the next entry
	std::string nextName;
	std::string nextLink;
	bool haveNextSize = false;
	uint64_t nextSize = 0;

	while (offset <= total && total - offset >= kTarBlock) {
		uint8_t header[kTarBlock];
		if (!reader.ReadAt(offset, header, sizeof(header)))
			return _Fail("cannot be read at %llu", (unsigned long long)offset);

		bool empty = true;
		for (size_t i = 0; i < sizeof(header) && empty; i++)
			empty = header[i] == 0;
		if (empty) {
			// two empty blocks end an archive; so does its end
			break;
		}

		uint64_t storedSum;
		uint32_t sum = 0;
		for (size_t i = 0; i < sizeof(header); i++)
			sum += i >= 148 && i < 156 ? ' ' : header[i];
		if (!tar_number(header + 148, 8, storedSum) || storedSum != sum) {
			if (headers == 0)
				return _Fail("is neither a tar nor a cpio archive");
			return _Fail("has a damaged header at %llu",
				(unsigned long long)offset);
		}
		headers++;

		uint64_t size;
		if (!tar_number(header + 124, 12, size)) {
			return _Fail("has a damaged size at %llu",
				(unsigned long long)offset);
		}

		const char type = header[156];
		const uint64_t dataOffset = offset + kTarBlock;

		if (type == 'x' || type == 'g' || type == 'L' || type == 'K') {
			// about the next entry (or, 'g', about all: nothing we need)
			if (size > total - dataOffset || size > kMaxNameData) {
				return _Fail("has a damaged name at %llu",
					(unsigned long long)offset);
			}
			if (type != 'g') {
				std::vector<uint8_t> data(size);
				if (size > 0 && !reader.ReadAt(dataOffset, data.data(), size))
					return _Fail("cannot be read");
				if (type == 'x') {
					parse_pax(data, nextName, nextLink, haveNextSize,
						nextSize);
				} else if (type == 'L')
					nextName = field_string(data.data(), data.size());
				else
					nextLink = field_string(data.data(), data.size());
			}
			offset = dataOffset + (size + kTarBlock - 1) / kTarBlock
				* kTarBlock;
			continue;
		}

		std::string name = field_string(header, 100);
		if (memcmp(header + 257, "ustar", 5) == 0) {
			std::string prefix = field_string(header + 345, 155);
			if (!prefix.empty())
				name = prefix + "/" + name;
		}
		std::string link = field_string(header + 157, 100);
		if (!nextName.empty())
			name = nextName;
		if (!nextLink.empty())
			link = nextLink;
		if (haveNextSize)
			size = nextSize;
		nextName.clear();
		nextLink.clear();
		haveNextSize = false;

		// links, directories and devices have no data, whatever their size
		// field says
		const bool hasData = type < '1' || type > '6';
		if (hasData && size > total - dataOffset) {
			return _Fail("ends in the middle of \"%s\"", name.c_str());
		}

		name = clean_name(name);
		if (type == '0' || type == '\0' || type == '7') {
			if (!_Add(name, dataOffset, size, ""))
				return false;
		} else if (type == '1') {
			link = clean_name(link);
			if (!link.empty() && !_Add(name, 0, 0, link))
				return false;
		} else if (type == '2') {
			// relative to where the link is
			if (!link.empty() && link[0] != '/')
				link = directory_of(name) + "/" + link;
			link = clean_name(link);
			if (!link.empty() && !_Add(name, 0, 0, link))
				return false;
		}

		offset = dataOffset;
		if (hasData)
			offset += (size + kTarBlock - 1) / kTarBlock * kTarBlock;
		if (offset > total)
			break;
				// the padding of the last file may be missing
	}

	if (headers == 0)
		return _Fail("is neither a tar nor a cpio archive");
	return true;
}


bool
FirmwareArchive::_OpenCpio(ByteReader& reader)
{
	fFormat = "cpio";
	const uint64_t total = reader.Size();
	const uint32_t kHeaderSize = 110;

	struct File {
		std::string	name;
		uint64_t	offset;
		uint64_t	size;
		uint64_t	inode;
			// with the device
		std::string	link;
	};
	std::vector<File> files;
	std::map<uint64_t, size_t> inodeData;
		// the file that has an inode's data
	uint64_t offset = 0;
	bool trailer = false;

	while (true) {
		offset = (offset + 3) & ~(uint64_t)3;
		if (offset > total || total - offset < kHeaderSize)
			break;

		uint8_t header[kHeaderSize];
		if (!reader.ReadAt(offset, header, sizeof(header)))
			return _Fail("cannot be read at %llu", (unsigned long long)offset);
		if (memcmp(header, "070701", 6) != 0
			&& memcmp(header, "070702", 6) != 0) {
			return _Fail("has a damaged header at %llu",
				(unsigned long long)offset);
		}

		// inode, mode, uid, gid, links, time, size, device (2), device of
		// the node (2), length of the name, checksum
		uint32_t fields[13];
		for (int i = 0; i < 13; i++) {
			if (!hex_number(header + 6 + i * 8, fields[i])) {
				return _Fail("has a damaged header at %llu",
					(unsigned long long)offset);
			}
		}
		const uint32_t mode = fields[1];
		const uint64_t size = fields[6];
		const uint32_t nameSize = fields[11];
		if (nameSize == 0 || nameSize > 4096
			|| nameSize > total - offset - kHeaderSize) {
			return _Fail("has a damaged name at %llu",
				(unsigned long long)offset);
		}

		std::vector<uint8_t> nameData(nameSize);
		if (!reader.ReadAt(offset + kHeaderSize, nameData.data(), nameSize))
			return _Fail("cannot be read");
		std::string name = field_string(nameData.data(), nameSize);

		uint64_t dataOffset = (offset + kHeaderSize + nameSize + 3)
			& ~(uint64_t)3;
		if (name == "TRAILER!!!") {
			trailer = true;
			break;
		}
		if (dataOffset > total || size > total - dataOffset)
			return _Fail("ends in the middle of \"%s\"", name.c_str());

		name = clean_name(name);
		if (name.compare(0, 9, "vendorfw/") == 0)
			name.erase(0, 9);

		File file;
		file.name = name;
		file.offset = dataOffset;
		file.size = size;
		file.inode = ((uint64_t)((fields[7] << 16) ^ fields[8]) << 32)
			| fields[0];

		const uint32_t fileType = mode & 0170000;
		if (fileType == 0100000) {
			if (size > 0 && inodeData.find(file.inode) == inodeData.end())
				inodeData[file.inode] = files.size();
			files.push_back(file);
		} else if (fileType == 0120000 && size > 0 && size <= 4096) {
			std::vector<uint8_t> target(size);
			if (!reader.ReadAt(dataOffset, target.data(), size))
				return _Fail("cannot be read");
			std::string link = field_string(target.data(), size);
			if (!link.empty() && link[0] != '/')
				link = directory_of(name) + "/" + link;
			file.link = clean_name(link);
			if (file.link.compare(0, 9, "vendorfw/") == 0)
				file.link.erase(0, 9);
			file.size = 0;
			if (!file.link.empty())
				files.push_back(file);
		}

		if (files.size() > kMaxEntries)
			return _Fail("has too many entries");
		offset = dataOffset + size;
	}

	if (!trailer && files.empty())
		return _Fail("is neither a tar nor a cpio archive");

	// A hard link is a file without data that shares its inode with one
	// that has some (whichever comes first in the archive).
	for (size_t i = 0; i < files.size(); i++) {
		File& file = files[i];
		if (file.link.empty() && file.size == 0) {
			std::map<uint64_t, size_t>::iterator found
				= inodeData.find(file.inode);
			if (found != inodeData.end() && found->second != i)
				file.link = files[found->second].name;
		}
		if (!_Add(file.name, file.offset, file.size, file.link))
			return false;
	}
	return true;
}
