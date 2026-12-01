/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef GPT_TABLE_H
#define GPT_TABLE_H


#include <stdint.h>

#include <string>
#include <vector>

#include "ByteReader.h"


struct GptPartition {
	std::string	type;
		// GUIDs as text, lower case: 8-4-4-4-12
	std::string	id;
	uint64_t	offset;
		// in bytes
	uint64_t	size;

	bool IsSystemPartition() const;
};


/*!	Reads the GUID partition table of a disk with blocks of \a blockSize
	bytes. False if there is none (for that block size).
*/
bool read_gpt(ByteReader& disk, uint32_t blockSize,
	std::vector<GptPartition>& partitions);

std::string guid_to_string(const uint8_t* guid);

/*!	Whether two GUIDs given as text are the same one. */
bool same_guid(const std::string& a, const std::string& b);


#endif	// GPT_TABLE_H
