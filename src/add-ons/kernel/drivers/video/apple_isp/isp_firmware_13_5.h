/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef ISP_FIRMWARE_13_5_H
#define ISP_FIRMWARE_13_5_H


/*!	What the image signal processor's firmware of macOS 13.5 ("compat"
	13.5.0 in the device tree) expects of its host: the start's three
	handshakes through the "GPIO" registers, the boot arguments, the
	channels in shared memory and the commands.

	The names and the opcodes are m1n1's (proxyclient/m1n1/fw/isp, MIT); the
	layouts were checked on the M1 iMac with a rehearsal from m1n1's proxy
	(the lab's tools/pi/isp_probe.py), whose answers matched what Linux
	logs for the same firmware on the same Mac. The firmware's own log
	names its commands too ("CMD = 0x0021 [CISP_CMD_SUSPEND]").
*/


#include <SupportDefs.h>


#define ISP_FIRMWARE_13_5		0x0d0500

// register offsets
// "coproc" (reg 0): the coprocessor's CPU and its fabric
#define ISP_FABRIC_0			0x738
#define ISP_FABRIC_1			0x798
#define ISP_FABRIC_2			0x7f8
#define ISP_FABRIC_3			0x858
#define ISP_FABRIC_BUSY_0		0x818
#define ISP_FABRIC_BUSY_1		0x81c
#define ISP_CPU_EDPRCR			0x1010310
#define ISP_CPU_CONTROL			0x1400044
#define  ISP_CPU_CONTROL_RUN	0x10
#define ISP_CPU_STATUS			0x1400048
#define  ISP_CPU_STATUS_WFI		0x3
#define ISP_CPU_IRQ_MASK(n)		(0x1400a00 + 4 * (n))
#define ISP_CPU_IRQ_MASK_COUNT	6
#define ISP_VERSION				0x1800000
#define ISP_COPROC_MAP_SIZE		0x1804000
// "mbox" (reg 1)
#define ISP_MBOX_INTERRUPT		0x00
#define ISP_MBOX_IRQ_ENABLE		0x04
#define  ISP_MBOX_IRQ_ALL		0xf
// "gpio" (reg 2): eight words to and from the firmware, and the clock
#define ISP_GPIO(n)				(4 * (n))
#define ISP_GPIO_CLOCK_ENABLE	0x20
// "mbox2" (reg 3)
#define ISP_MBOX2_DOORBELL		0x00
#define ISP_MBOX2_ACK			0x0c

// the handshakes' values
#define ISP_MAGIC_READY			0x8042006
#define ISP_MAGIC_GO			0xf7fbdff9
#define ISP_MAGIC_SHUT_DOWN		0xfeedbabe

// the boot arguments, at the offset the firmware names (+ 0x40) in the IPC
// memory; the commands' memory follows them (+ 0x40)
#define ISP_IPC_SIZE			0x1c000
#define ISP_DATA_SIZE			0x28000
	// for the sensor's calibration file

struct isp_boot_args {
	uint64	reserved0;
	uint64	ipc_address;
	uint64	shared_base;		// the device addresses the firmware may get
	uint64	shared_size;		// memory at: from the top of its heap
	uint64	extra_address;		// the heap the firmware asked for at its
	uint64	extra_size;			// first handshake
	uint32	platform;			// the device tree's "apple,platform-id"
	uint32	reserved34[7];
	uint32	ipc_size;
	uint32	reserved54[5];
	uint32	unknown68;			// 0x40
	uint32	reserved6c[14];
	uint32	unknowna4;			// 1
	uint32	reserveda8[5];
	uint32	unknownbc;			// the address of the last 12 bytes of this
	uint32	reservedc0[47];
	uint32	unknown17c;			// 3
} _PACKED;
static_assert(sizeof(isp_boot_args) == 0x180, "boot arguments");

// a channel's entry in the table the firmware hands over
struct isp_channel_entry {
	char	name[64];
	uint32	type;				// 0: we send, 1: it sends, 2: its log
	uint32	source;				// the doorbell bit
	uint32	count;				// of messages
	uint32	reserved;
	uint64	address;
	uint8	reserved2[0xa8];
} _PACKED;
static_assert(sizeof(isp_channel_entry) == 0x100, "channel entry");

enum {
	ISP_CHANNEL_TO_FIRMWARE = 0,
	ISP_CHANNEL_FROM_FIRMWARE = 1,
	ISP_CHANNEL_LOG = 2
};

struct isp_message {
	uint64	arg[8];
} _PACKED;
#define ISP_MESSAGE_DONE		0x1
	// in arg[0]: the slot was answered, or holds nothing to handle
#define ISP_MESSAGE_LOG_DONE	0x3

// buffer exchange (channels BUF_H2T and BUF_T2H): arg[0] the list, arg[1] its
// size, arg[2] the kind
#define ISP_BUFFERS_SUBMIT		0x30000000
#define ISP_BUFFERS_RENDERED	0x10000000
#define ISP_BUFFERS_ANSWER		0x80000000
#define ISP_BUFFERS_MIN_SIZE	0x280

struct isp_buffer_entry {
	uint64	address[4];			// of each plane
	uint32	flags[4];			// 0x40000000 for each plane given
	uint32	planes;
	uint32	pool;
	uint32	tag;
	uint32	reserved;
} _PACKED;
static_assert(sizeof(isp_buffer_entry) == 0x40, "buffer entry");

