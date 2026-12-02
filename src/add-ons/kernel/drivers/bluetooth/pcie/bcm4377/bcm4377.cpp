/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The Bluetooth half of the Broadcom Wi-Fi/Bluetooth modules of Apple
 * Silicon Macs (BCM4378, BCM4387, BCM4388), a PCIe function of its own.
 *
 * The protocol between host and chip (the registers, the "Converged IPC"
 * context, the rings, the messages on them, the order of the steps that
 * start the chip, the vendor commands for its calibration data) is known
 * from one place only: Linux' drivers/bluetooth/hci_bcm4377.c, Copyright
 * (C) The Asahi Linux Contributors, licensed "GPL-2.0-only OR MIT" and used
 * here under the MIT license. This driver is written for air/OS after it;
 * the names of registers and fields are kept, so that the two can be read
 * side by side.
 */


/*!	No UART and no USB here: host and chip share memory. The host makes

	- a context structure that names everything else,
	- a block of ring heads and tails,
	- "transfer rings", which the host fills: messages to the chip, or (for
	  the direction from the chip) empty buffers and permission to send,
	- "completion rings", which the chip fills: an acknowledgement for each
	  message of a transfer ring, or an event with its data,

	tells the chip where the context is through a register, and rings a
	doorbell register whenever it moved a head. The chip raises its one MSI
	when it wrote something.

	Starting the chip, in the order of bring_up():

	1.	Reset the function; the chip then waits in its boot ROM ("boot
		stage" 0).
	2.	Point the windows of BAR0 at the right cores (configuration space).
	3.	Read the chip's stepping and the antenna vendor from its OTP: they
		and the device tree's board type name the firmware files.
	4.	Map the firmware (brcmbt<chip><stepping>-<board>-<vendor>.bin) for
		the chip and tell it where it is; it copies it and starts it: boot
		stage 2.
	5.	"RTI" control 1, then the context's address and control 2: the
		control rings work.
	6.	Create the other rings with control messages: completion rings for
		acknowledgements and for events (HCI and ACL share theirs, voice has
		its own), transfer rings for commands, ACL data and voice in both
		directions.
	7.	From here on it is HCI: the calibration data of this very module
		(from the device tree) and the "PTB" table (brcmbt...ptb) go to the
		chip in vendor commands, and the address the device tree has is
		set if the chip has only its made-up default one.

	Then the device registers with the HCI layer as any transport does.

	The firmware files are Apple's and in no image: apple_firmware_import
	copies them from the Mac's own EFI system partition.

	NOT YET RUN ON HARDWARE (2026-12-01). The driver does nothing unless its
	settings file (kernel/drivers/bcm4377) has "enable true";
	docs/apple-silicon/LAB.md has the test plan and what is assumed.
*/


#include <new>
#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include <ByteOrder.h>
#include <Drivers.h>
#include <FindDirectory.h>
#include <KernelExport.h>
#include <PCI.h>
#include <bus/PCIDma.h>
#include <driver_settings.h>
#include <net_buffer.h>

#include <kernel.h>
#include <lock.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include <bluetooth/HCI/btHCI.h>
#include <bluetooth/HCI/btHCI_transport.h>

#include <apple_pci_fdt.h>


#define DRIVER_NAME		"bcm4377"
#define DEVICE_PATH		"bluetooth/pcie/" DRIVER_NAME "/0"
#define FIRMWARE_PATH	"/firmware/" DRIVER_NAME "/"

#define TRACE(x...)		do { if (sTrace) dprintf(DRIVER_NAME ": " x); } \
							while (false)
#define ERROR(x...)		dprintf(DRIVER_NAME ": " x)
#define INFO(x...)		dprintf(DRIVER_NAME ": " x)

#define PCI_VENDOR_BROADCOM		0x14e4

// These chips only reach memory inside a 32 bit window, whose size is
// rounded down to a multiple of 0x200: nothing the chip is given may lie
// above this.
#define BCM4377_DMA_LIMIT		0xfffffe00u

// configuration space
#define BCM4377_PCIECFG_BAR0_WINDOW1		0x80
#define BCM4377_PCIECFG_BAR0_WINDOW2		0x70
#define BCM4377_PCIECFG_BAR0_CORE2_WINDOW1	0x74
#define BCM4377_PCIECFG_BAR0_CORE2_WINDOW2	0x78
#define BCM4377_PCIECFG_BAR2_WINDOW			0x84
#define BCM4377_PCIECFG_BAR0_CORE2_WINDOW1_DEFAULT	0x18011000
#define BCM4377_PCIECFG_BAR2_WINDOW_DEFAULT	0x19000000
#define BCM4377_PCIECFG_SUBSYSTEM_CTRL		0x88

// PCI Express capability
#define PCIE_DEVICE_CAPABILITIES			0x04
#define  PCIE_DEVICE_CAPABILITIES_FLR		(1u << 28)
#define PCIE_DEVICE_CONTROL					0x08
#define  PCIE_DEVICE_CONTROL_FLR			(1u << 15)
#define PCIE_DEVICE_STATUS					0x0a
#define  PCIE_DEVICE_STATUS_PENDING			(1u << 5)
#define PCI_PM_NO_SOFT_RESET				(1u << 3)

// BAR0
#define BCM4377_BAR0_FW_DOORBELL			0x140
#define BCM4377_BAR0_RTI_CONTROL			0x144
#define BCM4377_BAR0_SLEEP_CONTROL			0x150
#define  BCM4377_BAR0_SLEEP_CONTROL_AWAKE	2
#define BCM4377_BAR0_DOORBELL				0x174
#define  BCM4377_BAR0_DOORBELL_VALUE_SHIFT	16
#define  BCM4377_BAR0_DOORBELL_IDX_SHIFT	8
#define  BCM4377_BAR0_DOORBELL_RING			(1u << 5)
#define BCM4377_BAR0_HOST_WINDOW_LO			0x590
#define BCM4377_BAR0_HOST_WINDOW_HI			0x594
#define BCM4377_BAR0_HOST_WINDOW_SIZE		0x598

// BAR2 (plus the chip's offset)
#define BCM4377_BAR2_BOOTSTAGE				0x200454
#define BCM4377_BAR2_FW_LO					0x200478
#define BCM4377_BAR2_FW_HI					0x20047c
#define BCM4377_BAR2_FW_SIZE				0x200480
#define BCM4377_BAR2_CONTEXT_ADDR_LO		0x20048c
#define BCM4377_BAR2_CONTEXT_ADDR_HI		0x200450
#define BCM4377_BAR2_RTI_STATUS				0x20045c
#define BCM4377_BAR2_RTI_WINDOW_LO			0x200494
#define BCM4377_BAR2_RTI_WINDOW_HI			0x200498
#define BCM4377_BAR2_RTI_WINDOW_SIZE		0x20049c
#define BCM4377_BAR2_END					0x2004a0

#define BCM4377_OTP_SIZE					0xe0
#define BCM4377_OTP_SYS_VENDOR				0x15
#define BCM4377_OTP_VENDOR_HDR				0x00000008
#define BCM4377_OTP_MAX_PARAM_LEN			16

#define BCM4377_N_TRANSFER_RINGS			9
#define BCM4377_N_COMPLETION_RINGS			6
#define BCM4377_MAX_RING_SIZE				256
#define BCM4377_RING_N_ENTRIES				128
#define BCM4377_CONTROL_MSG_SIZE			0x34
#define BCM4377_XFER_RING_MAX_INPLACE_PAYLOAD_SIZE	(4 * 0xff)

// The sizes the firmware is told and, by the reference's account, partly
// assumes: an ACL packet of 1024 bytes with its header and 4 more bytes, a
// voice packet of 255, an event of 260 with theirs.
#define MAX_ACL_PAYLOAD_SIZE				(1024 + 4 + 4)
#define MAX_SCO_PAYLOAD_SIZE				(255 + 3)
#define MAX_EVENT_PAYLOAD_SIZE				(260 + 2)

enum {
	BCM4377_XFER_RING_CONTROL = 0,
	BCM4377_XFER_RING_HCI_H2D = 1,
	BCM4377_XFER_RING_HCI_D2H = 2,
	BCM4377_XFER_RING_SCO_H2D = 3,
	BCM4377_XFER_RING_SCO_D2H = 4,
	BCM4377_XFER_RING_ACL_H2D = 5,
	BCM4377_XFER_RING_ACL_D2H = 6,
};

enum {
	BCM4377_ACK_RING_CONTROL = 0,
	BCM4377_ACK_RING_HCI_ACL = 1,
	BCM4377_EVENT_RING_HCI_ACL = 2,
	BCM4377_ACK_RING_SCO = 3,
	BCM4377_EVENT_RING_SCO = 4,
};

enum {
	BCM4377_DOORBELL_CONTROL = 0,
	BCM4377_DOORBELL_HCI_H2D = 1,
	BCM4377_DOORBELL_HCI_D2H = 2,
	BCM4377_DOORBELL_ACL_H2D = 3,
	BCM4377_DOORBELL_ACL_D2H = 4,
	BCM4377_DOORBELL_SCO = 6,
};

enum {
	BCM4377_CONTROL_MSG_CREATE_XFER_RING = 1,
	BCM4377_CONTROL_MSG_CREATE_COMPLETION_RING = 2,
	BCM4377_CONTROL_MSG_DESTROY_XFER_RING = 3,
	BCM4377_CONTROL_MSG_DESTROY_COMPLETION_RING = 4,
};

#define BCM4377_XFER_RING_FLAG_PAYLOAD_MAPPED		(1 << 0)
#define BCM4377_XFER_RING_FLAG_PAYLOAD_IN_FOOTER	(1 << 1)
#define BCM4377_XFER_RING_FLAG_VIRTUAL				(1 << 7)
#define BCM4377_XFER_RING_FLAG_SYNC					(1 << 8)

// All of these are little endian, as is the chip.

/*!	An entry of a transfer ring: where its payload is (behind the entry,
	the "footer", or in a buffer of its own), how long, and the id that the
	acknowledgement will carry (generation of the ring and a number).
*/
struct bcm4377_xfer_ring_entry {
	uint8	flags;
	uint16	len;
	uint8	_unk0;
	uint64	payload;
	uint16	id;
	uint8	_unk1[2];
} _PACKED;

/*!	An entry of a completion ring: for which transfer ring and message, and
	the length of the data that came with it (behind the entry, or in the
	buffer of the transfer ring's message).
*/
struct bcm4377_completion_ring_entry {
	uint8	flags;
	uint8	_unk0;
	uint16	ring_id;
	uint16	msg_id;
	uint32	len;
	uint8	_unk1[6];
} _PACKED;

struct bcm4377_create_completion_ring_msg {
	uint8	msg_type;
	uint8	header_size;
	uint8	footer_size;
		// in words of 32 bits
	uint8	_unk0;
	uint16	id;
	uint16	id_again;
	uint64	ring_iova;
	uint16	n_elements;
	uint32	unk;
	uint8	_unk1[6];
	uint16	msi;
	uint16	intmod_delay;
	uint32	intmod_bytes;
	uint16	_unk2;
	uint32	_unk3;
	uint8	_unk4[10];
} _PACKED;

struct bcm4377_create_transfer_ring_msg {
	uint8	msg_type;
	uint8	header_size;
	uint8	footer_size;
	uint8	_unk0;
	uint16	ring_id;
	uint16	ring_id_again;
	uint64	ring_iova;
	uint8	_unk1[8];
	uint16	n_elements;
	uint16	completion_ring_id;
	uint16	doorbell;
	uint16	flags;
	uint8	_unk2[20];
} _PACKED;

//!	for transfer and completion rings alike
struct bcm4377_destroy_ring_msg {
	uint8	msg_type;
	uint8	_pad0;
	uint16	ring_id;
	uint8	_pad1[48];
} _PACKED;

/*!	The "Converged IPC" context: where everything else is. Its address goes
	into a register.
*/
struct bcm4377_context {
	uint16	version;
	uint16	size;
	uint32	enabled_caps;

	uint64	peripheral_info_addr;
		// 0x20 bytes the chip writes something to

	uint64	completion_ring_heads_addr;
	uint64	xfer_ring_tails_addr;
	uint64	completion_ring_tails_addr;
	uint64	xfer_ring_heads_addr;
	uint16	n_completion_rings;
	uint16	n_xfer_rings;

	uint64	control_completion_ring_addr;
	uint64	control_xfer_ring_addr;
	uint16	control_xfer_ring_n_entries;
	uint16	control_completion_ring_n_entries;
	uint16	control_xfer_ring_doorbell;
	uint16	control_completion_ring_doorbell;
	uint16	control_xfer_ring_msi;
	uint16	control_completion_ring_msi;
	uint8	control_xfer_ring_header_size;
	uint8	control_xfer_ring_footer_size;
	uint8	control_completion_ring_header_size;
	uint8	control_completion_ring_footer_size;

