/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "apple_adt.h"

#include <string.h>


#define ADT_NAME_LENGTH		32
#define ADT_PROPERTY_HEADER	(ADT_NAME_LENGTH + 4)
#define ADT_SIZE_MASK		0x7fffffffu
#define ADT_MAX_COUNT		4096
#define ADT_MAX_DEPTH		32


AppleADT::AppleADT(const void* data, size_t size)
	:
	fData((const uint8*)data),
	fSize(size),
	fValid(false)
{
	if (fData == NULL || fSize < 8 || fSize > 0x7fffffff)
		return;
	// the whole tree has to walk without leaving the buffer
	fValid = true;
	int32 end = _SkipNode(0, 0);
	fValid = end > 0;
}


uint32
AppleADT::_Read32(int32 offset) const
{
	const uint8* p = fData + offset;
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32)p[3] << 24);
}


bool
AppleADT::_NodeHeader(int32 node, uint32* _properties, uint32* _children)
	const
{
	if (node < 0 || (size_t)node + 8 > fSize)
		return false;
	*_properties = _Read32(node);
	*_children = _Read32(node + 4);
	return *_properties <= ADT_MAX_COUNT && *_children <= ADT_MAX_COUNT;
}


int32
AppleADT::_FirstProperty(int32 node) const
{
	return node + 8;
}


//!	The property after \a property, or -1 if it does not fit.
int32
AppleADT::_NextProperty(int32 property) const
{
	if (property < 0 || (size_t)property + ADT_PROPERTY_HEADER > fSize)
		return -1;
	uint32 size = _Read32(property + ADT_NAME_LENGTH) & ADT_SIZE_MASK;
	uint64 next = (uint64)property + ADT_PROPERTY_HEADER
		+ (((uint64)size + 3) & ~(uint64)3);
	if (next > fSize)
		return -1;
	return (int32)next;
}


int32
AppleADT::_FirstChild(int32 node) const
{
	uint32 properties, children;
	if (!_NodeHeader(node, &properties, &children))
		return -1;
	int32 offset = _FirstProperty(node);
	for (uint32 i = 0; i < properties && offset >= 0; i++)
		offset = _NextProperty(offset);
	return offset;
}


//!	The offset after the node and all of its children, or -1.
int32
AppleADT::_SkipNode(int32 node, int depth) const
{
	if (!fValid || depth > ADT_MAX_DEPTH)
		return -1;
	uint32 properties, children;
	if (!_NodeHeader(node, &properties, &children))
		return -1;
	int32 offset = _FirstChild(node);
	for (uint32 i = 0; i < children && offset >= 0; i++)
		offset = _SkipNode(offset, depth + 1);
	return offset;
}


const void*
AppleADT::GetProperty(int32 node, const char* name, uint32* _size) const
{
	uint32 properties, children;
	if (!fValid || !_NodeHeader(node, &properties, &children))
		return NULL;
	size_t length = strlen(name);
	if (length >= ADT_NAME_LENGTH)
		return NULL;
	int32 property = _FirstProperty(node);
	for (uint32 i = 0; i < properties && property >= 0; i++) {
		int32 next = _NextProperty(property);
		if (next < 0)
			return NULL;
		const char* propertyName = (const char*)fData + property;
		if (strncmp(propertyName, name, ADT_NAME_LENGTH) == 0) {
			if (_size != NULL)
				*_size = _Read32(property + ADT_NAME_LENGTH) & ADT_SIZE_MASK;
			return fData + property + ADT_PROPERTY_HEADER;
		}
		property = next;
	}
	return NULL;
}


bool
AppleADT::_NameIs(int32 node, const char* name, size_t length) const
{
	uint32 size;
	const char* value = (const char*)GetProperty(node, "name", &size);
	if (value == NULL || size < length)
		return false;
	return strncmp(value, name, length) == 0
		&& (size == length || value[length] == '\0');
}


int32
AppleADT::FindNode(const char* path) const
{
	if (!fValid || path == NULL)
		return -1;
	int32 node = 0;
	while (*path == '/')
		path++;
	while (*path != '\0') {
		const char* end = strchr(path, '/');
		size_t length = end != NULL ? (size_t)(end - path) : strlen(path);

		uint32 properties, children;
		if (!_NodeHeader(node, &properties, &children))
			return -1;
		int32 child = _FirstChild(node);
		int32 found = -1;
		for (uint32 i = 0; i < children && child >= 0; i++) {
			if (_NameIs(child, path, length)) {
				found = child;
				break;
			}
			child = _SkipNode(child, 0);
		}
		if (found < 0)
			return -1;
		node = found;
		path += length;
		while (*path == '/')
			path++;
	}
	return node;
}


bool
AppleADT::GetUInt32(int32 node, const char* name, uint32* _value) const
{
	uint32 size;
	const uint8* value = (const uint8*)GetProperty(node, name, &size);
	if (value == NULL || size < 4)
		return false;
	*_value = _Read32((int32)(value - fData));
	return true;
}


bool
AppleADT::GetUInt64(int32 node, const char* name, uint64* _value) const
{
	uint32 size;
	const uint8* value = (const uint8*)GetProperty(node, name, &size);
	if (value == NULL || size < 8)
		return false;
	int32 offset = (int32)(value - fData);
	*_value = _Read32(offset) | ((uint64)_Read32(offset + 4) << 32);
	return true;
}


bool
AppleADT::GetSegmentRange(int32 node, uint32 index, adt_segment_range* _range)
	const
{
	uint32 size;
	const uint8* value = (const uint8*)GetProperty(node, "segment-ranges",
		&size);
	const uint32 entrySize = 32;
	if (value == NULL || (uint64)(index + 1) * entrySize > size)
		return false;
	int32 offset = (int32)(value - fData) + index * entrySize;
	_range->physical_address = _Read32(offset)
		| ((uint64)_Read32(offset + 4) << 32);
	_range->device_address = _Read32(offset + 8)
		| ((uint64)_Read32(offset + 12) << 32);
	_range->remap = _Read32(offset + 16) | ((uint64)_Read32(offset + 20) << 32);
	_range->size = _Read32(offset + 24);
	_range->flags = _Read32(offset + 28);
	return true;
}
