/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "DeviceTree.h"

#include <string.h>

#include <algorithm>

#include "ByteReader.h"


// the flattened device tree format (devicetree.org specification, 5)
static const uint32_t kMagic = 0xd00dfeed;
static const uint32_t kBeginNode = 1;
static const uint32_t kEndNode = 2;
static const uint32_t kProperty = 3;
static const uint32_t kNop = 4;
static const uint32_t kEnd = 9;


bool
DeviceTreeInfo::IsApple() const
{
	for (size_t i = 0; i < compatible.size(); i++) {
		if (compatible[i] == "apple,arm-platform")
			return true;
	}
	return false;
}


/*!	The strings of a property that is a list of them. */
static void
add_strings(const uint8_t* value, uint32_t length,
	std::vector<std::string>& strings)
{
	uint32_t start = 0;
	for (uint32_t i = 0; i <= length; i++) {
		// a last string without its terminator counts as well
		if (i < length && value[i] != '\0')
			continue;
		if (i > start) {
			std::string string((const char*)value + start, i - start);
			if (std::find(strings.begin(), strings.end(), string)
					== strings.end()) {
				strings.push_back(string);
			}
		}
		start = i + 1;
	}
}


bool
parse_device_tree(const uint8_t* blob, size_t size, DeviceTreeInfo& info)
{
	if (size < 40 || read_be32(blob) != kMagic)
		return false;

	uint32_t totalSize = read_be32(blob + 4);
	uint32_t structOffset = read_be32(blob + 8);
	uint32_t stringsOffset = read_be32(blob + 12);
	uint32_t stringsSize = read_be32(blob + 32);
	uint32_t structSize = read_be32(blob + 36);
	if (totalSize > size || structOffset > totalSize
		|| structSize > totalSize - structOffset
		|| stringsOffset > totalSize
		|| stringsSize > totalSize - stringsOffset) {
		return false;
	}

	const uint8_t* strings = blob + stringsOffset;
	uint32_t offset = structOffset;
	uint32_t end = structOffset + structSize;
	int depth = 0;
		// 1: in the root node
	int chosenDepth = -1;

	while (end - offset >= 4) {
		uint32_t token = read_be32(blob + offset);
		offset += 4;

		if (token == kBeginNode) {
			const uint8_t* name = blob + offset;
			uint32_t nameLength = 0;
			while (offset + nameLength < end && name[nameLength] != '\0')
				nameLength++;
			if (offset + nameLength >= end)
				return false;
			depth++;
			if (depth == 2 && nameLength == 6
				&& memcmp(name, "chosen", 6) == 0) {
				chosenDepth = depth;
			}
			offset += (nameLength + 1 + 3) & ~3u;
			if (offset > end)
				return false;
		} else if (token == kEndNode) {
			if (depth == 0)
				return false;
			if (depth == chosenDepth)
				chosenDepth = -1;
			depth--;
		} else if (token == kProperty) {
			if (end - offset < 8)
				return false;
			uint32_t length = read_be32(blob + offset);
			uint32_t nameOffset = read_be32(blob + offset + 4);
			offset += 8;
			if (length > end - offset || nameOffset >= stringsSize)
				return false;

			const char* name = (const char*)strings + nameOffset;
			size_t nameSpace = stringsSize - nameOffset;
			if (memchr(name, '\0', nameSpace) == NULL)
				return false;
			const uint8_t* value = blob + offset;

			if (depth == 1 && strcmp(name, "compatible") == 0)
				add_strings(value, length, info.compatible);
			else if (depth == chosenDepth
				&& strcmp(name, "asahi,efi-system-partition") == 0) {
				std::vector<std::string> values;
				add_strings(value, length, values);
				if (!values.empty())
					info.systemPartition = values[0];
			} else if (strcmp(name, "brcm,board-type") == 0)
				add_strings(value, length, info.boardTypes);

			uint32_t padded = (length + 3) & ~3u;
			if (padded < length || padded > end - offset) {
				// the last property may end the block unpadded
				if (length > end - offset)
					return false;
				padded = end - offset;
			}
			offset += padded;
		} else if (token == kNop) {
			continue;
		} else if (token == kEnd) {
			break;
		} else
			return false;
	}

	return depth == 0;
}