	uint16	_unk0;
	uint16	_unk1;

	uint64	scratch_pad;
	uint32	scratch_pad_size;

	uint32	_unk3;
} _PACKED;

struct bcm4377_ring_state {
	uint16	completion_ring_head[BCM4377_N_COMPLETION_RINGS];
	uint16	completion_ring_tail[BCM4377_N_COMPLETION_RINGS];
	uint16	xfer_ring_head[BCM4377_N_TRANSFER_RINGS];
	uint16	xfer_ring_tail[BCM4377_N_TRANSFER_RINGS];
};

static_assert(sizeof(bcm4377_xfer_ring_entry) == 0x10, "transfer entry");
static_assert(sizeof(bcm4377_completion_ring_entry) == 0x10,
	"completion entry");
static_assert(sizeof(bcm4377_create_completion_ring_msg)
	== BCM4377_CONTROL_MSG_SIZE, "create completion ring");
static_assert(sizeof(bcm4377_create_transfer_ring_msg)
	== BCM4377_CONTROL_MSG_SIZE, "create transfer ring");
static_assert(sizeof(bcm4377_destroy_ring_msg) == BCM4377_CONTROL_MSG_SIZE,
	"destroy ring");
static_assert(sizeof(bcm4377_context) == 0x68, "context");

// vendor commands
#define HCI_READ_BD_ADDR					0x1009
#define HCI_BCM_WRITE_BD_ADDR				0xfc01
#define HCI_BCM4378_SEND_CALIBRATION		0xfd97
#define HCI_BCM4378_SEND_PTB				0xfe0d
#define HCI_EVENT_COMMAND_COMPLETE			0x0e
#define HCI_EVENT_COMMAND_STATUS			0x0f
#define BCM4378_CALIBRATION_CHUNK_SIZE		0xe6
#define BCM4378_PTB_CHUNK_SIZE				0xcf

struct bcm4378_hci_send_calibration_cmd {
	uint8	unk;
	uint16	blocks_left;
	uint8	data[BCM4378_CALIBRATION_CHUNK_SIZE];
} _PACKED;

struct bcm4378_hci_send_ptb_cmd {
	uint16	blocks_left;
	uint8	data[BCM4378_PTB_CHUNK_SIZE];
} _PACKED;

static const bigtime_t kTimeout = 1000000;
static const bigtime_t kBootTimeout = 5000000;
static const bigtime_t kCommandTimeout = 10000000;
static const bigtime_t kBringUpPollInterval = 50000;
static const bigtime_t kIdlePollInterval = 1000000;
static const size_t kMaxFirmwareSize = 16 * 1024 * 1024;


/*!	What differs between the chips. */
struct chip_info {
	uint16		device_id;
	uint16		id;
	uint32		otp_offset;
		// in BAR0
	uint32		bar0_window1;
	uint32		bar0_window2;
	uint32		bar0_core2_window2;
	uint32		bar2_offset;
	bool		clear_pciecfg_subsystem_ctrl_bit19;
	// The steppings whose calibration data is the "beamforming" blob of
	// the device tree; the others take the plain one.
	const char*	beamforming_steppings[2];
	bool		always_beamforming;
};

// The BCM4377 of the last Intel Macs is in the reference too; it needs
// things this driver leaves out (no ASPM, another PTB command) and has no
// device tree to take its board type from.
static const chip_info kChips[] = {
	{ 0x5f69, 0x4378, 0x4120, 0x18002000, 0x1810a000, 0x18107000, 0, false,
		{ "b1", "b3" }, false },
	{ 0x5f71, 0x4387, 0x413c, 0x18002000, 0x18109000, 0x18106000, 0, true,
		{ "c2", NULL }, false },
	{ 0x5f72, 0x4388, 0x415c, 0x18002000, 0x18109000, 0x18106000, 0x200000,
		false, { NULL, NULL }, true },
};


struct dma_buffer {
	area_id		area;
	uint8*		address;
	uint64		device_address;
		// what the chip is told
	size_t		size;
	bool		mapped;
};

struct transfer_ring {
	uint8		ring_id;
	uint8		doorbell;
	uint8		completion_ring;
	size_t		payload_size;
		// behind each entry
	size_t		mapped_payload_size;
		// a buffer per message, for what is too large for that
	uint16		n_entries;
	bool		sync;
		// voice: no doorbell
	bool		is_virtual;
		// no memory: only its head says how much the chip may send
	bool		d2h_buffers_only;
		// empty buffers for what the chip sends
	bool		allow_wait;

	uint8		generation;
	bool		enabled;
	dma_buffer	ring;
	dma_buffer	payloads;
	uint32		msgids[BCM4377_MAX_RING_SIZE / 32];
		// the message ids in use
	sem_id		ack_sem;
	int32		waiting_msgid;
};

struct completion_ring {
	uint8		ring_id;
	uint16		payload_size;
	uint16		delay;
	uint16		n_entries;
	uint32		transfer_rings;
		// the transfer rings it may name, a bit each
	bool		enabled;
	dma_buffer	ring;
};


int32 api_version = B_CUR_DRIVER_API_VERSION;

static pci_module_info* sPci;
static pci_dma_module_info* sDma;
static bt_hci_module_info* sHci;
static net_buffer_module_info* sBuffers;

static const char* sDeviceNames[] = { DEVICE_PATH, NULL };

static pci_info sInfo;
static const chip_info* sChip;
// No function level reset by default. The reference resets the function at
// every probe, and on Linux that is harmless because the Wi-Fi driver resets
// the whole chip right after it. Here Wi-Fi is up long before Bluetooth is
// opened, and after a reset of this function alone the chip answered every
// read of BAR2 with a target abort (M1 iMac, BCM4378). The chip is reset as
// a whole anyway when the PCIe host bridge brings up the link (PERST#), so
// the first open finds the boot ROM. "function_reset true" in the driver
// settings brings the reference's behaviour back.
static bool sFunctionReset = false;
static pci_dma_info sDmaInfo;
static bool sTrace;

static mutex sLock = MUTEX_INITIALIZER(DRIVER_NAME);
static int32 sOpenCount;

// BAR0: registers; BAR2: the chip's memory
static volatile uint8* sBar0;
static size_t sBar0Size;
static area_id sBar0Area = -1;
static volatile uint8* sBar2;
static size_t sBar2Size;
static area_id sBar2Area = -1;
static uint32 sSavedBars[6];
static bool sBarsSaved;

static bool sMsiConfigured;
static bool sHandlerInstalled;
static uint32 sVector;
static int32 sInterrupts;

// the context, the ring heads and tails and the chip's 0x20 bytes
static dma_buffer sShared;
static bcm4377_context* sContext;
static bcm4377_ring_state* sRingState;
#define SHARED_RING_STATE_OFFSET		0x100
#define SHARED_PERIPHERAL_INFO_OFFSET	0x200

static completion_ring sControlAckRing;
static completion_ring sHciAclAckRing;
static completion_ring sHciAclEventRing;
static completion_ring sScoAckRing;
static completion_ring sScoEventRing;

static transfer_ring sControlH2DRing;
static transfer_ring sHciH2DRing;
static transfer_ring sHciD2HRing;
static transfer_ring sScoH2DRing;
static transfer_ring sScoD2HRing;
static transfer_ring sAclH2DRing;
static transfer_ring sAclD2HRing;

static transfer_ring* const kTransferRings[] = {
	&sControlH2DRing, &sHciH2DRing, &sHciD2HRing, &sScoH2DRing, &sScoD2HRing,
	&sAclH2DRing, &sAclD2HRing
};
static completion_ring* const kCompletionRings[] = {
	&sControlAckRing, &sHciAclAckRing, &sHciAclEventRing, &sScoAckRing,
	&sScoEventRing
};

// everything about the rings, and sReceiveBuffer
static mutex sRingLock = MUTEX_INITIALIZER(DRIVER_NAME " rings");
static uint8 sReceiveBuffer[MAX_ACL_PAYLOAD_SIZE];
static bool sRingsCreated;
static bool sChipDead;
	// it stopped answering control messages: no point in more of them

// the thread that looks at what the chip wrote
static sem_id sWorkSem = -1;
static thread_id sWorker = -1;
static volatile bool sRunning;
static volatile bool sPollStage;
static volatile bigtime_t sPollInterval = kIdlePollInterval;
static int32 sPolledWork;
	// things found when the thread looked without an interrupt having
	// said so; a few are a matter of timing, all of them are a dead MSI

// how far the chip has come
static volatile uint32 sBootStage;
static volatile uint32 sRtiStatus;
static sem_id sStageSem = -1;

// from the chip's OTP and the device tree
static char sStepping[BCM4377_OTP_MAX_PARAM_LEN];
static char sVendor[BCM4377_OTP_MAX_PARAM_LEN];
static char sBoardType[64];
static uint8* sCalibration;
static int sCalibrationSize;
static uint8 sAddress[6];
static bool sHaveAddress;

// HCI
static bool sReady;
	// set up; packets go up to the HCI layer
static hci_id sHciId = -1;
static bt_hci_statistics sStatistics;
static sem_id sSetupSem = -1;
static uint8 sSetupEvent[MAX_EVENT_PAYLOAD_SIZE];
static size_t sSetupEventSize;


//	#pragma mark - registers


static inline uint32
bar0_read32(uint32 offset)
{
	return B_LENDIAN_TO_HOST_INT32(*(volatile uint32*)(sBar0 + offset));
}


static inline void
bar0_write32(uint32 offset, uint32 value)
{
	*(volatile uint32*)(sBar0 + offset) = B_HOST_TO_LENDIAN_INT32(value);
}


static inline uint32
bar2_read32(uint32 offset)
{
	return B_LENDIAN_TO_HOST_INT32(
		*(volatile uint32*)(sBar2 + sChip->bar2_offset + offset));
}


static inline void
bar2_write32(uint32 offset, uint32 value)
{
	*(volatile uint32*)(sBar2 + sChip->bar2_offset + offset)
		= B_HOST_TO_LENDIAN_INT32(value);
}


static inline uint32
config_read(uint16 offset, uint8 size)
{
	return sPci->read_pci_config(sInfo.bus, sInfo.device, sInfo.function,
		offset, size);
}


static inline void
config_write(uint16 offset, uint8 size, uint32 value)
{
	sPci->write_pci_config(sInfo.bus, sInfo.device, sInfo.function, offset,
		size, value);
}


static void
ring_doorbell(uint8 doorbell, uint16 value)
{
	uint32 db = ((uint32)value << BCM4377_BAR0_DOORBELL_VALUE_SHIFT)
		| ((uint32)doorbell << BCM4377_BAR0_DOORBELL_IDX_SHIFT)
		| BCM4377_BAR0_DOORBELL_RING;
	TRACE("write %u to doorbell #%u (%#" B_PRIx32 ")\n", value, doorbell, db);
	bar0_write32(BCM4377_BAR0_DOORBELL, db);
}


//	#pragma mark - memory for the chip


/*!	Memory the chip may reach: contiguous, of whole pages of the IOMMU in
	front of the chip, mapped there, and below the chip's limit. The Macs'
	PCIe DMA is coherent with the CPUs' caches (the device tree's
	"dma-coherent"), so this is ordinary cached memory.
*/
static status_t
dma_allocate(const char* name, size_t size, dma_buffer& buffer)
{
	buffer.area = -1;
	buffer.address = NULL;
	buffer.mapped = false;

	size_t granule = sDmaInfo.translated ? sDmaInfo.granule : B_PAGE_SIZE;
	if (granule < B_PAGE_SIZE || (granule & (granule - 1)) != 0)
		return B_BAD_VALUE;
	size = ROUNDUP(size, granule);

	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = granule;
	if (!sDmaInfo.translated) {
		// the chip gets the physical address itself
		physicalRestrictions.high_address = BCM4377_DMA_LIMIT;
	}

	void* address;
	area_id area = create_area_etc(B_SYSTEM_TEAM, name, size, B_CONTIGUOUS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0, &virtualRestrictions,
		&physicalRestrictions, &address);
	if (area < 0)
		return area;

	physical_entry entry;
	status_t status = get_memory_map(address, size, &entry, 1);
	if (status == B_OK && entry.size < size)
		status = B_ERROR;
	if (status != B_OK) {
		delete_area(area);
		return status;
	}
	memset(address, 0, size);

	uint64 deviceAddress = entry.address;
	if (sDmaInfo.translated) {
		status = sDma->map(sInfo.bus, sInfo.device, sInfo.function,
			entry.address, size, 0, &deviceAddress);
		if (status != B_OK) {
			ERROR("no IOMMU mapping for %s (%" B_PRIuSIZE " bytes): %s\n",
				name, size, strerror(status));
			delete_area(area);
			return status;
		}
	}

	buffer.area = area;
	buffer.address = (uint8*)address;
	buffer.device_address = deviceAddress;
	buffer.size = size;
	buffer.mapped = sDmaInfo.translated;

	if (deviceAddress > BCM4377_DMA_LIMIT
		|| size > BCM4377_DMA_LIMIT - deviceAddress) {
		ERROR("%s is at %#" B_PRIx64 ", beyond what the chip reaches\n", name,
			deviceAddress);
		// (the caller frees it)
		return B_NO_MEMORY;
	}
	TRACE("%s: %" B_PRIuSIZE " bytes at %#" B_PRIx64 " for the chip\n", name,
		size, deviceAddress);
	return B_OK;
}


