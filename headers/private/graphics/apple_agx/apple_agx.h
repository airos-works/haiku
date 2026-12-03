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
	APPLE_AGX_REPLAY,
		// apple_agx_replay: one render command of a capture (Mesa's
		// buffers and asahi UAPI command buffer, agx_capture.h) run in a VM
		// of its own, as often as asked; the kernel test of milestone 2
	APPLE_AGX_INJECT,
		// apple_agx_inject: a deliberate failure in a coming submission of
		// a client (only with "lab_faults true" in the driver's settings)
	APPLE_AGX_FRAGMENT,
		// apple_agx_fragment: free memory cut into runs of 16 KiB at most
		// and kept so, or given back (bytes 0; "lab_faults true" too)
};

typedef struct apple_agx_fragment {
	uint64	bytes;		// in: how much free memory to cut (0: give back)
	uint64	held;		// out: what the driver keeps of it
} apple_agx_fragment;

enum {
	APPLE_AGX_ALLOCATION_CONTIGUOUS = 0,
		// one physically contiguous run per allocation (create_area_etc())
	APPLE_AGX_ALLOCATION_RUNS,
		// what buffer objects are made of: 16 KiB aligned runs
};

enum {
	APPLE_AGX_INJECT_NONE = 0,
	APPLE_AGX_INJECT_TIMEOUT,
		// the vertex stream of a render at an unmapped address: with soft
		// faults (fault_control 0xb, the default) the GPU reads zeros and
		// the firmware times the job out after about 6 s; with
		// "fault_control 0" in the settings the GPU faults at once
	APPLE_AGX_INJECT_CRASH,
		// a work item at an unmapped address of the firmware's own half of
		// the GPU's address space: the firmware crashes reading it
};

typedef struct apple_agx_inject {
	uint32	kind;		// APPLE_AGX_INJECT_*
	int32	team;		// only a submission of this team (-1: anyone's)
	uint32	delay_jobs;	// after this many more submissions
	uint32	injected;	// out: how many were injected since the start
} apple_agx_inject;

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
	uint32	mode;			// in: APPLE_AGX_ALLOCATION_*
	uint64	pieces;			// out: runs the allocations were made of
} apple_agx_allocation_test;



/*!	A buffer of a replayed capture: its bytes before the render, and where
	the driver copies them after the last run (when "result" is set).
*/
typedef struct apple_agx_replay_bo {
	uint32		handle;
	uint32		flags;			// DRM_ASAHI_GEM_*
	uint64		size;			// a multiple of 16 KiB
	const void*	data;
	void*		result;
} apple_agx_replay_bo;

typedef struct apple_agx_replay_bind {
	uint64		address;		// GPU virtual address
	uint64		range;
	uint64		offset;			// into the buffer
	uint32		handle;
	uint32		flags;			// DRM_ASAHI_BIND_READ, _WRITE
} apple_agx_replay_bind;

enum {
	APPLE_AGX_REPLAY_FAULT = 0x1,
		// a deliberate GPU fault: the vertex stream at an unmapped address
	APPLE_AGX_REPLAY_DUMP = 0x2,
		// the firmware structures of the first run into dump/dump_size
	APPLE_AGX_REPLAY_DRY = 0x4,
		// the structures are built (and dumped), nothing is submitted
};

typedef struct apple_agx_replay {
	// in
	uint64		kernel_start;	// the VM's range for the driver's objects
	uint64		kernel_end;		// (drm_asahi_vm_create)
	uint64		usc_exec_base;	// drm_asahi_queue_create
	uint32		bo_count;
	uint32		bind_count;
	const apple_agx_replay_bo* bos;
	const apple_agx_replay_bind* binds;
	const void*	cmdbuf;			// asahi UAPI commands (asahi_drm.h)
	uint32		cmdbuf_size;
	uint32		iterations;
	uint32		flags;
	uint32		check_handle;	// the buffer hashed after every run
	void*		dump;
	uint32		dump_size;		// in: the buffer's, out: what was written
	// out
	uint32		completed;
	uint32		failed;
	uint32		hash_changes;	// runs whose check buffer differed from
								// the first run's
	uint32		first_hash;		// FNV-1a of the check buffer
	uint32		vm_slot;
	uint32		event_slots[2];	// vertex, fragment
	uint32		stamps_before[2];
	uint32		stamps_after[2];
	uint64		total_us;
	uint32		min_us;
	uint32		max_us;
	uint32		fault_count;
	uint64		fault_info;		// the last fault's register
	uint32		objects_before;	// the driver's GPU objects, before the VM
	uint32		objects_after;	// and after it was torn down
	uint32		tables_before;	// UAT table pages
	uint32		tables_after;
	char		error[128];
} apple_agx_replay;


#endif	// _APPLE_AGX_H
