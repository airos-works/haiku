/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The file agxcap.so writes on Linux and agx_tool reads on air/OS: one
 * submission of the asahi UAPI with everything the GPU reads. Records of
 *	uint32 type, uint32 length, payload[length]
 * after the 8 byte magic, little endian. The payloads of AGXCAP_PARAMS,
 * _VM, _QUEUE and _SUBMIT are the UAPI's own structures (asahi_drm.h).
 */
#ifndef AGX_CAPTURE_H
#define AGX_CAPTURE_H


#include <stdint.h>


#define AGXCAP_MAGIC	"AGXCAP01"

enum {
	AGXCAP_PARAMS = 1,		// struct drm_asahi_params_global
	AGXCAP_VM,				// struct drm_asahi_vm_create
	AGXCAP_QUEUE,			// struct drm_asahi_queue_create
	AGXCAP_SUBMIT,			// struct drm_asahi_submit (pointers are stale)
	AGXCAP_CMDBUF,			// the submission's command buffer
	AGXCAP_BIND,			// struct agxcap_bind
	AGXCAP_BO_BEFORE,		// struct agxcap_bo_data + the buffer's bytes
	AGXCAP_BO_AFTER,		// the same once the job is done
};

struct agxcap_bind {
	uint64_t	addr;		// GPU address
	uint64_t	range;
	uint64_t	offset;		// into the buffer
	uint32_t	handle;
	uint32_t	flags;		// DRM_ASAHI_BIND_*
};

struct agxcap_bo_data {
	uint32_t	handle;
	uint32_t	flags;		// DRM_ASAHI_GEM_*
	uint64_t	size;
};


#endif	// AGX_CAPTURE_H