static void
dma_free(dma_buffer& buffer)
{
	if (buffer.address == NULL)
		return;
	if (buffer.mapped) {
		sDma->unmap(sInfo.bus, sInfo.device, sInfo.function,
			buffer.device_address, buffer.size);
	}
	delete_area(buffer.area);
	buffer.area = -1;
	buffer.address = NULL;
	buffer.mapped = false;
}


//	#pragma mark - rings


static inline bcm4377_xfer_ring_entry*
transfer_entry(transfer_ring& ring, uint32 index)
{
	return (bcm4377_xfer_ring_entry*)(ring.ring.address
		+ index * (sizeof(bcm4377_xfer_ring_entry) + ring.payload_size));
}


/*!	The number of a message id from an entry, if it is one of this
	generation of the ring.
*/
static bool
extract_msgid(transfer_ring& ring, uint16 rawMsgid, uint8& _msgid)
{
	uint8 generation = rawMsgid >> 8;
	uint8 msgid = rawMsgid & 0xff;
	if (generation != ring.generation) {
		ERROR("invalid message generation %u should be %u in entry for ring "
			"%u\n", generation, ring.generation, ring.ring_id);
		return false;
	}
	if (msgid >= ring.n_entries) {
		ERROR("invalid message id in entry for ring %u: %u > %u\n",
			ring.ring_id, msgid, ring.n_entries);
		return false;
	}
	_msgid = msgid;
	return true;
}


/*!	One complete packet from the chip, without a type byte. */
static void
deliver(bt_packet_t type, uint8* data, size_t length)
{
	if (type == BT_EVENT) {
		sStatistics.successfulRX++;
		if (!sReady) {
			// for setup_command()
			if (length <= sizeof(sSetupEvent)) {
				memcpy(sSetupEvent, data, length);
				sSetupEventSize = length;
				release_sem_etc(sSetupSem, 1, B_DO_NOT_RESCHEDULE);
			}
			return;
		}
		sHci->PostTransportPacket(sHciId, BT_EVENT, data, length);
	} else if (type == BT_ACL) {
		sStatistics.successfulRX++;
		if (sReady)
			sHci->PostTransportPacket(sHciId, BT_ACL, data, length);
	}
		// voice (SCO) has nowhere to go in this stack
}


/*!	Something from the chip: an event, ACL data or voice. Its data is behind
	the completion ring's entry, or in the buffer of the message the chip
	used up for it. Either way one more message of the transfer ring is the
	chip's to use: its head moves on. Called with sRingLock held.
*/
static void
handle_event(transfer_ring& ring, completion_ring& from, uint16 rawMsgid,
	uint8 entryFlags, bt_packet_t type, const uint8* payload, size_t length)
{
	bool valid = false;
	if (!ring.enabled) {
		ERROR("event for disabled transfer ring %u\n", ring.ring_id);
	} else if (ring.d2h_buffers_only
		&& (entryFlags & BCM4377_XFER_RING_FLAG_PAYLOAD_MAPPED) != 0) {
		uint8 msgid;
		if (!extract_msgid(ring, rawMsgid, msgid)) {
			// reported
		} else if (length > ring.mapped_payload_size) {
			ERROR("invalid payload len in event for ring %u: %" B_PRIuSIZE
				" > %" B_PRIuSIZE "\n", ring.ring_id, length,
				ring.mapped_payload_size);
		} else {
			payload = ring.payloads.address
				+ msgid * ring.mapped_payload_size;
			valid = true;
		}
	} else if (length > from.payload_size) {
		ERROR("invalid payload len in event for ring %u: %" B_PRIuSIZE
			" > %u\n", ring.ring_id, length, from.payload_size);
	} else
		valid = true;

	if (valid && length <= sizeof(sReceiveBuffer)) {
		// out of the shared memory before the chip gets it back
		memcpy(sReceiveBuffer, payload, length);
		sStatistics.bytesRX += length;
	} else
		valid = false;

	uint16 head = B_LENDIAN_TO_HOST_INT16(
		sRingState->xfer_ring_head[ring.ring_id]);
	head = (head + 1) % ring.n_entries;
	sRingState->xfer_ring_head[ring.ring_id] = B_HOST_TO_LENDIAN_INT16(head);
	memory_full_barrier();
	ring_doorbell(ring.doorbell, head);

	if (valid)
		deliver(type, sReceiveBuffer, length);
	else
		sStatistics.errorRX++;
}


/*!	The chip has taken a message. Called with sRingLock held. */
static void
handle_ack(transfer_ring& ring, uint16 rawMsgid)
{
	uint8 msgid;
	if (!extract_msgid(ring, rawMsgid, msgid))
		return;

	if ((ring.msgids[msgid / 32] & (1u << (msgid % 32))) == 0) {
		ERROR("invalid message id in ack for ring %u: %u is not used\n",
			ring.ring_id, msgid);
		return;
	}

	if (ring.allow_wait && ring.waiting_msgid == msgid) {
		ring.waiting_msgid = -1;
		release_sem_etc(ring.ack_sem, 1, B_DO_NOT_RESCHEDULE);
	}
	ring.msgids[msgid / 32] &= ~(1u << (msgid % 32));
}


static void
handle_completion(completion_ring& ring, uint16 position)
{
	if (position >= ring.n_entries) {
		ERROR("invalid offset %u for completion ring %u\n", position,
			ring.ring_id);
		return;
	}

	size_t entrySize = sizeof(bcm4377_completion_ring_entry)
		+ ring.payload_size;
	bcm4377_completion_ring_entry* entry = (bcm4377_completion_ring_entry*)
		(ring.ring.address + position * entrySize);
	const uint8* data = (const uint8*)(entry + 1);
	size_t dataLength = B_LENDIAN_TO_HOST_INT32(entry->len);
	uint16 msgid = B_LENDIAN_TO_HOST_INT16(entry->msg_id);
	uint16 transferRing = B_LENDIAN_TO_HOST_INT16(entry->ring_id);

	if (transferRing >= 32
		|| (ring.transfer_rings & (1u << transferRing)) == 0) {
		ERROR("invalid entry at offset %u for transfer ring %u in completion "
			"ring %u\n", position, transferRing, ring.ring_id);
		return;
	}
	TRACE("entry in completion ring %u for transfer ring %u with msg_id %#x, "
		"%" B_PRIuSIZE " bytes\n", ring.ring_id, transferRing, msgid,
		dataLength);

	switch (transferRing) {
		case BCM4377_XFER_RING_CONTROL:
			handle_ack(sControlH2DRing, msgid);
			break;
		case BCM4377_XFER_RING_HCI_H2D:
			handle_ack(sHciH2DRing, msgid);
			break;
		case BCM4377_XFER_RING_SCO_H2D:
			handle_ack(sScoH2DRing, msgid);
			break;
		case BCM4377_XFER_RING_ACL_H2D:
			handle_ack(sAclH2DRing, msgid);
			break;

		case BCM4377_XFER_RING_HCI_D2H:
			handle_event(sHciD2HRing, ring, msgid, entry->flags, BT_EVENT,
				data, dataLength);
			break;
		case BCM4377_XFER_RING_SCO_D2H:
			handle_event(sScoD2HRing, ring, msgid, entry->flags, BT_SCO, data,
				dataLength);
			break;
		case BCM4377_XFER_RING_ACL_D2H:
			handle_event(sAclD2HRing, ring, msgid, entry->flags, BT_ACL, data,
				dataLength);
			break;
	}
}


/*!	Takes what the chip has put into a completion ring. Called with
	sRingLock held. Returns whether there was anything.
*/
static bool
poll_completion_ring(completion_ring& ring)
{
	if (!ring.enabled)
		return false;

	uint16 tail = B_LENDIAN_TO_HOST_INT16(
		sRingState->completion_ring_tail[ring.ring_id]);
	bool any = false;

	// at most once around: a head that makes no sense must not keep us here
	for (uint32 i = 0; i < ring.n_entries; i++) {
		uint16 head = B_LENDIAN_TO_HOST_INT16(
			*(volatile uint16*)&sRingState->completion_ring_head[ring.ring_id]);
		if (tail == head)
			break;
		memory_read_barrier();

		handle_completion(ring, tail);
		any = true;

		tail = (tail + 1) % ring.n_entries;
		sRingState->completion_ring_tail[ring.ring_id]
			= B_HOST_TO_LENDIAN_INT16(tail);
	}
	return any;
}


/*!	Puts a message into a transfer ring and tells the chip. With \a wait,
	returns when the chip has acknowledged it (one waiter per ring).
*/
static status_t
enqueue(transfer_ring& ring, const void* data, size_t length, bool wait)
{
	if (length > ring.payload_size && length > ring.mapped_payload_size) {
		ERROR("payload len %" B_PRIuSIZE " is too large for ring %u (max is "
			"%" B_PRIuSIZE " or %" B_PRIuSIZE ")\n", length, ring.ring_id,
			ring.payload_size, ring.mapped_payload_size);
		return B_BAD_VALUE;
	}
	if ((wait && !ring.allow_wait) || ring.is_virtual)
		return B_BAD_VALUE;

	MutexLocker locker(sRingLock);
	if (ring.ring.address == NULL || sBar0 == NULL)
		return B_DEV_NOT_READY;

	uint16 head = B_LENDIAN_TO_HOST_INT16(
		sRingState->xfer_ring_head[ring.ring_id]);
	uint16 tail = B_LENDIAN_TO_HOST_INT16(
		sRingState->xfer_ring_tail[ring.ring_id]);
	if (head >= ring.n_entries) {
		ERROR("ring %u has an impossible head %u\n", ring.ring_id, head);
		return B_ERROR;
	}
	uint16 newHead = (head + 1) % ring.n_entries;
	if (newHead == tail) {
		ERROR("can't send message because ring %u is full\n", ring.ring_id);
		return B_BUSY;
	}

	int32 msgid = -1;
	for (int32 i = 0; i < ring.n_entries && msgid < 0; i++) {
		if ((ring.msgids[i / 32] & (1u << (i % 32))) == 0)
			msgid = i;
	}
	if (msgid < 0) {
		ERROR("can't find message id for ring %u\n", ring.ring_id);
		return B_BUSY;
	}
	ring.msgids[msgid / 32] |= 1u << (msgid % 32);

	uint16 rawMsgid = ((uint16)ring.generation << 8) | msgid;
	bcm4377_xfer_ring_entry* entry = transfer_entry(ring, head);
	memset(entry, 0, sizeof(*entry));
	entry->id = B_HOST_TO_LENDIAN_INT16(rawMsgid);
	entry->len = B_HOST_TO_LENDIAN_INT16(length);

	uint8* payload;
	if (length <= ring.payload_size) {
		entry->flags = BCM4377_XFER_RING_FLAG_PAYLOAD_IN_FOOTER;
		payload = (uint8*)(entry + 1);
	} else {
		entry->flags = BCM4377_XFER_RING_FLAG_PAYLOAD_MAPPED;
		entry->payload = B_HOST_TO_LENDIAN_INT64(ring.payloads.device_address
			+ msgid * ring.mapped_payload_size);
		payload = ring.payloads.address + msgid * ring.mapped_payload_size;
	}
	memcpy(payload, data, length);

	if (wait) {
		while (acquire_sem_etc(ring.ack_sem, 1, B_RELATIVE_TIMEOUT, 0)
				== B_OK) {
			// what a wait that timed out left behind
		}
		ring.waiting_msgid = msgid;
	}

	// The chip stops listening when it has been idle for a while; this
	// register wakes it.
	bar0_write32(BCM4377_BAR0_SLEEP_CONTROL,
		BCM4377_BAR0_SLEEP_CONTROL_AWAKE);

	TRACE("updating head for transfer queue #%u to %u (msg_id %#x, %"
		B_PRIuSIZE " bytes)\n", ring.ring_id, newHead, rawMsgid, length);
	memory_full_barrier();
	sRingState->xfer_ring_head[ring.ring_id]
		= B_HOST_TO_LENDIAN_INT16(newHead);
	memory_full_barrier();

	if (!ring.sync)
		ring_doorbell(ring.doorbell, newHead);

	if (!wait)
		return B_OK;

	locker.Unlock();
	status_t status = acquire_sem_etc(ring.ack_sem, 1, B_RELATIVE_TIMEOUT,
		kTimeout);
	locker.Lock();
	if (ring.waiting_msgid == msgid)
		ring.waiting_msgid = -1;
	return status;
}


