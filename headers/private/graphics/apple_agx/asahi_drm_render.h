/*
 * The render command of Linux' asahi UAPI (include/uapi/drm/asahi_drm.h,
 * Linux 6.18; "SPDX-License-Identifier: MIT"): what Mesa's asahi driver
 * submits, as the GPU driver for Apple's M1 (apple_agx) takes it. Only the
 * structures a render needs, unchanged; the comments are shortened.
 *
 * Copyright (C) The Asahi Linux Contributors
 * Copyright (C) 2018-2023 Collabora Ltd.
 * Copyright (C) 2014-2018 Broadcom
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#ifndef _ASAHI_DRM_RENDER_H
#define _ASAHI_DRM_RENDER_H


#include <SupportDefs.h>


enum drm_asahi_cmd_type {
	DRM_ASAHI_CMD_RENDER = 0,
	DRM_ASAHI_CMD_COMPUTE = 1,
	DRM_ASAHI_SET_VERTEX_ATTACHMENTS = 2,
	DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS = 3,
	DRM_ASAHI_SET_COMPUTE_ATTACHMENTS = 4,
};

#define DRM_ASAHI_BARRIER_NONE	(0xFFFFu)

struct drm_asahi_cmd_header {
	uint16	cmd_type;
	uint16	size;			// of the command, not counting this header
	uint16	vdm_barrier;
	uint16	cdm_barrier;
};

struct drm_asahi_attachment {
	uint64	pointer;
	uint64	size;
	uint32	pad;
	uint32	flags;
};

enum drm_asahi_render_flags {
	DRM_ASAHI_RENDER_VERTEX_SCRATCH = (1U << 0),
	DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES = (1U << 1),
	DRM_ASAHI_RENDER_NO_VERTEX_CLUSTERING = (1U << 2),
	DRM_ASAHI_RENDER_DBIAS_IS_INT = (1U << 18),
};

struct drm_asahi_zls_buffer {
	uint64	base;
	uint64	comp_base;
	uint32	stride;
	uint32	comp_stride;
};

struct drm_asahi_timestamp {
	uint32	handle;
	uint32	offset;
};

struct drm_asahi_timestamps {
	struct drm_asahi_timestamp start;
	struct drm_asahi_timestamp end;
};

struct drm_asahi_helper_program {
	uint32	binary;
	uint32	cfg;
	uint64	data;
};

struct drm_asahi_bg_eot {
	uint32	usc;
	uint32	rsrc_spec;
};

struct drm_asahi_cmd_render {
	uint32	flags;
	uint32	isp_zls_pixels;
	uint64	vdm_ctrl_stream_base;
	struct drm_asahi_helper_program vertex_helper;
	struct drm_asahi_helper_program fragment_helper;
	uint64	isp_scissor_base;
	uint64	isp_dbias_base;
	uint64	isp_oclqry_base;
	struct drm_asahi_zls_buffer depth;
	struct drm_asahi_zls_buffer stencil;
	uint64	zls_ctrl;
	uint64	ppp_multisamplectl;
	uint64	sampler_heap;
	uint32	ppp_ctrl;
	uint16	width_px;
	uint16	height_px;
	uint16	layers;
	uint16	sampler_count;
	uint8	utile_width_px;
	uint8	utile_height_px;
	uint8	samples;
	uint8	sample_size_B;
	uint32	isp_merge_upper_x;
	uint32	isp_merge_upper_y;
	struct drm_asahi_bg_eot bg;
	struct drm_asahi_bg_eot eot;
	struct drm_asahi_bg_eot partial_bg;
	struct drm_asahi_bg_eot partial_eot;
	uint32	isp_bgobjdepth;
	uint32	isp_bgobjvals;
	struct drm_asahi_timestamps ts_vtx;
	struct drm_asahi_timestamps ts_frag;
};

// bind flags (DRM_ASAHI_BIND_*)
#define DRM_ASAHI_BIND_READ		(1 << 1)
#define DRM_ASAHI_BIND_WRITE	(1 << 2)

static_assert(sizeof(struct drm_asahi_cmd_header) == 8, "cmd_header");
static_assert(sizeof(struct drm_asahi_attachment) == 24, "attachment");
static_assert(sizeof(struct drm_asahi_cmd_render) == 240, "cmd_render");


#endif	// _ASAHI_DRM_RENDER_H
