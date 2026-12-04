/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _APPLE_AVD_H
#define _APPLE_AVD_H


#include <Drivers.h>
#include <OS.h>


/*!	The video decoder (AVD) of Apple's M1 ("apple,t8103-avd"), for the
	program that parses the stream: /dev/video/apple_avd/0.

	The block is a Cortex-M3 in front of fixed-function decode pipes. The
	driver does not start the Cortex-M3 (no firmware at all): the program
	builds a picture's instruction words itself, the driver writes them
	into the pipe's instruction register, starts the post-processing pipe
	and polls the status register until the picture is through
	(m1imac/state/avd-plan.md).

	Everything the pipes read and write is in buffers this driver hands
	out: a buffer is mapped into the calling team and into the block's
	IOMMU (DART), at a device address the driver chooses, below 4 GiB. The
	device sees nothing else, so wrong words fault in the DART instead of
	reaching other memory. The CPU cache is not coherent with the block:
	the program cleans what it wrote and invalidates what it is about to
	read (APPLE_AVD_SYNC). Buffers go away with the file descriptor.

	Several file descriptors may use it (a player opens a file twice, up
	to APPLE_AVD_MAX_CLIENTS at once); one picture runs at a time, the
	others wait. Each file descriptor has an IOMMU address space of its
	own, holding only its buffers (and the instruction FIFO the driver
	keeps for it), and its pictures run with that space selected: the
	device addresses in its words reach its own memory or fault, never
	another descriptor's, which may well be mapped at the same device
	addresses in its own space. The block is powered from the first
	open() to the last close(). A picture that does not finish within the
	timeout resets the block (power cycle, IOMMU registers set up again,
	every buffer where it was); the call returns B_TIMED_OUT.

	On unless /boot/home/config/settings/kernel/drivers/apple_avd says
	"enable false".
*/


#define APPLE_AVD_DEVICE_PATH		"/dev/video/apple_avd/0"
#define APPLE_AVD_MAX_BUFFERS		512
#define APPLE_AVD_MAX_WORDS			65536
#define APPLE_AVD_MAX_CLIENTS		16

enum {
	APPLE_AVD_GET_INFO = B_DEVICE_OP_CODES_END + 0x4156,
	APPLE_AVD_ALLOCATE,
	APPLE_AVD_FREE,
	APPLE_AVD_SYNC,
	APPLE_AVD_DECODE
};

struct apple_avd_info {
	uint32		revision;		// 3: the M1 (t8103) kind
	uint32		status;			// the status register now
	uint32		decodes;		// since open
	uint32		timeouts;
	uint32		resets;
	uint32		buffers;
	uint64		buffer_bytes;
	bigtime_t	busy_time;		// pipe time of all decodes since open
};

struct apple_avd_allocate {
	uint64		size;			// in: bytes; out: rounded up to 16 KiB
	uint32		buffer;			// out: its number
	area_id		area;			// out: in the caller's team
	void*		address;		// out: where it is mapped there
	uint32		device_address;	// out: the block's address of it
};

#define APPLE_AVD_SYNC_FOR_DEVICE	1	// the CPU wrote it: clean the cache
#define APPLE_AVD_SYNC_FOR_CPU		2	// the CPU is to read it: invalidate

struct apple_avd_sync {
	uint32		buffer;
	uint32		direction;
	uint64		offset;
	uint64		size;
};

enum {
	APPLE_AVD_PIPE_HEVC = 0,
	APPLE_AVD_PIPE_H264 = 1,
	APPLE_AVD_PIPE_VP9 = 2
};

/*!	One picture (or one slice of it): \a words go to the pipe's
	instruction register in order, then the driver starts the
	post-processing pipe (\a submits times: HEVC and VP9 want it once
	for each tile) and waits for both to finish. \a status is the status
	register when the pipe was through (bits 22 and 23 set), or when the
	timeout struck. A caller that knows no \a submits (a shorter structure) gets
	one.
*/
struct apple_avd_decode {
	uint32			pipe;
	uint32			count;
	const uint32*	words;
	bigtime_t		timeout;	// 0: 200 ms
	uint32			status;		// out
	uint32			pipe_time;	// out: microseconds from start to done
	uint32			submits;	// 0 or 1: once
};

#define APPLE_AVD_MAX_SUBMITS		1024


#endif	// _APPLE_AVD_H