static status_t
create_completion_ring(completion_ring& ring)
{
	if (ring.enabled) {
		ERROR("completion ring %u already enabled\n", ring.ring_id);
		return B_OK;
	}

	memset(ring.ring.address, 0, ring.n_entries
		* (sizeof(bcm4377_completion_ring_entry) + ring.payload_size));

	bcm4377_create_completion_ring_msg message;
	memset(&message, 0, sizeof(message));
	message.msg_type = BCM4377_CONTROL_MSG_CREATE_COMPLETION_RING;
	message.id = B_HOST_TO_LENDIAN_INT16(ring.ring_id);
	message.id_again = B_HOST_TO_LENDIAN_INT16(ring.ring_id);
	message.ring_iova = B_HOST_TO_LENDIAN_INT64(ring.ring.device_address);
	message.n_elements = B_HOST_TO_LENDIAN_INT16(ring.n_entries);
	message.intmod_bytes = B_HOST_TO_LENDIAN_INT32(0xffffffff);
	message.unk = B_HOST_TO_LENDIAN_INT32(0xffffffff);
	message.intmod_delay = B_HOST_TO_LENDIAN_INT16(ring.delay);
	message.footer_size = ring.payload_size / 4;

	status_t status = enqueue(sControlH2DRing, &message, sizeof(message),
		true);
	if (status == B_OK) {
		MutexLocker locker(sRingLock);
		ring.enabled = true;
	}
	return status;
}


static status_t
destroy_completion_ring(completion_ring& ring)
{
	bcm4377_destroy_ring_msg message;
	memset(&message, 0, sizeof(message));
	message.msg_type = BCM4377_CONTROL_MSG_DESTROY_COMPLETION_RING;
	message.ring_id = B_HOST_TO_LENDIAN_INT16(ring.ring_id);

	status_t status = enqueue(sControlH2DRing, &message, sizeof(message),
		true);
	if (status != B_OK)
		ERROR("failed to destroy completion ring %u\n", ring.ring_id);

	MutexLocker locker(sRingLock);
	ring.enabled = false;
	return status;
}


static status_t
create_transfer_ring(transfer_ring& ring)
{
	uint16 flags = 0;
	if (ring.is_virtual)
		flags |= BCM4377_XFER_RING_FLAG_VIRTUAL;
	if (ring.sync)
		flags |= BCM4377_XFER_RING_FLAG_SYNC;

	bcm4377_create_transfer_ring_msg message;
	memset(&message, 0, sizeof(message));
	message.msg_type = BCM4377_CONTROL_MSG_CREATE_XFER_RING;
	message.ring_id = B_HOST_TO_LENDIAN_INT16(ring.ring_id);
	message.ring_id_again = B_HOST_TO_LENDIAN_INT16(ring.ring_id);
	message.ring_iova = B_HOST_TO_LENDIAN_INT64(ring.ring.device_address);
		// 0 for a ring without memory
	message.n_elements = B_HOST_TO_LENDIAN_INT16(ring.n_entries);
	message.completion_ring_id
		= B_HOST_TO_LENDIAN_INT16(ring.completion_ring);
	message.doorbell = B_HOST_TO_LENDIAN_INT16(ring.doorbell);
	message.flags = B_HOST_TO_LENDIAN_INT16(flags);
	message.footer_size = ring.payload_size / 4;

	{
		MutexLocker locker(sRingLock);
		sRingState->xfer_ring_head[ring.ring_id] = 0;
		sRingState->xfer_ring_tail[ring.ring_id] = 0;
		ring.generation++;
		memset(ring.msgids, 0, sizeof(ring.msgids));
	}

	status_t status = enqueue(sControlH2DRing, &message, sizeof(message),
		true);
	if (status != B_OK) {
		// (the reference goes on and rings the doorbell all the same)
		return status;
	}

	MutexLocker locker(sRingLock);
	if (ring.d2h_buffers_only) {
		// every entry offers the chip a buffer
		for (uint32 i = 0; i < ring.n_entries; i++) {
			bcm4377_xfer_ring_entry* entry = transfer_entry(ring, i);
			uint16 rawMsgid = ((uint16)ring.generation << 8) | i;

			memset(entry, 0, sizeof(*entry));
			entry->id = B_HOST_TO_LENDIAN_INT16(rawMsgid);
			entry->len = B_HOST_TO_LENDIAN_INT16(ring.mapped_payload_size);
			entry->flags = BCM4377_XFER_RING_FLAG_PAYLOAD_MAPPED;
			entry->payload = B_HOST_TO_LENDIAN_INT64(
				ring.payloads.device_address + i * ring.mapped_payload_size);
		}
	}

	// In the direction from the chip, the head is how many messages the
	// chip may answer in its completion ring: give it some to start with.
	if (ring.is_virtual || ring.d2h_buffers_only) {
		memory_full_barrier();
		sRingState->xfer_ring_head[ring.ring_id]
			= B_HOST_TO_LENDIAN_INT16(0xf);
		memory_full_barrier();
		ring_doorbell(ring.doorbell, 0xf);
	}

	ring.enabled = true;
	return B_OK;
}


static status_t
destroy_transfer_ring(transfer_ring& ring)
{
	bcm4377_destroy_ring_msg message;
	memset(&message, 0, sizeof(message));
	message.msg_type = BCM4377_CONTROL_MSG_DESTROY_XFER_RING;
	message.ring_id = B_HOST_TO_LENDIAN_INT16(ring.ring_id);

	status_t status = enqueue(sControlH2DRing, &message, sizeof(message),
		true);
	if (status != B_OK)
		ERROR("failed to destroy transfer ring %u\n", ring.ring_id);

	MutexLocker locker(sRingLock);
	ring.enabled = false;
	return status;
}


static status_t
allocate_transfer_ring(transfer_ring& ring, const char* name)
{
	ring.payload_size = ROUNDUP(ring.payload_size, 4);
	ring.mapped_payload_size = ROUNDUP(ring.mapped_payload_size, 4);
	ring.generation = 0;
	ring.enabled = false;
	ring.waiting_msgid = -1;
	ring.ack_sem = -1;
	ring.ring.area = -1;
	ring.ring.address = NULL;
	ring.ring.device_address = 0;
	ring.payloads.area = -1;
	ring.payloads.address = NULL;
	memset(ring.msgids, 0, sizeof(ring.msgids));

	if (ring.payload_size > BCM4377_XFER_RING_MAX_INPLACE_PAYLOAD_SIZE
		|| ring.n_entries > BCM4377_MAX_RING_SIZE
		|| (ring.is_virtual && ring.allow_wait)) {
		return B_BAD_VALUE;
	}
	if (ring.d2h_buffers_only && (ring.is_virtual || ring.payload_size != 0
			|| ring.mapped_payload_size == 0)) {
		return B_BAD_VALUE;
	}
	if (ring.is_virtual)
		return B_OK;

	char areaName[B_OS_NAME_LENGTH];
	snprintf(areaName, sizeof(areaName), DRIVER_NAME " %s ring", name);
	status_t status = dma_allocate(areaName, ring.n_entries
		* (ring.payload_size + sizeof(bcm4377_xfer_ring_entry)), ring.ring);
	if (status != B_OK)
		return status;

	if (ring.allow_wait) {
		ring.ack_sem = create_sem(0, DRIVER_NAME " ack");
		if (ring.ack_sem < 0)
			return ring.ack_sem;
	}

	if (ring.mapped_payload_size != 0) {
		snprintf(areaName, sizeof(areaName), DRIVER_NAME " %s data", name);
		status = dma_allocate(areaName,
			ring.n_entries * ring.mapped_payload_size, ring.payloads);
		if (status != B_OK)
			return status;
	}
	return B_OK;
}


static status_t
allocate_completion_ring(completion_ring& ring, const char* name)
{
	ring.payload_size = ROUNDUP(ring.payload_size, 4);
	ring.enabled = false;
	ring.ring.area = -1;
	ring.ring.address = NULL;
	if (ring.payload_size > BCM4377_XFER_RING_MAX_INPLACE_PAYLOAD_SIZE
		|| ring.n_entries > BCM4377_MAX_RING_SIZE) {
		return B_BAD_VALUE;
	}

	char areaName[B_OS_NAME_LENGTH];
	snprintf(areaName, sizeof(areaName), DRIVER_NAME " %s ring", name);
	return dma_allocate(areaName, ring.n_entries * (ring.payload_size
		+ sizeof(bcm4377_completion_ring_entry)), ring.ring);
}


/*!	The rings as the firmware wants them. The reference notes that much of
	this only looks like a choice: doorbells, ring ids and which transfer
	ring answers in which completion ring are fixed in the firmware.
*/
static status_t
prepare_rings()
{
	memset(&sControlAckRing, 0, sizeof(sControlAckRing));
	sControlAckRing.ring_id = BCM4377_ACK_RING_CONTROL;
	sControlAckRing.n_entries = 32;
	sControlAckRing.transfer_rings = 1u << BCM4377_XFER_RING_CONTROL;

	memset(&sHciAclAckRing, 0, sizeof(sHciAclAckRing));
	sHciAclAckRing.ring_id = BCM4377_ACK_RING_HCI_ACL;
	sHciAclAckRing.n_entries = 2 * BCM4377_RING_N_ENTRIES;
	sHciAclAckRing.transfer_rings = (1u << BCM4377_XFER_RING_HCI_H2D)
		| (1u << BCM4377_XFER_RING_ACL_H2D);
	sHciAclAckRing.delay = 1000;

	// Events fit behind the entries; an ACL packet that does not comes in
	// one of the buffers of the ACL ring.
	memset(&sHciAclEventRing, 0, sizeof(sHciAclEventRing));
	sHciAclEventRing.ring_id = BCM4377_EVENT_RING_HCI_ACL;
	sHciAclEventRing.payload_size = MAX_EVENT_PAYLOAD_SIZE;
	sHciAclEventRing.n_entries = 2 * BCM4377_RING_N_ENTRIES;
	sHciAclEventRing.transfer_rings = (1u << BCM4377_XFER_RING_HCI_D2H)
		| (1u << BCM4377_XFER_RING_ACL_D2H);
	sHciAclEventRing.delay = 1000;

	memset(&sScoAckRing, 0, sizeof(sScoAckRing));
	sScoAckRing.ring_id = BCM4377_ACK_RING_SCO;
	sScoAckRing.n_entries = BCM4377_RING_N_ENTRIES;
	sScoAckRing.transfer_rings = 1u << BCM4377_XFER_RING_SCO_H2D;

	memset(&sScoEventRing, 0, sizeof(sScoEventRing));
	sScoEventRing.ring_id = BCM4377_EVENT_RING_SCO;
	sScoEventRing.payload_size = MAX_SCO_PAYLOAD_SIZE;
	sScoEventRing.n_entries = BCM4377_RING_N_ENTRIES;
	sScoEventRing.transfer_rings = 1u << BCM4377_XFER_RING_SCO_D2H;

	memset(&sControlH2DRing, 0, sizeof(sControlH2DRing));
	sControlH2DRing.ring_id = BCM4377_XFER_RING_CONTROL;
	sControlH2DRing.doorbell = BCM4377_DOORBELL_CONTROL;
	sControlH2DRing.payload_size = BCM4377_CONTROL_MSG_SIZE;
	sControlH2DRing.completion_ring = BCM4377_ACK_RING_CONTROL;
	sControlH2DRing.allow_wait = true;
	sControlH2DRing.n_entries = BCM4377_RING_N_ENTRIES;

	memset(&sHciH2DRing, 0, sizeof(sHciH2DRing));
	sHciH2DRing.ring_id = BCM4377_XFER_RING_HCI_H2D;
	sHciH2DRing.doorbell = BCM4377_DOORBELL_HCI_H2D;
	sHciH2DRing.payload_size = MAX_EVENT_PAYLOAD_SIZE;
	sHciH2DRing.completion_ring = BCM4377_ACK_RING_HCI_ACL;
	sHciH2DRing.n_entries = BCM4377_RING_N_ENTRIES;

	memset(&sHciD2HRing, 0, sizeof(sHciD2HRing));
	sHciD2HRing.ring_id = BCM4377_XFER_RING_HCI_D2H;
	sHciD2HRing.doorbell = BCM4377_DOORBELL_HCI_D2H;
	sHciD2HRing.completion_ring = BCM4377_EVENT_RING_HCI_ACL;
	sHciD2HRing.is_virtual = true;
	sHciD2HRing.n_entries = BCM4377_RING_N_ENTRIES;

	memset(&sScoH2DRing, 0, sizeof(sScoH2DRing));
	sScoH2DRing.ring_id = BCM4377_XFER_RING_SCO_H2D;
	sScoH2DRing.doorbell = BCM4377_DOORBELL_SCO;
	sScoH2DRing.payload_size = MAX_SCO_PAYLOAD_SIZE;
	sScoH2DRing.completion_ring = BCM4377_ACK_RING_SCO;
	sScoH2DRing.sync = true;
	sScoH2DRing.n_entries = BCM4377_RING_N_ENTRIES;

	memset(&sScoD2HRing, 0, sizeof(sScoD2HRing));
	sScoD2HRing.ring_id = BCM4377_XFER_RING_SCO_D2H;
	sScoD2HRing.doorbell = BCM4377_DOORBELL_SCO;
	sScoD2HRing.completion_ring = BCM4377_EVENT_RING_SCO;
	sScoD2HRing.is_virtual = true;
	sScoD2HRing.sync = true;
	sScoD2HRing.n_entries = BCM4377_RING_N_ENTRIES;

	// the largest ACL packet does not fit behind an entry: buffers
	memset(&sAclH2DRing, 0, sizeof(sAclH2DRing));
	sAclH2DRing.ring_id = BCM4377_XFER_RING_ACL_H2D;
	sAclH2DRing.doorbell = BCM4377_DOORBELL_ACL_H2D;
	sAclH2DRing.mapped_payload_size = MAX_ACL_PAYLOAD_SIZE;
	sAclH2DRing.completion_ring = BCM4377_ACK_RING_HCI_ACL;
	sAclH2DRing.n_entries = BCM4377_RING_N_ENTRIES;

	// only empty buffers, for the ACL packets from the chip that do not
	// fit behind an entry of the event ring
	memset(&sAclD2HRing, 0, sizeof(sAclD2HRing));
	sAclD2HRing.ring_id = BCM4377_XFER_RING_ACL_D2H;
	sAclD2HRing.doorbell = BCM4377_DOORBELL_ACL_D2H;
	sAclD2HRing.completion_ring = BCM4377_EVENT_RING_HCI_ACL;
	sAclD2HRing.d2h_buffers_only = true;
	sAclD2HRing.mapped_payload_size = MAX_ACL_PAYLOAD_SIZE;
	sAclD2HRing.n_entries = BCM4377_RING_N_ENTRIES;

	static const char* const kTransferNames[] = { "control", "command",
		"event", "voice out", "voice in", "data out", "data in" };
	static const char* const kCompletionNames[] = { "control ack",
		"command ack", "events", "voice ack", "voice" };

	for (size_t i = 0; i < B_COUNT_OF(kTransferRings); i++) {
		status_t status = allocate_transfer_ring(*kTransferRings[i],
			kTransferNames[i]);
		if (status != B_OK)
			return status;
	}
	for (size_t i = 0; i < B_COUNT_OF(kCompletionRings); i++) {
		status_t status = allocate_completion_ring(*kCompletionRings[i],
			kCompletionNames[i]);
		if (status != B_OK)
			return status;
	}
	return B_OK;
}


