/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * agxcap.so: an LD_PRELOAD for Linux (Fedora Asahi Remix on the lab's Mac)
 * that records what a GL program asks of the asahi kernel driver: the VM,
 * the queues, every buffer bound into the GPU's address space, and for each
 * submission the command buffer, every bound buffer before it, and after
 * the job is done. air/OS' GPU driver replays such a capture (agx_tool
 * replay) and compares what the GPU wrote with what it wrote here.
 *
 * Uses only the asahi UAPI header (asahi_drm.h, MIT, installed with the
 * kernel headers). Built and run on the Mac's Linux, with agx_capture.h
 * (headers/private/graphics/apple_agx) next to it (LAB.md "The GPU"):
 *
 *	gcc -O2 -shared -fPIC -o agxcap.so agxcap.c -ldl
 *	AGXCAP_DIR=/tmp/agxcap ASAHI_MESA_DEBUG=nosoft,nocompress \
 *		LD_PRELOAD=./agxcap.so ./agxtri
 *
 * The capture: AGXCAP_DIR/submit-<n>.agxcap (agx_capture.h);
 * agxcap_dump.py shows what one holds.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm/drm.h>
#include <drm/asahi_drm.h>

#include "agx_capture.h"


#define MAX_BOS		4096
#define MAX_BINDS	8192

struct bo {
	uint32_t	handle;
	uint64_t	size;
	uint32_t	flags;
	int			live;
};

struct bind {
	uint64_t	addr;
	uint64_t	range;
	uint64_t	offset;
	uint32_t	handle;
	uint32_t	flags;
	int			live;
};

static int (*sRealIoctl)(int, unsigned long, ...);
static struct bo sBos[MAX_BOS];
static struct bind sBinds[MAX_BINDS];
static struct drm_asahi_params_global sParams;
static struct drm_asahi_vm_create sVM;
static struct drm_asahi_queue_create sQueue;
static int sSubmit;
static int sFd = -1;


static int
real_ioctl(int fd, unsigned long request, void* arg)
{
	if (sRealIoctl == NULL)
		sRealIoctl = dlsym(RTLD_NEXT, "ioctl");
	return sRealIoctl(fd, request, arg);
}


static struct bo*
find_bo(uint32_t handle)
{
	for (int i = 0; i < MAX_BOS; i++) {
		if (sBos[i].live && sBos[i].handle == handle)
			return &sBos[i];
	}
	return NULL;
}


static void
record(FILE* file, uint32_t type, const void* data, uint32_t length)
{
	fwrite(&type, 4, 1, file);
	fwrite(&length, 4, 1, file);
	if (length > 0)
		fwrite(data, 1, length, file);
}


static void
dump_bos(FILE* file, int fd, uint32_t type)
{
	for (int i = 0; i < MAX_BOS; i++) {
		struct bo* bo = &sBos[i];
		if (!bo->live)
			continue;
		int bound = 0;
		for (int b = 0; b < MAX_BINDS; b++) {
			if (sBinds[b].live && sBinds[b].handle == bo->handle)
				bound = 1;
		}
		if (!bound)
			continue;
		struct drm_asahi_gem_mmap_offset mo = { .handle = bo->handle };
		if (real_ioctl(fd, DRM_IOCTL_ASAHI_GEM_MMAP_OFFSET, &mo) != 0) {
			fprintf(stderr, "agxcap: no mmap offset for %u: %m\n",
				bo->handle);
			continue;
		}
		void* map = mmap(NULL, bo->size, PROT_READ, MAP_SHARED, fd,
			mo.offset);
		if (map == MAP_FAILED) {
			fprintf(stderr, "agxcap: mmap of %u: %m\n", bo->handle);
			continue;
		}
		struct agxcap_bo_data header = {
			.handle = bo->handle,
			.flags = bo->flags,
			.size = bo->size,
		};
		uint32_t length = sizeof(header) + bo->size;
		fwrite(&type, 4, 1, file);
		fwrite(&length, 4, 1, file);
		fwrite(&header, sizeof(header), 1, file);
		fwrite(map, 1, bo->size, file);
		munmap(map, bo->size);
	}
}


static void
wait_out_syncs(int fd, const struct drm_asahi_submit* submit)
{
	const struct drm_asahi_sync* syncs
		= (const struct drm_asahi_sync*)(uintptr_t)submit->syncs;
	for (uint32_t i = submit->in_sync_count;
			i < submit->in_sync_count + submit->out_sync_count; i++) {
		uint32_t handle = syncs[i].handle;
		if (syncs[i].sync_type == DRM_ASAHI_SYNC_TIMELINE_SYNCOBJ) {
			uint64_t point = syncs[i].timeline_value;
			struct drm_syncobj_timeline_wait wait = {
				.handles = (uintptr_t)&handle,
				.points = (uintptr_t)&point,
				.timeout_nsec = INT64_MAX,
				.count_handles = 1,
				.flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT,
			};
			if (real_ioctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &wait) != 0)
				fprintf(stderr, "agxcap: timeline wait: %m\n");
		} else {
			struct drm_syncobj_wait wait = {
				.handles = (uintptr_t)&handle,
				.timeout_nsec = INT64_MAX,
				.count_handles = 1,
				.flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT,
			};
			if (real_ioctl(fd, DRM_IOCTL_SYNCOBJ_WAIT, &wait) != 0)
				fprintf(stderr, "agxcap: wait: %m\n");
		}
	}
}


