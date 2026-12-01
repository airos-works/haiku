/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_NVME_TRIM_CHECK_H
#define APPLE_NVME_TRIM_CHECK_H


#include <stdint.h>


/*!	Whether \a blocks blocks from \a lba lie inside the blocks that may be
	written, \a first to \a last (both included): a trim is a write, and the
	driver's settings may narrow writing to one partition. No blocks at all
	are always allowed. Without wrapping for any input.
*/
static inline bool
apple_nvme_trim_writable(uint64_t lba, uint64_t blocks, uint64_t first,
	uint64_t last)
{
	if (blocks == 0)
		return true;
	if (lba < first || lba > last)
		return false;
	return blocks - 1 <= last - lba;
}


/*!	A range of the controller's Dataset Management command (16 bytes,
	little endian): attributes, length in blocks, first block.
*/
struct apple_nvme_dsm_range {
	uint32_t	attributes;
	uint32_t	length;
	uint64_t	starting_lba;
} __attribute__((packed));


#endif	// APPLE_NVME_TRIM_CHECK_H