static void
free_rings()
{
	for (size_t i = 0; i < B_COUNT_OF(kTransferRings); i++) {
		transfer_ring& ring = *kTransferRings[i];
		dma_free(ring.ring);
		dma_free(ring.payloads);
		if (ring.ack_sem >= 0)
			delete_sem(ring.ack_sem);
		ring.ack_sem = -1;
		ring.enabled = false;
	}
	for (size_t i = 0; i < B_COUNT_OF(kCompletionRings); i++) {
		dma_free(kCompletionRings[i]->ring);
		kCompletionRings[i]->enabled = false;
	}
}


/*!	Nothing allocated: what take_down() may meet after a start that did
	not get far.
*/
static void
clear_state()
{
	for (size_t i = 0; i < B_COUNT_OF(kTransferRings); i++) {
		transfer_ring& ring = *kTransferRings[i];
		memset(&ring, 0, sizeof(ring));
		ring.ring.area = ring.payloads.area = -1;
		ring.ack_sem = -1;
		ring.waiting_msgid = -1;
	}
	for (size_t i = 0; i < B_COUNT_OF(kCompletionRings); i++) {
		memset(kCompletionRings[i], 0, sizeof(completion_ring));
		kCompletionRings[i]->ring.area = -1;
	}
	memset(&sShared, 0, sizeof(sShared));
	sShared.area = -1;
	sContext = NULL;
	sRingState = NULL;
}


static status_t
init_context()
{
	status_t status = dma_allocate(DRIVER_NAME " context",
		SHARED_PERIPHERAL_INFO_OFFSET + 0x20, sShared);
	if (status != B_OK)
		return status;

	sContext = (bcm4377_context*)sShared.address;
	sRingState = (bcm4377_ring_state*)(sShared.address
		+ SHARED_RING_STATE_OFFSET);
	const uint64 ringState = sShared.device_address
		+ SHARED_RING_STATE_OFFSET;

	sContext->version = B_HOST_TO_LENDIAN_INT16(1);
	sContext->size = B_HOST_TO_LENDIAN_INT16(sizeof(*sContext));
	sContext->enabled_caps = B_HOST_TO_LENDIAN_INT32(2);

	// The chip writes 0x20 bytes of something here; it only has to exist.
	sContext->peripheral_info_addr = B_HOST_TO_LENDIAN_INT64(
		sShared.device_address + SHARED_PERIPHERAL_INFO_OFFSET);

	sContext->xfer_ring_heads_addr = B_HOST_TO_LENDIAN_INT64(ringState
		+ offsetof(bcm4377_ring_state, xfer_ring_head));
	sContext->xfer_ring_tails_addr = B_HOST_TO_LENDIAN_INT64(ringState
		+ offsetof(bcm4377_ring_state, xfer_ring_tail));
	sContext->completion_ring_heads_addr = B_HOST_TO_LENDIAN_INT64(ringState
		+ offsetof(bcm4377_ring_state, completion_ring_head));
	sContext->completion_ring_tails_addr = B_HOST_TO_LENDIAN_INT64(ringState
		+ offsetof(bcm4377_ring_state, completion_ring_tail));

	sContext->n_completion_rings
		= B_HOST_TO_LENDIAN_INT16(BCM4377_N_COMPLETION_RINGS);
	sContext->n_xfer_rings
		= B_HOST_TO_LENDIAN_INT16(BCM4377_N_TRANSFER_RINGS);

	sContext->control_completion_ring_addr
		= B_HOST_TO_LENDIAN_INT64(sControlAckRing.ring.device_address);
	sContext->control_completion_ring_n_entries
		= B_HOST_TO_LENDIAN_INT16(sControlAckRing.n_entries);
	sContext->control_completion_ring_doorbell
		= B_HOST_TO_LENDIAN_INT16(0xffff);
	sContext->control_completion_ring_msi = 0;
	sContext->control_completion_ring_header_size = 0;
	sContext->control_completion_ring_footer_size = 0;

	sContext->control_xfer_ring_addr
		= B_HOST_TO_LENDIAN_INT64(sControlH2DRing.ring.device_address);
	sContext->control_xfer_ring_n_entries
		= B_HOST_TO_LENDIAN_INT16(sControlH2DRing.n_entries);
	sContext->control_xfer_ring_doorbell
		= B_HOST_TO_LENDIAN_INT16(sControlH2DRing.doorbell);
	sContext->control_xfer_ring_msi = 0;
	sContext->control_xfer_ring_header_size = 0;
	sContext->control_xfer_ring_footer_size
		= sControlH2DRing.payload_size / 4;

	TRACE("context initialized at %#" B_PRIx64 "\n", sShared.device_address);
	return B_OK;
}


//	#pragma mark - interrupt and worker


static int32
handle_msi(void* data)
{
	// An MSI of our own: nothing to acknowledge and no one to share with.
	atomic_add(&sInterrupts, 1);
	release_sem_etc(sWorkSem, 1, B_DO_NOT_RESCHEDULE);
	return B_INVOKE_SCHEDULER;
}


/*!	Looks at what the chip has done: its boot stage and "RTI" status (the
	registers are only read after an interrupt or while someone waits for
	them to change), and the completion rings.
*/
static void
service(bool interrupted)
{
	if (interrupted || sPollStage) {
		uint32 bootStage = bar2_read32(BCM4377_BAR2_BOOTSTAGE);
		uint32 rtiStatus = bar2_read32(BCM4377_BAR2_RTI_STATUS);
		if (bootStage != sBootStage || rtiStatus != sRtiStatus) {
			INFO("bootstage = %" B_PRIu32 " -> %" B_PRIu32 ", rti state = %"
				B_PRIu32 " -> %" B_PRIu32 "\n", sBootStage, bootStage,
				sRtiStatus, rtiStatus);
			if (rtiStatus > 2)
				ERROR("RTI status is %" B_PRIu32 "\n", rtiStatus);
			if (!interrupted)
				atomic_add(&sPolledWork, 1);
			sBootStage = bootStage;
			sRtiStatus = rtiStatus;
			release_sem(sStageSem);
		}
	}

	MutexLocker locker(sRingLock);
	bool any = poll_completion_ring(sControlAckRing);
	any |= poll_completion_ring(sHciAclEventRing);
	any |= poll_completion_ring(sHciAclAckRing);
	any |= poll_completion_ring(sScoAckRing);
	any |= poll_completion_ring(sScoEventRing);
	if (any && !interrupted)
		atomic_add(&sPolledWork, 1);
}


static status_t
worker_thread(void* data)
{
	while (sRunning) {
		status_t status = acquire_sem_etc(sWorkSem, 1, B_RELATIVE_TIMEOUT,
			sPollInterval);
		if (!sRunning)
			break;

		bool interrupted = status == B_OK;
		if (interrupted) {
			// several interrupts are one look
			int32 count;
			if (get_sem_count(sWorkSem, &count) == B_OK && count > 0)
				acquire_sem_etc(sWorkSem, count, B_RELATIVE_TIMEOUT, 0);
		}
		service(interrupted);
	}
	return B_OK;
}


/*!	Waits for the chip to reach a boot stage, or an RTI status (a negative
	value: whatever it is).
*/
static status_t
wait_for_stage(int32 bootStage, int32 rtiStatus, bigtime_t timeout)
{
	bigtime_t end = system_time() + timeout;
	while (true) {
		if ((bootStage < 0 || sBootStage == (uint32)bootStage)
			&& (rtiStatus < 0 || sRtiStatus == (uint32)rtiStatus)) {
			return B_OK;
		}
		bigtime_t left = end - system_time();
		if (left <= 0)
			return B_TIMED_OUT;
		acquire_sem_etc(sStageSem, 1, B_RELATIVE_TIMEOUT, left);
	}
}


//	#pragma mark - starting the chip


/*!	Resets the function, so that the chip is in its boot ROM whatever ran
	on it before (the reference resets it at every probe). The reset takes
	the base registers along; they are put back.
*/
static status_t
reset_function()
{
	if (!sBarsSaved) {
		for (int i = 0; i < 6; i++)
			sSavedBars[i] = config_read(PCI_base_registers + i * 4, 4);
		sBarsSaved = true;
	}
	uint8 interruptLine = config_read(PCI_interrupt_line, 1);

	// nothing of the chip's on the bus while it goes away
	config_write(PCI_command, 2, PCI_command_int_disable);

	const char* how = NULL;
	uint8 offset;
	if (sPci->find_pci_capability(sInfo.bus, sInfo.device, sInfo.function,
			PCI_cap_id_pcie, &offset) == B_OK
		&& (config_read(offset + PCIE_DEVICE_CAPABILITIES, 4)
			& PCIE_DEVICE_CAPABILITIES_FLR) != 0) {
		for (int i = 0; i < 10; i++) {
			if ((config_read(offset + PCIE_DEVICE_STATUS, 2)
					& PCIE_DEVICE_STATUS_PENDING) == 0) {
				break;
			}
			snooze(10000);
		}
		uint16 control = config_read(offset + PCIE_DEVICE_CONTROL, 2);
		config_write(offset + PCIE_DEVICE_CONTROL, 2,
			control | PCIE_DEVICE_CONTROL_FLR);
		snooze(100000);
		how = "function level reset";
	} else if (sPci->find_pci_capability(sInfo.bus, sInfo.device,
			sInfo.function, PCI_cap_id_pm, &offset) == B_OK
		&& (config_read(offset + PCI_pm_status, 2) & PCI_PM_NO_SOFT_RESET)
			== 0) {
		// through D3hot and back
		uint16 status = config_read(offset + PCI_pm_status, 2)
			& ~PCI_pm_mask;
		config_write(offset + PCI_pm_status, 2, status | PCI_pm_state_d3);
		snooze(20000);
		config_write(offset + PCI_pm_status, 2, status | PCI_pm_state_d0);
		snooze(20000);
		how = "power state reset";
	}

	// the function answers again
	bool back = false;
	for (int i = 0; i < 100 && !back; i++) {
		back = config_read(PCI_vendor_id, 2) == PCI_VENDOR_BROADCOM;
		if (!back)
			snooze(10000);
	}
	if (!back) {
		ERROR("the function does not come back from its reset\n");
		return B_DEV_NOT_READY;
	}

	for (int i = 0; i < 6; i++)
		config_write(PCI_base_registers + i * 4, 4, sSavedBars[i]);
	config_write(PCI_interrupt_line, 1, interruptLine);

	if (how == NULL) {
		ERROR("no way to reset the function (no FLR, no soft reset): going "
			"on without\n");
	} else
		INFO("%s\n", how);

	// Touching a BAR too early crashes the chip; the reference found 50 ms
	// to be the least and waits twice that.
	snooze(100000);
	return B_OK;
}


