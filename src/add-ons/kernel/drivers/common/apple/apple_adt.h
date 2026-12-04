/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_ADT_H
#define APPLE_ADT_H


/*!	Apple's own device tree (the "ADT"), the one iBoot hands to the next
	stage: m1n1 leaves it in memory and names it in the flattened device
	tree's /reserved-memory (a "phram" node labelled "adt"). It knows what
	the flattened tree does not carry: where iBoot put a coprocessor's
	firmware ("segment-ranges" of its "iop-*-nub"), the page tables it
	built for a DART ("l2-tt-0").

	The format (m1n1's adt.h): a node is two 32 bit counts, of its
	properties and of its children, then the properties, then the children.
	A property is a name of 32 bytes, a 32 bit size (the top bit a flag),
	and the value, padded to four bytes. Read only, every access checked
	against the size. No kernel calls: it is tried on the build host too.
*/


#include <SupportDefs.h>


struct adt_segment_range {
	uint64	physical_address;
	uint64	device_address;
		// what the coprocessor uses without its address remap
	uint64	remap;
		// what it uses: for code, the physical address; for data, the
		// coprocessor's window (0xf00000000), which its DART sees in the
		// low 32 bits
	uint32	size;
	uint32	flags;
};


class AppleADT {
public:
								AppleADT(const void* data, size_t size);

			bool				IsValid() const { return fValid; }

	/*!	The node at \a path ("/arm-io/dcpext/iop-dcpext-nub": names of
		children of the root, as their "name" property has them), or -1.
	*/
			int32				FindNode(const char* path) const;

	/*!	A property's value and size, or NULL. */
			const void*			GetProperty(int32 node, const char* name,
									uint32* _size) const;
			bool				GetUInt32(int32 node, const char* name,
									uint32* _value) const;
			bool				GetUInt64(int32 node, const char* name,
									uint64* _value) const;

	/*!	The \a index-th entry of a node's "segment-ranges". */
			bool				GetSegmentRange(int32 node, uint32 index,
									adt_segment_range* _range) const;

private:
			bool				_NodeHeader(int32 node, uint32* _properties,
									uint32* _children) const;
			int32				_FirstProperty(int32 node) const;
			int32				_NextProperty(int32 property) const;
			int32				_FirstChild(int32 node) const;
			int32				_SkipNode(int32 node, int depth) const;
			bool				_NameIs(int32 node, const char* name,
									size_t length) const;
			uint32				_Read32(int32 offset) const;

			const uint8*		fData;
			size_t				fSize;
			bool				fValid;
};


#endif	// APPLE_ADT_H
