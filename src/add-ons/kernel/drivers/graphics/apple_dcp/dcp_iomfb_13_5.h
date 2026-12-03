/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The calls, callbacks and structures of the display coprocessor's
 * IOMobileFramebuffer endpoint as the firmware of macOS 13.5 has them.
 * Taken from m1n1 (proxyclient/m1n1/fw/dcp/ipc.py, MIT) and from Linux'
 * drivers/gpu/drm/apple (iomfb.h, iomfb_template.h, iomfb_v13_3.c;
 * "GPL-2.0-only OR MIT", used under the MIT license; Copyright 2021 Alyssa
 * Rosenzweig, Copyright The Asahi Linux Contributors). The sizes are checked
 * below against m1n1's model of 13.5 and were seen on an M1 iMac.
 */
#ifndef DCP_IOMFB_13_5_H
#define DCP_IOMFB_13_5_H


#include <SupportDefs.h>


// the firmware the tables are for: "apple,firmware-compat" of the node
#define DCP_FIRMWARE_13_5		((13 << 16) | (5 << 8) | 0)

// calls of the main CPU (tags as the firmware has them)
#define DCP_LATE_INIT_SIGNAL			"A000"
#define DCP_SETUP_VIDEO_LIMITS			"A029"
#define DCP_PMU_SERVICE_MATCHED			"A131"
#define DCP_BACKLIGHT_SERVICE_MATCHED	"A132"
#define DCP_SET_CREATE_DFB				"A373"
#define DCP_VI_SET_TEMPERATURE_HINT		"A374"
#define DCP_START_SIGNAL				"A401"
#define DCP_SWAP_START					"A407"
#define DCP_SWAP_SUBMIT					"A408"
#define DCP_SET_DISPLAY_DEVICE			"A410"
#define DCP_IS_MAIN_DISPLAY				"A411"
#define DCP_SET_DIGITAL_OUT_MODE		"A412"
#define DCP_GET_COLOR_REMAP_MODE		"A426"
#define DCP_CREATE_DEFAULT_FB			"A445"
#define DCP_VIDEO_POWER_SAVINGS			"A449"
#define DCP_FIRST_CLIENT_OPEN			"A456"
#define DCP_SET_DISPLAY_REFRESH_PROPS	"A463"
#define DCP_FLUSH_SUPPORTS_POWER		"A466"
#define DCP_SET_POWER_STATE				"A472"
#define DCP_LAST_CLIENT_CLOSE			"A457"
#define DCP_ABORT_SWAPS					"A467"

// what the brightness is published as (D300), in nits times the scale that
// D414 gives as "Brightness_Scale" of "IOMF"
#define DCP_PROPERTY_NITS				15

// the firmware's 0x40 for "backlight on" in a swap
#define DCP_BACKLIGHT_POWER_ON			0x40
#define DCP_SET_BACKGROUND				(1u << 31)
#define DCP_SWAP_SURFACES				4


struct dcp_packet_header {
	char	tag[4];		// reversed: "A401" is stored "104A"
	uint32	in_length;
	uint32	out_length;
} _PACKED;


struct dcp_rect {
	uint32	x;
	uint32	y;
	uint32	width;
	uint32	height;
} _PACKED;


struct dcp_iouserclient {
	uint64	handle;
	uint32	unknown;
	uint8	flag1;
	uint8	flag2;
	uint8	padding[2];
} _PACKED;