/*!	Where the windows of the BARs look. */
static void
init_configuration()
{
	config_write(BCM4377_PCIECFG_BAR0_WINDOW1, 4, sChip->bar0_window1);
	config_write(BCM4377_PCIECFG_BAR0_WINDOW2, 4, sChip->bar0_window2);
	config_write(BCM4377_PCIECFG_BAR0_CORE2_WINDOW1, 4,
		BCM4377_PCIECFG_BAR0_CORE2_WINDOW1_DEFAULT);
	config_write(BCM4377_PCIECFG_BAR0_CORE2_WINDOW2, 4,
		sChip->bar0_core2_window2);
	config_write(BCM4377_PCIECFG_BAR2_WINDOW, 4,
		BCM4377_PCIECFG_BAR2_WINDOW_DEFAULT);

	uint32 control = config_read(BCM4377_PCIECFG_SUBSYSTEM_CTRL, 4);
	if (sChip->clear_pciecfg_subsystem_ctrl_bit19)
		control &= ~(1u << 19);
	control |= 1u << 16;
	config_write(BCM4377_PCIECFG_SUBSYSTEM_CTRL, 4, control);
}


static status_t
map_bar(int index, const char* name, volatile uint8*& _address,
	size_t& _size, area_id& _area)
{
	if ((sInfo.u.h0.base_register_flags[index] & PCI_address_space) != 0)
		return B_BAD_VALUE;

	phys_addr_t base = sInfo.u.h0.base_registers[index];
	uint64 size = sInfo.u.h0.base_register_sizes[index];
	if ((sInfo.u.h0.base_register_flags[index] & PCI_address_type)
			== PCI_address_type_64) {
		base |= (uint64)sInfo.u.h0.base_registers[index + 1] << 32;
		size |= (uint64)sInfo.u.h0.base_register_sizes[index + 1] << 32;
	}
	if (base == 0 || size == 0)
		return B_BAD_VALUE;

	void* address;
	_area = map_physical_memory(name, base, size, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (_area < 0)
		return _area;
	_address = (volatile uint8*)address;
	_size = size;
	return B_OK;
}


/*!	"s=B1" of the chip's parameters, "V=u" of the board's. */
static status_t
parse_otp_string(const char* string, bool chipParameters)
{
	const char* p = string;
	while (*p == ' ')
		p++;
	while (*p != '\0') {
		char tag = *p++;
		if (*p++ != '=')
			return B_BAD_DATA;

		const char* end = p;
		while (*end != '\0' && *end != ' ')
			end++;
		size_t length = end - p;
		if (length > BCM4377_OTP_MAX_PARAM_LEN - 1)
			return B_BAD_DATA;

		if (chipParameters && tag == 's') {
			for (size_t i = 0; i < length; i++)
				sStepping[i] = tolower(p[i]);
			sStepping[length] = '\0';
		} else if (!chipParameters && tag == 'V') {
			memcpy(sVendor, p, length);
			sVendor[length] = '\0';
		}

		p = end;
		while (*p == ' ')
			p++;
	}
	return B_OK;
}


static status_t
parse_otp_sys_vendor(const uint8* otp, size_t size)
{
	// a header of four bytes and two strings, each with its terminator
	if (size < 6 || (otp[0] | (otp[1] << 8) | (otp[2] << 16)
			| ((uint32)otp[3] << 24)) != BCM4377_OTP_VENDOR_HDR) {
		return B_BAD_DATA;
	}

	size_t index = 4;
	const char* chipParameters = (const char*)otp + index;
	index += strnlen(chipParameters, size - index) + 1;
	if (index >= size)
		return B_BAD_DATA;

	const char* boardParameters = (const char*)otp + index;
	index += strnlen(boardParameters, size - index);
	if (index >= size)
		return B_BAD_DATA;

	INFO("OTP: chip \"%s\", board \"%s\"\n", chipParameters, boardParameters);

	status_t status = parse_otp_string(chipParameters, true);
	if (status == B_OK)
		status = parse_otp_string(boardParameters, false);
	if (status != B_OK)
		return status;
	if (sStepping[0] == '\0' || sVendor[0] == '\0')
		return B_BAD_DATA;
	return B_OK;
}


/*!	The chip's one-time programmable memory: which stepping it is and who
	made the module's antenna, for the names of the firmware files.
*/
static status_t
parse_otp()
{
	if (sChip->otp_offset + BCM4377_OTP_SIZE > sBar0Size)
		return B_BAD_VALUE;

	uint8 otp[BCM4377_OTP_SIZE + 1];
	for (int i = 0; i < BCM4377_OTP_SIZE; i++)
		otp[i] = *(volatile uint8*)(sBar0 + sChip->otp_offset + i);
	otp[BCM4377_OTP_SIZE] = 0;

	sStepping[0] = '\0';
	sVendor[0] = '\0';
	status_t status = B_ENTRY_NOT_FOUND;
	int i = 0;
	while (i < BCM4377_OTP_SIZE - 1) {
		uint8 type = otp[i];
		uint8 length = otp[i + 1];
		if (type == 0 || i + 2 + length > BCM4377_OTP_SIZE)
			break;

		TRACE("OTP @ %#x (%u): type %#x\n", i, length, type);
		if (type == BCM4377_OTP_SYS_VENDOR)
			status = parse_otp_sys_vendor(otp + i + 2, length);
		i += 2 + length;
	}

	if (status != B_OK) {
		ERROR("no stepping and vendor in the OTP (%s); it starts with %02x "
			"%02x %02x %02x %02x %02x %02x %02x\n", strerror(status), otp[0],
			otp[1], otp[2], otp[3], otp[4], otp[5], otp[6], otp[7]);
	}
	return status;
}


/*!	Reads brcmbt<chip><stepping>-<board>-<vendor>.<suffix>, or the one
	without the vendor.
*/
static status_t
read_firmware(const char* suffix, uint8*& _data, size_t& _size)
{
	static const directory_which kPlaces[] = {
		B_SYSTEM_NONPACKAGED_DATA_DIRECTORY,
		B_SYSTEM_DATA_DIRECTORY
	};

	char names[2][96];
	snprintf(names[0], sizeof(names[0]), "brcmbt%04x%s-%s-%s.%s", sChip->id,
		sStepping, sBoardType, sVendor, suffix);
	snprintf(names[1], sizeof(names[1]), "brcmbt%04x%s-%s.%s", sChip->id,
		sStepping, sBoardType, suffix);

	int fd = -1;
	char path[B_PATH_NAME_LENGTH];
	for (size_t n = 0; n < 2 && fd < 0; n++) {
		for (size_t i = 0; i < B_COUNT_OF(kPlaces) && fd < 0; i++) {
			if (find_directory(kPlaces[i], -1, false, path, sizeof(path))
					!= B_OK) {
				continue;
			}
			strlcat(path, FIRMWARE_PATH, sizeof(path));
			strlcat(path, names[n], sizeof(path));
			fd = open(path, B_READ_ONLY);
		}
	}
	if (fd < 0) {
		ERROR("no firmware: tried \"%s\" and \"%s\" in data" FIRMWARE_PATH
			" (apple_firmware_import copies them from the Mac's EFI system "
			"partition)\n", names[0], names[1]);
		return B_ENTRY_NOT_FOUND;
	}

	struct stat stat;
	if (fstat(fd, &stat) != 0 || stat.st_size < 4
		|| (size_t)stat.st_size > kMaxFirmwareSize) {
		close(fd);
		return B_BAD_DATA;
	}

	uint8* data = (uint8*)malloc(stat.st_size);
	if (data == NULL) {
		close(fd);
		return B_NO_MEMORY;
	}
	ssize_t bytesRead = read(fd, data, stat.st_size);
	close(fd);
	if (bytesRead != stat.st_size) {
		free(data);
		return B_IO_ERROR;
	}

	INFO("%s, %" B_PRIdOFF " bytes\n", path, stat.st_size);
	_data = data;
	_size = stat.st_size;
	return B_OK;
}


/*!	Hands the firmware to the boot ROM and waits for it to run. */
static status_t
boot_chip()
{
	uint32 bootStage = bar2_read32(BCM4377_BAR2_BOOTSTAGE);
	uint32 rtiStatus = bar2_read32(BCM4377_BAR2_RTI_STATUS);
	sBootStage = bootStage;
	sRtiStatus = rtiStatus;
	if (bootStage != 0) {
		ERROR("bootstage is %" B_PRIu32 " and not 0\n", bootStage);
		return B_DEV_NOT_READY;
	}
	if (rtiStatus != 0) {
		ERROR("RTI status is %" B_PRIu32 " and not 0\n", rtiStatus);
		return B_DEV_NOT_READY;
	}

	uint8* firmware;
	size_t size;
	status_t status = read_firmware("bin", firmware, size);
	if (status != B_OK)
		return status;

	dma_buffer buffer;
	status = dma_allocate(DRIVER_NAME " firmware", size, buffer);
	if (status != B_OK) {
		dma_free(buffer);
		free(firmware);
		return status;
	}
	memcpy(buffer.address, firmware, size);
	free(firmware);
	memory_full_barrier();

	// the chip may reach all of its 32 bits, and here is the firmware
	bar0_write32(BCM4377_BAR0_HOST_WINDOW_LO, 0);
	bar0_write32(BCM4377_BAR0_HOST_WINDOW_HI, 0);
	bar0_write32(BCM4377_BAR0_HOST_WINDOW_SIZE, BCM4377_DMA_LIMIT);

	bar2_write32(BCM4377_BAR2_FW_LO, (uint32)buffer.device_address);
	bar2_write32(BCM4377_BAR2_FW_HI, (uint32)(buffer.device_address >> 32));
	bar2_write32(BCM4377_BAR2_FW_SIZE, size);
	bar0_write32(BCM4377_BAR0_FW_DOORBELL, 0);

	TRACE("waiting for firmware to boot\n");
	status = wait_for_stage(2, -1, kBootTimeout);
	if (status != B_OK) {
		ERROR("the firmware does not start: bootstage %" B_PRIu32 ", RTI "
			"status %" B_PRIu32 ", %" B_PRId32 " interrupts\n", sBootStage,
			sRtiStatus, atomic_get(&sInterrupts));
	} else
		INFO("firmware has booted (stage = %" B_PRIu32 ")\n", sBootStage);

	dma_free(buffer);
	return status;
}


/*!	"RTI": the two steps after which the control rings work. */
static status_t
setup_rti()
{
	TRACE("starting RTI\n");
	bar0_write32(BCM4377_BAR0_RTI_CONTROL, 1);
	if (wait_for_stage(-1, 1, kTimeout) != B_OK) {
		ERROR("RTI did not ack state 1 (%" B_PRIu32 ")\n", sRtiStatus);
		return B_DEV_NOT_READY;
	}
	TRACE("RTI is in state 1\n");

	// all of the 32 bits again
	bar2_write32(BCM4377_BAR2_RTI_WINDOW_LO, 0);
	bar2_write32(BCM4377_BAR2_RTI_WINDOW_HI, 0);
	bar2_write32(BCM4377_BAR2_RTI_WINDOW_SIZE, BCM4377_DMA_LIMIT);

	// the context
	memory_full_barrier();
	bar2_write32(BCM4377_BAR2_CONTEXT_ADDR_LO,
		(uint32)sShared.device_address);
	bar2_write32(BCM4377_BAR2_CONTEXT_ADDR_HI,
		(uint32)(sShared.device_address >> 32));
	bar0_write32(BCM4377_BAR0_RTI_CONTROL, 2);

	if (wait_for_stage(-1, 2, kTimeout) != B_OK) {
		ERROR("RTI did not ack state 2 (%" B_PRIu32 ")\n", sRtiStatus);
		return B_DEV_NOT_READY;
	}

	INFO("RTI is in state 2; control ring is ready\n");
	MutexLocker locker(sRingLock);
	sControlAckRing.enabled = true;
	sControlH2DRing.enabled = true;
	return B_OK;
}


static status_t
create_rings()
{
	static completion_ring* const kCompletion[] = { &sHciAclAckRing,
		&sHciAclEventRing, &sScoAckRing, &sScoEventRing };
	static transfer_ring* const kTransfer[] = { &sHciH2DRing, &sHciD2HRing,
		&sScoH2DRing, &sScoD2HRing, &sAclH2DRing, &sAclD2HRing };

	sRingsCreated = true;
		// from here on there is something to destroy
	for (size_t i = 0; i < B_COUNT_OF(kCompletion); i++) {
		status_t status = create_completion_ring(*kCompletion[i]);
		if (status != B_OK) {
			ERROR("creating completion ring %u failed: %s\n",
				kCompletion[i]->ring_id, strerror(status));
			sChipDead = status == B_TIMED_OUT;
			return status;
		}
	}
	for (size_t i = 0; i < B_COUNT_OF(kTransfer); i++) {
		status_t status = create_transfer_ring(*kTransfer[i]);
		if (status != B_OK) {
			ERROR("creating transfer ring %u failed: %s\n",
				kTransfer[i]->ring_id, strerror(status));
			sChipDead = status == B_TIMED_OUT;
			return status;
		}
	}
	INFO("all rings created\n");
	return B_OK;
}


static void
destroy_rings()
{
	static transfer_ring* const kTransfer[] = { &sAclD2HRing, &sAclH2DRing,
		&sScoD2HRing, &sScoH2DRing, &sHciD2HRing, &sHciH2DRing };
	static completion_ring* const kCompletion[] = { &sScoEventRing,
		&sScoAckRing, &sHciAclEventRing, &sHciAclAckRing };

	// a chip that has stopped answering is not asked ten more times
	for (size_t i = 0; i < B_COUNT_OF(kTransfer) && !sChipDead; i++) {
		if (kTransfer[i]->enabled
			&& destroy_transfer_ring(*kTransfer[i]) == B_TIMED_OUT) {
			sChipDead = true;
		}
	}
	for (size_t i = 0; i < B_COUNT_OF(kCompletion) && !sChipDead; i++) {
		if (kCompletion[i]->enabled
			&& destroy_completion_ring(*kCompletion[i]) == B_TIMED_OUT) {
			sChipDead = true;
		}
	}
}


//	#pragma mark - HCI


static status_t
send_packet(transfer_ring& ring, const uint8* data, size_t length)
{
	status_t status = enqueue(ring, data, length, false);
	if (status != B_OK) {
		sStatistics.errorTX++;
		return status;
	}
	sStatistics.bytesTX += length;
	sStatistics.successfulTX++;
	return B_OK;
}


static status_t
send_buffer(hci_id id, net_buffer* buffer)
{
	if (id != sHciId || !sReady) {
		if (buffer->protocol == BT_ACL)
			sBuffers->free(buffer);
		return B_DEV_NOT_READY;
	}

	uint8 data[MAX_ACL_PAYLOAD_SIZE];
	size_t size = buffer->size;
	status_t status = B_BAD_VALUE;
	if (size <= sizeof(data)
		&& sBuffers->read(buffer, 0, data, size) == B_OK) {
		if (buffer->protocol == BT_COMMAND
			&& size <= sHciH2DRing.payload_size) {
			status = send_packet(sHciH2DRing, data, size);
		} else if (buffer->protocol == BT_ACL)
			status = send_packet(sAclH2DRing, data, size);
	}

	// Commands stay the caller's; data is the transport's to free, sent or
	// not.
	if (buffer->protocol == BT_ACL)
		sBuffers->free(buffer);
	return status;
}


static bt_hci_transport_hooks sHooks = {
	&send_buffer,
	&send_buffer,
	&send_buffer,
	NULL,
	NULL,
	H4
		// there is no value for this kind of transport, and the HCI layer
		// does not look at it
};


/*!	Sends a command while the chip is being set up and waits for the event
	that answers it. \a _reply gets the parameters after the status byte of
	a Command Complete event.
*/
static status_t
setup_command(uint16 opcode, const void* parameters, uint8 length,
	uint8* _reply = NULL, size_t replySize = 0)
{
	uint8 command[3 + 255];
	command[0] = opcode & 0xff;
	command[1] = opcode >> 8;
	command[2] = length;
	if (length > 0)
		memcpy(command + 3, parameters, length);

	// nothing left over from before
	while (acquire_sem_etc(sSetupSem, 1, B_RELATIVE_TIMEOUT, 0) == B_OK)
		;

	status_t status = send_packet(sHciH2DRing, command, 3 + length);
	if (status != B_OK)
		return status;

	bigtime_t end = system_time() + kCommandTimeout;
	while (true) {
		bigtime_t left = end - system_time();
		if (left <= 0 || acquire_sem_etc(sSetupSem, 1, B_RELATIVE_TIMEOUT,
				left) != B_OK) {
			return B_TIMED_OUT;
		}

		MutexLocker locker(sRingLock);
		// Command Complete: code, length, packets allowed, opcode, status
		if (sSetupEventSize >= 6
			&& sSetupEvent[0] == HCI_EVENT_COMMAND_COMPLETE
			&& (sSetupEvent[3] | (sSetupEvent[4] << 8)) == opcode) {
			if (sSetupEvent[5] != 0) {
				TRACE("command %#x: status %#x\n", opcode, sSetupEvent[5]);
				return B_IO_ERROR;
			}
			if (_reply != NULL) {
				if (sSetupEventSize < 6 + replySize)
					return B_BAD_DATA;
				memcpy(_reply, sSetupEvent + 6, replySize);
			}
			return B_OK;
		}
		// Command Status: code, length, status, packets allowed, opcode
		if (sSetupEventSize >= 6
			&& sSetupEvent[0] == HCI_EVENT_COMMAND_STATUS
			&& (sSetupEvent[4] | (sSetupEvent[5] << 8)) == opcode
			&& sSetupEvent[2] != 0) {
			TRACE("command %#x: status %#x\n", opcode, sSetupEvent[2]);
			return B_IO_ERROR;
		}
	}
}


/*!	The calibration data of this module, from the device tree, in pieces. */
static status_t
send_calibration()
{
	if (sCalibration == NULL || sCalibrationSize <= 0) {
		ERROR("no calibration data available.\n");
		return B_ENTRY_NOT_FOUND;
	}

	size_t blocks = (sCalibrationSize + BCM4378_CALIBRATION_CHUNK_SIZE - 1)
		/ BCM4378_CALIBRATION_CHUNK_SIZE;
	size_t left = sCalibrationSize;
	for (size_t i = 0; i < blocks; i++) {
		size_t transferLength = min_c(left,
			(size_t)BCM4378_CALIBRATION_CHUNK_SIZE);

		bcm4378_hci_send_calibration_cmd command;
		memset(&command, 0, sizeof(command));
		command.unk = 0x03;
		command.blocks_left = B_HOST_TO_LENDIAN_INT16(blocks - i - 1);
		memcpy(command.data, sCalibration
			+ i * BCM4378_CALIBRATION_CHUNK_SIZE, transferLength);

		status_t status = setup_command(HCI_BCM4378_SEND_CALIBRATION,
			&command, sizeof(command));
		if (status != B_OK) {
			ERROR("send calibration chunk %" B_PRIuSIZE " of %" B_PRIuSIZE
				" failed: %s\n", i + 1, blocks, strerror(status));
			return status;
		}
		left -= transferLength;
	}

	INFO("calibration data sent, %d bytes\n", sCalibrationSize);
	return B_OK;
}


/*!	The "PTB" file (regulatory and calibration tables), in pieces. */
static status_t
send_ptb()
{
	uint8* data;
	size_t size;
	status_t status = read_firmware("ptb", data, size);
	if (status != B_OK) {
		ERROR("failed to load PTB data\n");
		return status;
	}

	size_t chunks = (size + BCM4378_PTB_CHUNK_SIZE - 1)
		/ BCM4378_PTB_CHUNK_SIZE;
	size_t left = size;
	for (size_t i = 0; i < chunks && status == B_OK; i++) {
		size_t transferLength = min_c(left, (size_t)BCM4378_PTB_CHUNK_SIZE);

		bcm4378_hci_send_ptb_cmd command;
		memset(&command, 0, sizeof(command));
		command.blocks_left = B_HOST_TO_LENDIAN_INT16(chunks - i - 1);
		memcpy(command.data, data + i * BCM4378_PTB_CHUNK_SIZE,
			transferLength);

		status = setup_command(HCI_BCM4378_SEND_PTB, &command,
			sizeof(command));
		if (status != B_OK) {
			ERROR("sending ptb chunk %" B_PRIuSIZE " of %" B_PRIuSIZE
				" failed: %s\n", i + 1, chunks, strerror(status));
		}
		left -= transferLength;
	}
	free(data);

	if (status == B_OK)
		INFO("PTB sent, %" B_PRIuSIZE " bytes\n", size);
	return status;
}


/*!	A chip without an address of its own reports 93:76:00:xx with its
	number behind: then the device tree's is set.
*/
static status_t
check_address()
{
	uint8 address[6];
	status_t status = setup_command(HCI_READ_BD_ADDR, NULL, 0, address,
		sizeof(address));
	if (status != B_OK) {
		ERROR("reading the address failed: %s\n", strerror(status));
		return status;
	}

	bool valid = address[0] != 0x93 || address[1] != 0x76
		|| address[2] != 0x00 || address[4] != (sChip->id & 0xff)
		|| address[5] != (sChip->id >> 8);
	if (valid) {
		INFO("address %02x:%02x:%02x:%02x:%02x:%02x (the chip's own)\n",
			address[5], address[4], address[3], address[2], address[1],
			address[0]);
		return B_OK;
	}
	if (!sHaveAddress) {
		ERROR("the chip has no address and the device tree none either\n");
		return B_OK;
	}

	// as the device tree has it: the low byte first
	status = setup_command(HCI_BCM_WRITE_BD_ADDR, sAddress, 6);
	INFO("address %02x:%02x:%02x:%02x:%02x:%02x%s\n", sAddress[5],
		sAddress[4], sAddress[3], sAddress[2], sAddress[1], sAddress[0],
		status == B_OK ? " (from the device tree)" : " (not taken)");
	return status;
}


/*!	What the device tree says about the module. */
static status_t
read_device_tree()
{
	int length = apple_pci_fdt_getprop(sInfo.bus, sInfo.device,
		sInfo.function, "brcm,board-type", sBoardType,
		sizeof(sBoardType) - 1);
	if (length <= 0 || length >= (int)sizeof(sBoardType)) {
		ERROR("no brcm,board-type property in the device tree\n");
		return B_ENTRY_NOT_FOUND;
	}
	sBoardType[length] = '\0';

	uint8 address[6];
	sHaveAddress = apple_pci_fdt_getprop(sInfo.bus, sInfo.device,
		sInfo.function, "local-bd-address", address, sizeof(address)) == 6;
	if (sHaveAddress)
		memcpy(sAddress, address, 6);
	return B_OK;
}


/*!	The calibration blob for this stepping; needs the OTP to have been
	read.
*/
static status_t
read_calibration()
{
	bool beamforming = sChip->always_beamforming;
	for (size_t i = 0; i < B_COUNT_OF(sChip->beamforming_steppings); i++) {
		if (sChip->beamforming_steppings[i] != NULL
			&& strcmp(sStepping, sChip->beamforming_steppings[i]) == 0) {
			beamforming = true;
		}
	}
	const char* property = beamforming
		? "brcm,taurus-bf-cal-blob" : "brcm,taurus-cal-blob";

	free(sCalibration);
	sCalibration = NULL;
	sCalibrationSize = apple_pci_fdt_getprop(sInfo.bus, sInfo.device,
		sInfo.function, property, NULL, 0);
	if (sCalibrationSize <= 0 || sCalibrationSize > 64 * 1024) {
		ERROR("no %s property in the device tree\n", property);
		sCalibrationSize = 0;
		return B_ENTRY_NOT_FOUND;
	}
	sCalibration = (uint8*)malloc(sCalibrationSize);
	if (sCalibration == NULL)
		return B_NO_MEMORY;
	apple_pci_fdt_getprop(sInfo.bus, sInfo.device, sInfo.function, property,
		sCalibration, sCalibrationSize);
	return B_OK;
}


//	#pragma mark - device


static status_t
bring_up()
{
	sReady = false;
	sRingsCreated = false;
	sChipDead = false;
	sInterrupts = 0;
	sPolledWork = 0;
	sBootStage = 0;
	sRtiStatus = 0;
	memset(&sStatistics, 0, sizeof(sStatistics));

	status_t status = read_device_tree();
	if (status != B_OK)
		return status;

	sDmaInfo.translated = false;
	sDmaInfo.granule = B_PAGE_SIZE;
	sDmaInfo.address_limit = BCM4377_DMA_LIMIT;
	if (sDma != NULL && sDma->get_info(sInfo.bus, sInfo.device,
			sInfo.function, &sDmaInfo) != B_OK) {
		return B_ERROR;
	}
	INFO("BCM%04x at %u:%u:%u, board \"%s\", DMA %s\n", sChip->id, sInfo.bus,
		sInfo.device, sInfo.function, sBoardType,
		sDmaInfo.translated ? "through an IOMMU" : "direct");

	sWorkSem = create_sem(0, DRIVER_NAME " work");
	sStageSem = create_sem(0, DRIVER_NAME " stage");
	sSetupSem = create_sem(0, DRIVER_NAME " setup");
	if (sWorkSem < 0 || sStageSem < 0 || sSetupSem < 0)
		return B_NO_MEMORY;

	status = prepare_rings();
	if (status == B_OK)
		status = init_context();
	if (status != B_OK) {
		ERROR("no memory for the rings: %s\n", strerror(status));
		return status;
	}

	if (sFunctionReset) {
		status = reset_function();
		if (status != B_OK)
			return status;
	} else
		INFO("no function reset (driver settings)\n");

	config_write(PCI_command, 2, PCI_command_memory | PCI_command_master
		| PCI_command_int_disable);
	init_configuration();

	status = map_bar(0, DRIVER_NAME " BAR0", sBar0, sBar0Size, sBar0Area);
	if (status == B_OK)
		status = map_bar(2, DRIVER_NAME " BAR2", sBar2, sBar2Size, sBar2Area);
	if (status != B_OK
		|| sBar0Size < BCM4377_BAR0_HOST_WINDOW_SIZE + 4
		|| sBar2Size < sChip->bar2_offset + BCM4377_BAR2_END) {
		ERROR("BAR0 (%" B_PRIuSIZE " bytes) or BAR2 (%" B_PRIuSIZE " bytes) "
			"cannot be used\n", sBar0Size, sBar2Size);
		return status != B_OK ? status : B_BAD_VALUE;
	}

	status = parse_otp();
	if (status != B_OK)
		return status;
	INFO("stepping \"%s\", vendor \"%s\"\n", sStepping, sVendor);
	status = read_calibration();
	if (status != B_OK)
		return status;

	// The chip's only interrupt is an MSI; the reference could not make
	// its legacy interrupt stop.
	if (sPci->get_msi_count(sInfo.bus, sInfo.device, sInfo.function) < 1
		|| sPci->configure_msi(sInfo.bus, sInfo.device, sInfo.function, 1,
			&sVector) != B_OK) {
		ERROR("no MSI\n");
		return B_ERROR;
	}
	sMsiConfigured = true;

	sRunning = true;
	// The stage registers are read after an interrupt only, as the reference
	// does it. Wi-Fi is the other function of the same chip: while its driver
	// resets the chip (at every firmware start), a read of BAR2 does not
	// complete and is a bus error. Polling them during the bring-up hit that
	// on the M1 iMac (the firmware importer had just restarted Wi-Fi).
	sPollStage = false;
	sPollInterval = kBringUpPollInterval;
	sWorker = spawn_kernel_thread(worker_thread, DRIVER_NAME " worker",
		B_URGENT_DISPLAY_PRIORITY, NULL);
	if (sWorker < 0)
		return sWorker;
	resume_thread(sWorker);

	status = install_io_interrupt_handler(sVector, handle_msi, NULL,
		0);
	if (status != B_OK)
		return status;
	sHandlerInstalled = true;
	status = sPci->enable_msi(sInfo.bus, sInfo.device, sInfo.function);
	if (status != B_OK) {
		ERROR("MSI cannot be enabled: %s\n", strerror(status));
		return status;
	}

	status = boot_chip();
	if (status == B_OK)
		status = setup_rti();
	if (status == B_OK)
		status = create_rings();
	if (status == B_OK)
		status = send_calibration();
	if (status == B_OK)
		status = send_ptb();
	if (status == B_OK)
		status = check_address();
	if (status != B_OK)
		return status;

	// What happens now is told by an interrupt. If none has come so far,
	// the MSI does not work, and looking often is all there is.
	sPollStage = false;
	if (atomic_get(&sInterrupts) > 0)
		sPollInterval = kIdlePollInterval;
	else {
		ERROR("no interrupt has arrived on vector %" B_PRIu32 ": the chip is "
			"polled, which is slow\n", sVector);
	}

	bluetooth_device* device;
	status = sHci->RegisterDriver(&sHooks, &device);
	if (status != B_OK)
		return status;
	sHciId = device->index;
	sReady = true;
	INFO("up: %" B_PRId32 " interrupts on vector %" B_PRIu32 ", %" B_PRId32
		" things found by looking without one\n", atomic_get(&sInterrupts),
		sVector, atomic_get(&sPolledWork));
	return B_OK;
}


static void
take_down()
{
	if (sHciId >= 0) {
		sReady = false;
		sHci->UnregisterDriver(sHciId);
		sHciId = -1;
	}
	sReady = false;

	// the chip's rings, while the worker still hears its answers
	if (sRingsCreated && sWorker >= 0)
		destroy_rings();
	sRingsCreated = false;

	if (sMsiConfigured)
		sPci->disable_msi(sInfo.bus, sInfo.device, sInfo.function);
	if (sHandlerInstalled) {
		remove_io_interrupt_handler(sVector, handle_msi, NULL);
		sHandlerInstalled = false;
	}
	if (sWorker >= 0) {
		sRunning = false;
		release_sem(sWorkSem);
		status_t result;
		wait_for_thread(sWorker, &result);
		sWorker = -1;
	}
	if (sMsiConfigured) {
		sPci->unconfigure_msi(sInfo.bus, sInfo.device, sInfo.function);
		sMsiConfigured = false;
	}

	// The firmware would go on writing to memory that is about to be
	// someone else's (its IOMMU stops it, with a fault each time): back to
	// the boot ROM with it, and off the bus.
	if (sBar0 != NULL) {
		reset_function();
		config_write(PCI_command, 2, PCI_command_int_disable);
	}

	{
		MutexLocker locker(sRingLock);
		if (sBar0Area >= 0)
			delete_area(sBar0Area);
		if (sBar2Area >= 0)
			delete_area(sBar2Area);
		sBar0Area = sBar2Area = -1;
		sBar0 = sBar2 = NULL;
		sBar0Size = sBar2Size = 0;

		free_rings();
		dma_free(sShared);
		sContext = NULL;
		sRingState = NULL;
	}

	if (sWorkSem >= 0)
		delete_sem(sWorkSem);
	if (sStageSem >= 0)
		delete_sem(sStageSem);
	if (sSetupSem >= 0)
		delete_sem(sSetupSem);
	sWorkSem = sStageSem = sSetupSem = -1;

	free(sCalibration);
	sCalibration = NULL;
	sCalibrationSize = 0;
}


static status_t
bcm4377_open(const char* name, uint32 flags, void** _cookie)
{
	MutexLocker locker(sLock);
	if (sOpenCount > 0)
		return B_BUSY;

	status_t status = bring_up();
	if (status != B_OK) {
		ERROR("not started: %s\n", strerror(status));
		// take_down() takes whatever state this left
		take_down();
		return status;
	}

	sOpenCount = 1;
	*_cookie = NULL;
	return B_OK;
}


static status_t
bcm4377_close(void* cookie)
{
	return B_OK;
}


static status_t
bcm4377_free(void* cookie)
{
	MutexLocker locker(sLock);
	take_down();
	sOpenCount = 0;
	return B_OK;
}


static status_t
bcm4377_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	if (buffer == NULL || !IS_USER_ADDRESS(buffer))
		return B_BAD_VALUE;

	switch (op) {
		case ISSUE_BT_COMMAND:
		{
			// opcode, length, parameters
			uint8 command[3 + 255];
			if (length < 3 || length > sizeof(command))
				return B_BAD_VALUE;
			if (user_memcpy(command, buffer, length) != B_OK)
				return B_BAD_ADDRESS;
			if (!sReady)
				return B_DEV_NOT_READY;
			return send_packet(sHciH2DRing, command, length);
		}

		case BT_UP:
			// the rings have been running since the chip was set up
			return sReady ? B_OK : B_DEV_NOT_READY;

		case GET_STATS:
			return user_memcpy(buffer, &sStatistics, sizeof(sStatistics));

		case GET_HCI_ID:
			return user_memcpy(buffer, &sHciId, sizeof(hci_id));
	}

	return B_DEV_INVALID_IOCTL;
}


