/*
 * Copyright 2001-2010, Haiku Inc. All rights reserved.
 * This file may be used under the terms of the MIT License.
 *
 * Authors:
 *		Janito V. Ferreira Filho
 */


#include "RevokeManager.h"


//#define TRACE_EXT2
#ifdef TRACE_EXT2
#	define TRACE(x...) dprintf("\33[34mext2:\33[0m " x)
#else
#	define TRACE(x...) ;
#endif


RevokeManager::RevokeManager()
	:
	fRevokeCount(0)
{
}


RevokeManager::~RevokeManager()
{
}


status_t
RevokeManager::ScanRevokeBlock(JournalRevokeHeader* revokeBlock,
	uint32 commitID, size_t limit, bool has64bits)
{
	const size_t width = has64bits ? sizeof(uint64) : sizeof(uint32);
	size_t bytes = revokeBlock->NumBytes();
	if (bytes < sizeof(JournalRevokeHeader) || bytes > limit
		|| (bytes - sizeof(JournalRevokeHeader)) % width != 0) {
		return B_BAD_DATA;
	}

	for (size_t i = sizeof(JournalRevokeHeader); i < bytes; i += width) {
		fsblock_t block = 0;
		const uint8* data = (const uint8*)revokeBlock + i;
		for (size_t j = 0; j < width; j++)
			block = (block << 8) | data[j];
		status_t status = Insert(block, commitID);
		if (status != B_OK)
			return status;
	}
	return B_OK;
}