static void
capture_submit(int fd, struct drm_asahi_submit* submit, int phase,
	FILE** _file)
{
	if (phase == 0) {
		const char* dir = getenv("AGXCAP_DIR");
		char path[512];
		snprintf(path, sizeof(path), "%s/submit-%03d.agxcap",
			dir != NULL ? dir : "/tmp", sSubmit++);
		FILE* file = fopen(path, "wb");
		if (file == NULL) {
			fprintf(stderr, "agxcap: %s: %m\n", path);
			return;
		}
		fwrite(AGXCAP_MAGIC, 1, 8, file);
		record(file, AGXCAP_PARAMS, &sParams, sizeof(sParams));
		record(file, AGXCAP_VM, &sVM, sizeof(sVM));
		record(file, AGXCAP_QUEUE, &sQueue, sizeof(sQueue));
		record(file, AGXCAP_SUBMIT, submit, sizeof(*submit));
		record(file, AGXCAP_CMDBUF, (const void*)(uintptr_t)submit->cmdbuf,
			submit->cmdbuf_size);
		for (int b = 0; b < MAX_BINDS; b++) {
			if (!sBinds[b].live)
				continue;
			struct agxcap_bind bind = {
				.addr = sBinds[b].addr,
				.range = sBinds[b].range,
				.offset = sBinds[b].offset,
				.handle = sBinds[b].handle,
				.flags = sBinds[b].flags,
			};
			record(file, AGXCAP_BIND, &bind, sizeof(bind));
		}
		dump_bos(file, fd, AGXCAP_BO_BEFORE);
		fflush(file);
		*_file = file;
		fprintf(stderr, "agxcap: %s (%u bytes of commands)\n", path,
			submit->cmdbuf_size);
	} else if (*_file != NULL) {
		wait_out_syncs(fd, submit);
		dump_bos(*_file, fd, AGXCAP_BO_AFTER);
		fclose(*_file);
	}
}


int
ioctl(int fd, unsigned long request, ...)
{
	va_list args;
	va_start(args, request);
	void* arg = va_arg(args, void*);
	va_end(args);

	FILE* file = NULL;
	if (request == DRM_IOCTL_ASAHI_SUBMIT)
		capture_submit(fd, arg, 0, &file);

	int result = real_ioctl(fd, request, arg);
	if (result != 0) {
		if (file != NULL)
			fclose(file);
		return result;
	}

	switch (request) {
		case DRM_IOCTL_ASAHI_GET_PARAMS:
		{
			struct drm_asahi_get_params* gp = arg;
			size_t size = gp->size < sizeof(sParams) ? gp->size
				: sizeof(sParams);
			memcpy(&sParams, (void*)(uintptr_t)gp->pointer, size);
			sFd = fd;
			break;
		}
		case DRM_IOCTL_ASAHI_VM_CREATE:
			sVM = *(struct drm_asahi_vm_create*)arg;
			break;
		case DRM_IOCTL_ASAHI_QUEUE_CREATE:
			sQueue = *(struct drm_asahi_queue_create*)arg;
			break;
		case DRM_IOCTL_ASAHI_GEM_CREATE:
		{
			struct drm_asahi_gem_create* gc = arg;
			for (int i = 0; i < MAX_BOS; i++) {
				if (!sBos[i].live) {
					sBos[i] = (struct bo){ gc->handle, gc->size, gc->flags,
						1 };
					break;
				}
			}
			break;
		}
		case DRM_IOCTL_GEM_CLOSE:
		{
			struct drm_gem_close* close = arg;
			struct bo* bo = find_bo(close->handle);
			if (bo != NULL)
				bo->live = 0;
			for (int b = 0; b < MAX_BINDS; b++) {
				if (sBinds[b].live && sBinds[b].handle == close->handle)
					sBinds[b].live = 0;
			}
			break;
		}
		case DRM_IOCTL_ASAHI_VM_BIND:
		{
			struct drm_asahi_vm_bind* vb = arg;
			for (uint32_t i = 0; i < vb->num_binds; i++) {
				const struct drm_asahi_gem_bind_op* op
					= (const void*)(uintptr_t)(vb->userptr
						+ (uint64_t)i * vb->stride);
				if ((op->flags & DRM_ASAHI_BIND_UNBIND) != 0) {
					// removes every bind inside the range
					for (int b = 0; b < MAX_BINDS; b++) {
						if (sBinds[b].live && sBinds[b].addr >= op->addr
							&& sBinds[b].addr + sBinds[b].range
								<= op->addr + op->range)
							sBinds[b].live = 0;
					}
					continue;
				}
				for (int b = 0; b < MAX_BINDS; b++) {
					if (!sBinds[b].live) {
						sBinds[b] = (struct bind){ op->addr, op->range,
							op->offset, op->handle, op->flags, 1 };
						break;
					}
				}
			}
			break;
		}
		case DRM_IOCTL_ASAHI_SUBMIT:
			capture_submit(fd, arg, 1, &file);
			break;
	}
	return result;
}