static status_t
bcm4377_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	*_length = 0;
	return B_OK;
}


static status_t
bcm4377_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static device_hooks sDeviceHooks = {
	bcm4377_open,
	bcm4377_close,
	bcm4377_free,
	bcm4377_control,
	bcm4377_read,
	bcm4377_write
};


//	#pragma mark - driver


/*!	Looks for one of the chips, and for the permission to drive it: until
	the driver has been seen to work on a Mac, its settings file has to say
	"enable true".
*/
static bool
find_chip(bool report)
{
	pci_module_info* pci;
	if (get_module(B_PCI_MODULE_NAME, (module_info**)&pci) != B_OK)
		return false;

	bool found = false;
	pci_info info;
	for (long index = 0; !found
			&& pci->get_nth_pci_info(index, &info) == B_OK; index++) {
		if (info.vendor_id != PCI_VENDOR_BROADCOM)
			continue;
		for (size_t i = 0; i < B_COUNT_OF(kChips) && !found; i++) {
			if (info.device_id == kChips[i].device_id) {
				sInfo = info;
				sChip = &kChips[i];
				found = true;
			}
		}
	}
	put_module(B_PCI_MODULE_NAME);
	if (!found)
		return false;

	void* settings = load_driver_settings(DRIVER_NAME);
	// On by default since 2026-12-02: the M1 iMac's BCM4378 scans (LE,
	// 28 devices found)
	bool enabled = get_driver_boolean_parameter(settings, "enable", true,
		true);
	sTrace = get_driver_boolean_parameter(settings, "trace", false, true);
	sFunctionReset = get_driver_boolean_parameter(settings, "function_reset",
		false, true);
	unload_driver_settings(settings);

	if (!enabled && report) {
		INFO("BCM%04x Bluetooth at %u:%u:%u: off (\"enable false\" in "
			"kernel/drivers/" DRIVER_NAME ")\n", sChip->id, sInfo.bus,
			sInfo.device, sInfo.function);
	}
	return enabled;
}


