/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _APPLE_AGX_H
#define _APPLE_AGX_H


/*!	/dev/graphics/apple_agx/0, the GPU of Apple's M1 (AGX G13G, firmware
	13.5) while its driver is brought up: no rendering yet. read() gives a
	report in text; the requests below are for the lab's tool (agx_tool).
*/


#include <Drivers.h>


enum {
	APPLE_AGX_GET_BLOB = B_DEVICE_OP_CODES_END + 0x4147,
		// apple_agx_blob: a copy of one of the init data's blobs
	APPLE_AGX_KICK,
		// no argument: rings the firmware's "kick" doorbell
	APPLE_AGX_DEVICE_CONTROL,
		// apple_agx_device_control: one device control command, waited for
	APPLE_AGX_ALLOCATION_TEST,
		// apple_agx_allocation_test: the GPU's memory scheme under load
		// (16 KiB aligned contiguous runs, one per buffer), nothing mapped
};

enum {
	APPLE_AGX_BLOB_M1N1_HWDATA_A = 0,	// m1n1's, as it was in reserved memory
	APPLE_AGX_BLOB_M1N1_HWDATA_B,
	APPLE_AGX_BLOB_M1N1_GLOBALS,
	APPLE_AGX_BLOB_HWDATA_A,			// the driver's
	APPLE_AGX_BLOB_HWDATA_B,
	APPLE_AGX_BLOB_GLOBALS,
	APPLE_AGX_BLOB_COUNT
};

typedef struct apple_agx_blob {
	uint32	which;
	uint32	size;		// in: the buffer's, out: the blob's
	void*	buffer;
} apple_agx_blob;

typedef struct apple_agx_device_control {
	uint32	type;		// AGX_DC_* of the firmware: only those the driver
						// knows to be harmless are taken
	uint32	result;		// out: microseconds until the firmware took it
} apple_agx_device_control;


typedef struct apple_agx_allocation_test {
	uint64	live_bytes;		// in: kept allocated, in mixed sizes
	uint32	seconds;		// in: of allocating and freeing
	uint32	seed;			// in
	uint64	allocations;	// out
	uint64	frees;
	uint64	failures;
	uint64	misaligned;		// not 16 KiB aligned or not contiguous
	uint64	bytes;			// allocated in all
	uint64	peak_bytes;		// most allocated at once
	uint32	max_us;			// the slowest allocation
	uint32	mean_us;
	uint32	over_1ms;		// allocations that took 1 ms or more
	uint32	largest;		// the largest size tried, bytes
} apple_agx_allocation_test;


#endif	// _APPLE_AGX_H