struct isp_buffer_list {
	uint64	type;				// 1
	uint64	count;
	isp_buffer_entry entries[];
} _PACKED;

#define ISP_PLANE_GIVEN			0x40000000
#define ISP_POOL_META			0
#define ISP_POOL_RENDERED		1
#define ISP_POOL_META_CAPTURE	8
#define ISP_META_SIZE			0x4640
#define ISP_META_COUNT			16

// shared memory the firmware asks for, by the tag in arg[2]
#define ISP_TAG_LOG				0x4c4f47		// "LOG"
#define ISP_TAG_MISC			0x4d495343		// "MISC"

// commands: a 64 bit word with the opcode in its upper half, then the
// arguments; the answer replaces them
enum {
	CISP_CMD_START								= 0x0000,
	CISP_CMD_STOP								= 0x0001,
	CISP_CMD_CONFIG_GET							= 0x0003,
	CISP_CMD_PRINT_ENABLE						= 0x0004,
	CISP_CMD_SET_ISP_PMU_BASE					= 0x0011,
	CISP_CMD_PMP_CTRL_SET						= 0x001c,
	CISP_CMD_SUSPEND							= 0x0021,
	CISP_CMD_FLICKER_SENSOR_SET					= 0x0024,
	CISP_CMD_CH_START							= 0x0100,
	CISP_CMD_CH_STOP							= 0x0101,
	CISP_CMD_CH_BUFFER_RETURN					= 0x0104,
	CISP_CMD_CH_CAMERA_CONFIG_GET				= 0x0106,
	CISP_CMD_CH_CAMERA_CONFIG_SELECT			= 0x0107,
	CISP_CMD_CH_INFO_GET						= 0x010d,
	CISP_CMD_CH_BUFFER_RECYCLE_MODE_SET			= 0x010e,
	CISP_CMD_CH_BUFFER_RECYCLE_START			= 0x010f,
	CISP_CMD_CH_SET_FILE_LOAD					= 0x0111,
	CISP_CMD_CH_SIF_PIXEL_FORMAT_SET			= 0x0115,
	CISP_CMD_CH_BUFFER_POOL_CONFIG_SET			= 0x0117,
	CISP_CMD_CH_SBS_ENABLE						= 0x013b,
	CISP_CMD_CH_AE_FRAME_RATE_MAX_SET			= 0x0208,
	CISP_CMD_CH_AE_FRAME_RATE_MIN_SET			= 0x020a,
	CISP_CMD_CH_AE_STABILITY_SET				= 0x021a,
	CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET		= 0x0229,
	CISP_CMD_CH_CROP_SET						= 0x0801,
	CISP_CMD_CH_CNR_START						= 0x0a2f,
	CISP_CMD_CH_MBNR_ENABLE						= 0x0a3a,
	CISP_CMD_CH_OUTPUT_CONFIG_SET				= 0x0b01,
	CISP_CMD_CH_PREVIEW_STREAM_SET				= 0x0b0d,
	CISP_CMD_SET_DSID_CLR_REG_BASE2				= 0x3204,
	CISP_CMD_APPLE_CH_AE_METERING_MODE_SET		= 0x8206,
	CISP_CMD_APPLE_CH_AE_FD_SCENE_METERING_CONFIG_SET = 0x820e,
	CISP_CMD_APPLE_CH_TEMPORAL_FILTER_START		= 0xc100,
	CISP_CMD_APPLE_CH_MOTION_HISTORY_START		= 0xc102,
	CISP_CMD_APPLE_CH_TEMPORAL_FILTER_ENABLE	= 0xc113,
};

#define CISP_OPCODE(x)			((uint64)(x) << 32)

// the answer to CISP_CMD_CONFIG_GET (0x1c bytes)
#define ISP_CONFIG_CHANNELS		0x0c
// the answer to CISP_CMD_CH_INFO_GET (0x118 bytes)
#define ISP_INFO_SIZE			0x118
#define ISP_INFO_SENSOR			0x20
#define ISP_INFO_PRESETS		0x60
#define ISP_INFO_TIMESTAMP_RATE	0x98
#define ISP_INFO_MODULE			0x9e
#define ISP_INFO_MODULE_LENGTH	20

// what the M1 (t8103) needs to be told: its power manager's registers for
// the ISP, the DSID registers to clear, and the power manager's scratch
// and doorbell for clock and bandwidth requests (the same addresses the
// display coprocessor is given, "apple,bw-scratch")
#define T8103_ISP_PMU_BASE		0x23b704000ULL
#define T8103_DSID_CLEAR_BASE(n) (0x200014000ULL + 0x40000ULL * (n))
#define T8103_DSID_CLEAR_RANGE	0x1000
#define T8103_CLOCK_SCRATCH		0x23b738010ULL
#define T8103_BANDWIDTH_SCRATCH	0x23b73800cULL
#define T8103_PMP_DOORBELL		0x23bc3c000ULL

// frames per second, times 256
#define ISP_FRAME_RATE_MAX		(30 << 8)
#define ISP_FRAME_RATE_MIN		(15 << 8)


#endif	// ISP_FIRMWARE_13_5_H