// A408's swap record
struct dcp_swap {
	uint64	ts1;
	uint64	ts2;
	uint64	unknown_10;
	uint64	unknown_18;
	uint64	ts64_unknown;
	uint64	unknown_28;
	uint64	ts3;
	uint64	unknown_38;
	uint64	flags1;
	uint64	flags2;
	uint32	swap_id;
	uint32	surface_ids[DCP_SWAP_SURFACES];
	dcp_rect source[DCP_SWAP_SURFACES];
	uint32	surface_flags[DCP_SWAP_SURFACES];
	uint32	surface_unknown[DCP_SWAP_SURFACES];
	dcp_rect destination[DCP_SWAP_SURFACES];
	uint32	swap_enabled;
		// the layers this swap changes (bit 31: the background colour)
	uint32	swap_completed;
	uint32	background_color;
	uint8	unknown_110[0x30];
	uint32	active_region_enable[DCP_SWAP_SURFACES];
	dcp_rect active_regions[DCP_SWAP_SURFACES];
	uint8	unknown_190[0x138];
	uint32	unknown_2c8;
	uint8	unknown_2cc[0x14];
	uint32	unknown_2e0;
	uint8	unknown_2e4[3];
	uint64	backlight_update;
		// 1: the next two fields are to be applied
	uint32	backlight_value;
		// the panel's DAC value (dcp_backlight.cpp)
	uint8	backlight_power;
		// DCP_BACKLIGHT_POWER_ON, 0 for off
	uint8	unknown_2f4[0x2d];
	uint8	unknown_321[0x13f];
	uint32	unknown_flags;
	uint32	unknown_flags2;
} _PACKED;

static_assert(sizeof(dcp_swap) == 0x468, "the 13.5 swap record");
static_assert(offsetof(dcp_swap, swap_enabled) == 0x104, "swap_enabled");
static_assert(offsetof(dcp_swap, backlight_update) == 0x2e7, "bl_unk");
static_assert(offsetof(dcp_swap, backlight_value) == 0x2ef, "bl_value");
static_assert(offsetof(dcp_swap, backlight_power) == 0x2f3, "bl_power");


// a surface description (IOSurface): the boot frame buffer as layer 0 after
// the display pipe was powered on again (iomfb_plane.h, iomfb_template.h)
#define DCP_SURFACE_SIZE			0x22c

#define DCP_FOURCC(a, b, c, d)		((uint32)(a) | ((uint32)(b) << 8) \
										| ((uint32)(c) << 16) | ((uint32)(d) << 24))
// packed 10 bit RGB without alpha, wide gamut: what m1n1 shows the boot frame
// buffer as (its iBoot format 9, "w30r")
#define DCP_FORMAT_W30R				DCP_FOURCC('r', '0', '3', 'w')
// packed 10 bit RGB, full range: Linux' format for XRGB2101010
#define DCP_FORMAT_L10R				DCP_FOURCC('r', '0', '1', 'l')
#define DCP_XFER_FUNC_SDR			13
#define DCP_COLORSPACE_NATIVE		12
#define DCP_ADDRESS_FORMAT_LINEAR	0

struct dcp_plane_info {
	uint32	width;
	uint32	height;
	uint32	base;
	uint32	offset;
	uint32	stride;
	uint32	size;
	uint16	tile_size;
	uint8	tile_width;
	uint8	tile_height;
	uint8	unknown[0xd];
	uint8	address_format;
	uint8	unknown3[0x26];
} _PACKED;

struct dcp_component_types {
	uint8	count;
	uint8	types[7];
} _PACKED;

struct dcp_compression_info {
	uint32	tile_width;
	uint32	tile_height;
	uint32	metadata_offset;
	uint32	data_offset;
	uint32	metadata_bytes;
	uint32	tiles_width;
	uint32	tiles_height;
	uint32	unknown1;
	uint32	compression_type;
	uint32	unknown3;
	uint8	padding[3];
	uint32	tile_bytes;
	uint32	row_stride;
	uint8	padding2;
} _PACKED;

