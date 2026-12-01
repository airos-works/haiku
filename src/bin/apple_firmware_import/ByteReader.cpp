/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ByteReader.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>


static const size_t kChunkSize = 1024 * 1024;
	// a multiple of every block size there is


FileReader::FileReader(int fd, uint32_t blockSize, uint64_t size)
	:
	fFD(fd),
	fBlockSize(blockSize == 0 ? 1 : blockSize),
	fSize(size)
{
}


bool
FileReader::ReadAt(uint64_t offset, void* _buffer, size_t size)
{
	uint8_t* buffer = (uint8_t*)_buffer;
	if (offset > fSize || size > fSize - offset)
		return false;
	if (size == 0)
		return true;

	if (fBlockSize == 1
		|| (offset % fBlockSize == 0 && size % fBlockSize == 0)) {
		return _Read(offset, buffer, size);
	}

	// Whole blocks only: what is in front of and behind the request goes
	// through a buffer.
	uint8_t* block = (uint8_t*)malloc(fBlockSize);
	if (block == NULL)
		return false;

	bool ok = true;
	uint32_t inBlock = offset % fBlockSize;
	if (inBlock != 0) {
		size_t part = fBlockSize - inBlock;
		if (part > size)
			part = size;
		ok = _Read(offset - inBlock, block, fBlockSize);
		if (ok)
			memcpy(buffer, block + inBlock, part);
		offset += part;
		buffer += part;
		size -= part;
	}

	size_t whole = size - size % fBlockSize;
	if (ok && whole > 0) {
		ok = _Read(offset, buffer, whole);
		offset += whole;
		buffer += whole;
		size -= whole;
	}

	if (ok && size > 0) {
		ok = _Read(offset, block, fBlockSize);
		if (ok)
			memcpy(buffer, block, size);
	}

	free(block);
	return ok;
}


bool
FileReader::_Read(uint64_t offset, void* _buffer, size_t size)
{
	uint8_t* buffer = (uint8_t*)_buffer;
	while (size > 0) {
		size_t chunk = size > kChunkSize ? kChunkSize : size;
		ssize_t bytesRead = pread(fFD, buffer, chunk, (off_t)offset);
		if (bytesRead < 0 && errno == EINTR)
			continue;
		if (bytesRead <= 0)
			return false;
		if (fBlockSize > 1 && bytesRead % fBlockSize != 0) {
			// a device gave part of a block: the end of it
			return false;
		}
		offset += bytesRead;
		buffer += bytesRead;
		size -= bytesRead;
	}
	return true;
}


//	#pragma mark -


SubReader::SubReader(ByteReader& parent, uint64_t offset, uint64_t size)
	:
	fParent(parent),
	fOffset(offset),
	fSize(size)
{
}


bool
SubReader::ReadAt(uint64_t offset, void* buffer, size_t size)
{
	if (offset > fSize || size > fSize - offset)
		return false;
	return fParent.ReadAt(fOffset + offset, buffer, size);
}


//	#pragma mark -


MemoryReader::MemoryReader(const void* data, size_t size)
	:
	fData((const uint8_t*)data),
	fSize(size)
{
}


bool
MemoryReader::ReadAt(uint64_t offset, void* buffer, size_t size)
{
	if (offset > fSize || size > fSize - offset)
		return false;
	if (size > 0)
		memcpy(buffer, fData + offset, size);
	return true;
}


//	#pragma mark -


uint32_t
crc32_of(const void* _data, size_t size, uint32_t crc)
{
	static uint32_t sTable[256];
	static bool sTableReady = false;
	if (!sTableReady) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t value = i;
			for (int bit = 0; bit < 8; bit++)
				value = (value >> 1) ^ ((value & 1) != 0 ? 0xedb88320 : 0);
			sTable[i] = value;
		}
		sTableReady = true;
	}

	const uint8_t* data = (const uint8_t*)_data;
	crc = ~crc;
	for (size_t i = 0; i < size; i++)
		crc = sTable[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
	return ~crc;
}