status_t
init_hardware()
{
	return find_chip(true) ? B_OK : B_ERROR;
}


status_t
init_driver()
{
	if (!find_chip(false))
		return B_ERROR;

	status_t status = get_module(B_PCI_MODULE_NAME, (module_info**)&sPci);
	if (status != B_OK)
		return status;
	status = get_module(BT_HCI_MODULE_NAME, (module_info**)&sHci);
	if (status != B_OK) {
		ERROR("no Bluetooth stack (" BT_HCI_MODULE_NAME ")\n");
		put_module(B_PCI_MODULE_NAME);
		return status;
	}
	status = get_module(NET_BUFFER_MODULE_NAME, (module_info**)&sBuffers);
	if (status != B_OK) {
		put_module(BT_HCI_MODULE_NAME);
		put_module(B_PCI_MODULE_NAME);
		return status;
	}
	// only hosts with an IOMMU in front of their PCI devices have it
	if (get_module(B_PCI_DMA_MODULE_NAME, (module_info**)&sDma) != B_OK)
		sDma = NULL;
	clear_state();
	return B_OK;
}


void
uninit_driver()
{
	if (sDma != NULL)
		put_module(B_PCI_DMA_MODULE_NAME);
	put_module(NET_BUFFER_MODULE_NAME);
	put_module(BT_HCI_MODULE_NAME);
	put_module(B_PCI_MODULE_NAME);
}


const char**
publish_devices()
{
	return sDeviceNames;
}


device_hooks*
find_device(const char* name)
{
	return &sDeviceHooks;
}