struct dcp_surface {
	uint8					is_tiled;
	uint8					is_tearing_allowed;
	uint8					is_premultiplied;
	uint32					plane_count;
	uint32					plane_count2;
	uint32					format;
	uint32					ycbcr_matrix;
	uint8					transfer_function;
	uint8					colorspace;
	uint32					stride;
	uint16					pixel_size;
	uint8					pel_width;
	uint8					pel_height;
	uint32					offset;
	uint32					width;
	uint32					height;
	uint32					buffer_size;
	uint64					protection_options;
	uint32					surface_id;
	dcp_component_types		component_types[3];
	uint64					has_components;
	dcp_plane_info			planes[3];
	uint64					has_planes;
	dcp_compression_info	compression_info[3];
	uint64					has_compression_info;
	uint32					unknown_numerator;
	uint32					unknown_denominator;
	uint8					padding[47];
} _PACKED;

static_assert(sizeof(dcp_plane_info) == 0x50, "plane info");
static_assert(sizeof(dcp_compression_info) == 0x34, "compression info");
static_assert(sizeof(dcp_surface) == DCP_SURFACE_SIZE, "the 13.5 surface");

struct dcp_swap_submit_request {
	dcp_swap	swap;
	uint8		surfaces[DCP_SWAP_SURFACES][DCP_SURFACE_SIZE];
	uint64		surface_addresses[DCP_SWAP_SURFACES];
	uint64		unknown_u64[DCP_SWAP_SURFACES];
	uint8		surfaces2[5][DCP_SURFACE_SIZE];
	uint64		surface2_addresses[5];
	uint8		unknown_bool;
	uint64		unknown_double;
	uint64		unknown_u64_2;
	uint8		unknown_bool2;
	uint32		clear;
	uint32		unknown_u32_pointer;
	uint8		swap_null;
	uint8		surface_null[DCP_SWAP_SURFACES];
	uint8		surface2_null[5];
	uint8		unknown_out_bool_null;
	uint8		unknown_u32_pointer_null;
	uint8		unknown_u32_out_null;
	uint8		padding;
} _PACKED;

static_assert(sizeof(dcp_swap_submit_request) == 0x1884, "A408 input");

struct dcp_swap_submit_response {
	uint8		unknown_out_bool;
	uint32		unknown_u32_out;
	uint32		result;
	uint8		padding[3];
} _PACKED;

static_assert(sizeof(dcp_swap_submit_response) == 0xc, "A408 output");


struct dcp_swap_start_request {
	uint32				swap_id;
	dcp_iouserclient	client;
	uint8				swap_id_null;
	uint8				client_null;
	uint8				padding[2];
} _PACKED;

struct dcp_swap_start_response {
	uint32				swap_id;
	dcp_iouserclient	client;
	uint32				result;
} _PACKED;

static_assert(sizeof(dcp_swap_start_request) == 0x18, "A407 input");
static_assert(sizeof(dcp_swap_start_response) == 0x18, "A407 output");


struct dcp_set_power_state_request {
	uint64	state;
	uint8	unknown_bool;
	uint8	unknown_int_null;
	uint8	padding[2];
} _PACKED;

struct dcp_set_power_state_response {
	uint32	unknown_int;
	uint32	result;
} _PACKED;

static_assert(sizeof(dcp_set_power_state_request) == 0xc, "A472 input");


// A467 abort_swaps_dcp, A457 last_client_close: the display pipe's power off
struct dcp_abort_swaps_request {
	dcp_iouserclient	client;
	uint8				client_null;
	uint8				padding[3];
} _PACKED;

struct dcp_abort_swaps_response {
	dcp_iouserclient	client;
	uint32				result;
} _PACKED;

struct dcp_last_client_close_request {
	uint8	unknown_int_null;
	uint8	padding[3];
} _PACKED;

static_assert(sizeof(dcp_abort_swaps_request) == 0x14, "A467 input");
static_assert(sizeof(dcp_abort_swaps_response) == 0x14, "A467 output");


struct dcp_get_color_remap_mode {
	uint32	mode;
	uint8	mode_null;
	uint8	padding[3];
} _PACKED;


// callbacks

