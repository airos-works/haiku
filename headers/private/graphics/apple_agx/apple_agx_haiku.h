/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _APPLE_AGX_HAIKU_H
#define _APPLE_AGX_HAIKU_H


/*	The interface of the M1's GPU driver (apple_agx) to user land: Linux's
	asahi UAPI (asahi_drm.h, the one in mainline Linux since 6.16) and the
	generic DRM requests Mesa's asahi driver uses (drm.h), with their
	structures unchanged, behind Haiku ioctl op codes APPLE_AGX_HAIKU_OP(nr),
	nr being the Linux DRM ioctl number: the driver's own requests are
	0x40-0x4a (DRM_COMMAND_BASE + DRM_ASAHI_*), the generic ones keep their
	numbers. The length argument of ioctl() is the size of the structure the
	request names (IOCPARM_LEN() of the Linux request code); that many bytes
	are copied in, zero-extended to the driver's structure, and copied back
	out, as drm_ioctl() does. Haiku-only requests use nr 0xe0-0xef.

	The same scheme as the Adreno driver's (adreno_haiku.h); Mesa's stand-in
	for libdrm sends
		ioctl(fd, APPLE_AGX_HAIKU_OP(request & 0xff), arg, IOCPARM_LEN(request))

	Differences from Linux, all where Haiku has no equivalent:
	- No mmap(): APPLE_AGX_HAIKU_NR_MAP_BO clones a buffer into the caller,
	  and DRM_ASAHI_GEM_MMAP_OFFSET returns 0.
	- No PRIME (buffers as file descriptors) and no sync files: sync objects
	  live in the open file only.
	- Buffers are physically contiguous (the GPU's pages are 16 KiB, the
	  CPU's 4 KiB); a buffer's size is rounded up to 16 KiB.
	- User time stamps (drm_asahi_timestamps, for timer queries) are not
	  written: their handles are ignored.
	- A team that dies or closes the device has its jobs finished by the
	  GPU, then everything of it taken down (VMs, queues, buffers, sync
	  objects).

	The device is published only when the driver is switched on (the
	driver's settings, "enable true") and the GPU's firmware runs; a
	crashed firmware makes every request fail with ENODEV, so that OpenGL
	falls back to software at the next start. */


#include <SupportDefs.h>


#define APPLE_AGX_HAIKU_DEVICE_PATH			"/dev/graphics/apple_agx/0"
#define APPLE_AGX_HAIKU_DEVICE_ENV			"HAIKU_AGX_DEVICE"

// 'A' 'G' 'X' nn
#define APPLE_AGX_HAIKU_OP_BASE				0x41475800u
#define APPLE_AGX_HAIKU_OP(nr)				(APPLE_AGX_HAIKU_OP_BASE | ((nr) & 0xffu))
#define APPLE_AGX_HAIKU_OP_NR(op)			((op) & 0xffu)
#define APPLE_AGX_HAIKU_IS_OP(op)			(((op) & 0xffffff00u) == APPLE_AGX_HAIKU_OP_BASE)

// generic DRM ioctls the driver answers (drm.h numbers and structures)
#define APPLE_AGX_HAIKU_NR_VERSION				0x00	// struct drm_version
#define APPLE_AGX_HAIKU_NR_GEM_CLOSE			0x09	// struct drm_gem_close
#define APPLE_AGX_HAIKU_NR_GET_CAP				0x0c	// struct drm_get_cap
#define APPLE_AGX_HAIKU_NR_SYNCOBJ_CREATE		0xbf
#define APPLE_AGX_HAIKU_NR_SYNCOBJ_DESTROY		0xc0
#define APPLE_AGX_HAIKU_NR_SYNCOBJ_WAIT			0xc3
#define APPLE_AGX_HAIKU_NR_SYNCOBJ_RESET		0xc4
#define APPLE_AGX_HAIKU_NR_SYNCOBJ_SIGNAL		0xc5
#define APPLE_AGX_HAIKU_NR_SYNCOBJ_TIMELINE_WAIT 0xca
#define APPLE_AGX_HAIKU_NR_SYNCOBJ_QUERY		0xcb
#define APPLE_AGX_HAIKU_NR_SYNCOBJ_TRANSFER		0xcc
#define APPLE_AGX_HAIKU_NR_SYNCOBJ_TIMELINE_SIGNAL 0xcd

// the driver's own (asahi_drm.h: DRM_COMMAND_BASE 0x40 + DRM_ASAHI_*)
#define APPLE_AGX_HAIKU_NR_ASAHI_FIRST			0x40	// DRM_ASAHI_GET_PARAMS
#define APPLE_AGX_HAIKU_NR_ASAHI_LAST			0x4a	// DRM_ASAHI_SUBMIT

// Haiku-only
#define APPLE_AGX_HAIKU_NR_MAP_BO		0xe0	// struct apple_agx_haiku_map_bo
#define APPLE_AGX_HAIKU_NR_STATS		0xe1	// struct apple_agx_haiku_stats

#define APPLE_AGX_HAIKU_ABI_VERSION		1


/*	APPLE_AGX_HAIKU_OP(APPLE_AGX_HAIKU_NR_MAP_BO) replaces
	GEM_MMAP_OFFSET + mmap(): the buffer's kernel area is cloned into the
	calling team, cached (the GPU is coherent with the CPU's caches). With
	address 0 the clone goes anywhere, otherwise exactly there. Unmap with
	delete_area(area). */
struct apple_agx_haiku_map_bo {
	uint32	handle;					// in: buffer handle
	int32	area;					// out: the clone's area
	uint64	address;				// in: placement or 0; out: address
	uint64	size;					// out
	uint32	flags;					// in: none yet
	uint32	reserved;
};

/*	APPLE_AGX_HAIKU_OP(APPLE_AGX_HAIKU_NR_STATS): what the driver holds, for
	tests (leaks after a team's end) and the lab's tools. */
struct apple_agx_haiku_stats {
	uint32	files;					// open files
	uint32	vms;
	uint32	queues;
	uint32	buffers;				// buffer objects of all files
	uint64	buffer_bytes;
	uint32	syncobjs;
	uint32	jobs_in_flight;
	uint64	jobs_submitted;			// since the start
	uint64	jobs_completed;
	uint32	gpu_objects;			// the firmware's objects (kernel half)
	uint32	uat_tables;				// page table pages in use
	uint32	faults;					// GPU faults and timeouts seen
	uint32	tvb_grows;				// tiler heaps grown before a render
	uint64	deferred_bytes;			// buffer memory waiting for jobs
	uint32	vm_slots;				// TTB slots bound
	uint32	reserved[7];
};


#endif	// _APPLE_AGX_HAIKU_H