struct dcp_rt_bandwidth {
	uint64	unknown1;
	uint64	scratch_register;
	uint64	doorbell_register;
	uint32	unknown2;
	uint32	doorbell_bit;
	uint32	padding[7];
} _PACKED;

static_assert(sizeof(dcp_rt_bandwidth) == 0x3c, "D003 output");

struct dcp_map_register_request {
	char	object[4];
	uint32	index;
	uint32	flags;
	uint8	unknown_u64_null;
	uint8	address_null;
	uint8	length_null;
	uint8	padding;
} _PACKED;

struct dcp_map_register_response {
	uint64	device_address;
	uint64	address;
	uint64	length;
	uint32	result;
} _PACKED;

static_assert(sizeof(dcp_map_register_request) == 0x10, "D411 input");
static_assert(sizeof(dcp_map_register_response) == 0x1c, "D411 output");

struct dcp_allocate_buffer_request {
	uint32	unknown0;
	uint64	size;
	uint32	unknown2;
	uint8	physical_null;
	uint8	device_address_null;
	uint8	device_size_null;
	uint8	padding;
} _PACKED;

struct dcp_allocate_buffer_response {
	uint64	physical_address;
	uint64	device_address;
	uint64	device_size;
	uint32	id;
} _PACKED;

static_assert(sizeof(dcp_allocate_buffer_request) == 0x14, "D451 input");
static_assert(sizeof(dcp_allocate_buffer_response) == 0x1c, "D451 output");

struct dcp_map_physical_request {
	uint64	physical_address;
	uint64	size;
	uint32	flags;
	uint8	device_address_null;
	uint8	device_size_null;
	uint8	padding[2];
} _PACKED;

struct dcp_map_physical_response {
	uint64	device_address;
	uint64	device_size;
	uint32	id;
} _PACKED;

static_assert(sizeof(dcp_map_physical_request) == 0x18, "D452 input");
static_assert(sizeof(dcp_map_physical_response) == 0x14, "D452 output");

struct dcp_map_buffer_request {
	uint64	buffer;
	uint8	unknown;
	uint8	buffer_null;
	uint8	virtual_null;
	uint8	device_address_null;
} _PACKED;

struct dcp_map_buffer_response {
	uint64	virtual_address;
	uint64	device_address;
	uint32	result;
} _PACKED;

static_assert(sizeof(dcp_map_buffer_request) == 0xc, "D201 input");
static_assert(sizeof(dcp_map_buffer_response) == 0x14, "D201 output");

struct dcp_property_int_request {
	char	object[4];
	char	key[0x40];
	uint64	value;
	uint8	value_null;
	uint8	padding[3];
} _PACKED;

static_assert(sizeof(dcp_property_int_request) == 0x50, "D401/D414 input");

struct dcp_get_uint_property_response {
	uint64	value;
	uint8	result;
	uint8	padding[3];
} _PACKED;

struct dcp_published_property {
	uint32	id;
	int32	value;
} _PACKED;

struct dcp_tiling_state_response {
	uint32	value;
	uint32	result;
} _PACKED;

struct dcp_read_edt_data_request {
	char	key[0x40];
	uint32	count;
	uint32	value[8];
} _PACKED;

struct dcp_read_edt_data_response {
	uint32	value[8];
	uint8	result;
} _PACKED;

struct dcp_allocate_bandwidth_request {
	uint64	unknown1;
	uint64	unknown2;
	uint64	unknown3;
	uint8	unknown1_null;
	uint8	unknown2_null;
	uint8	padding[2];
} _PACKED;

struct dcp_allocate_bandwidth_response {
	uint64	unknown1;
	uint64	unknown2;
	uint32	result;
} _PACKED;

static_assert(sizeof(dcp_allocate_bandwidth_request) == 0x1c, "D129 input");
static_assert(sizeof(dcp_allocate_bandwidth_response) == 0x14, "D129 output");


#endif	// DCP_IOMFB_13_5_H
