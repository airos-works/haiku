/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The register facts are from MIT-licensed sources: m1n1's
 * proxyclient/m1n1/fw/avd (Eileen Yoon, 2023), Asahi Linux' avd-fw
 * (src/hw/tunables/tunables_v2.h, "Copyright The Asahi Linux
 * Contributors") and the MIT avd-hw.c of the Asahi Linux driver. The
 * sequence was tried from m1n1's proxy on the lab's M1 iMac first
 * (m1imac/tools/pi/avd_probe.py, 2026-12-04).
 */


#include "AppleAVD.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include <KernelExport.h>
#include <kernel.h>
#include <cpu.h>
#include <team.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include <arch/arm64/arch_kernel.h>
#include <arch/arm64/cache_poc.h>

extern "C" {
#include <libfdt.h>
}

#include "agx_memory.h"
#include "apple_soc.h"

#include "cm3/avd_cm3_firmware.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_avd: " x)

extern void* gFDT;

using agx::AgxMemory;


// the decode block ("ctrl" in the device tree)
#define AVD_CTRL_SIZE				0x10000
#define AVD_VP_SLOT(vp)				(0x4004 + 4 * (vp))
#define AVD_SUBMIT					0x4014
#define AVD_QUEUE_MAX(vp)			(0x4018 + 4 * (vp))
#define AVD_QUEUE_CURRENT(vp)		(0x402c + 4 * (vp))
#define AVD_VP_CTRL(vp)				(0x4040 + 4 * (vp))
#define AVD_CM3_IRQ_MASK			0x405c
#define AVD_STATUS					0x4060
#define AVD_FIFO_ADDRESS(f)			(0x4068 + 4 * (f))
#define AVD_FIFO_MASK(f)			(0x4084 + 4 * (f))
#define AVD_FIFO_CACHE(f)			(0x40a0 + 4 * (f))
#define AVD_FIFO_XFER(f)			(0x40bc + 4 * (f))

// the start word: "exec", start flag (revision 3), the FIFO, all of its
// four parts
#define AVD_EXEC_START				0x2b000100
#define AVD_EXEC_VP9_MASK			0x00fff000
// status: five bits per VP (unknown, error, done, full), the
// post-processing pipe's from bit 20; bits 22 and 23 when a picture is
// through
#define AVD_STATUS_THROUGH			0x00c00000
#define AVD_STATUS_PP_DONE			0x00400000
#define AVD_STATUS_FIFO_MASK		0x00003000
#define AVD_STATUS_FIFO_IDLE		0x00002000

#define AVD_OP_MASK					0xff000000
#define AVD_OP_EXEC					0x2b000000

// the Cortex-M3's memory and its mailbox ("code", "mbox"; the register
// names of the MIT avd-regs.h of the Asahi Linux driver)
#define AVD_CODE_SIZE				0xc000
#define AVD_MBOX_SIZE				0x4000
#define AVD_MBOX_RUN_CTRL			0x08
#define AVD_RUN_CTRL_RUN			0x1
#define AVD_RUN_CTRL_STOP			0xe
#define AVD_MBOX_IRQ_ENABLE			0x48
#define AVD_MBOX_IRQ_CLEAR			0x4c
#define AVD_MBOX1_NOT_EMPTY			0x8
#define AVD_MBOX1_STATUS			0x5c
#define AVD_MBOX_ENABLE				0x1
#define AVD_MBOX1_RETRIEVE			0x64
#define AVD_MBOX_FLAG0_SET			0x90
#define AVD_MBOX_FLAG0_CLEAR		0x98
// the firmware's words (cm3/avd_cm3.S)
#define AVD_WORD_THROUGH			0x1000
#define AVD_WORD_DONE				0x100
#define AVD_WORD_UNEXPECTED			0x10000
// the picture is through: the post-processing pipe's "full" stays set
// (its "done" the firmware clears)
#define AVD_STATUS_PP_FULL			0x00800000
// the post-processing pipe's "unknown" and "done" go to the Cortex-M3
#define AVD_CM3_IRQ_PP				(0x5 << 20)
// a decode looks at the status register at least this often while it
// waits for the mailbox (a word lost would cost no more than this; a 2160p
// picture takes 8.3 ms)
#define AVD_WAKEUP_SLICE			20000

#define AVD_FIFO_SIZE				(1024 * 1024)
#define AVD_DEFAULT_TIMEOUT			200000


struct avd_tunable {
	uint32	offset;
	uint32	mask;
	uint32	value;
};

/*! avd-fw's tunables_v2.h (MIT): what Apple's kext sets for this revision
	after every power-on, as offsets from the decode block. */
static const avd_tunable kTunables[] = {
	{0x0000, 0xc0000000, 0xc0000000}, {0x1000, 0xc0000000, 0xc0000000},
	{0x2000, 0xc0000000, 0xc0000000}, {0x3000, 0xc0000000, 0xc0000000},
	{0x4000, 0xc0000000, 0xc0000000}, {0x5000, 0xc0000000, 0xc0000000},
	{0x6000, 0xc0000000, 0xc0000000}, {0x7000, 0xc0000000, 0xc0000000},
	{0x8000, 0xc0000000, 0xc0000000}, {0x9000, 0xc0000000, 0xc0000000},
	{0xa000, 0xc0000000, 0xc0000000}, {0xb000, 0xc0000000, 0xc0000000},
	{0xc010, 0x00000001, 0x00000001}, {0xc018, 0x00000001, 0x00000001},
	{0xc040, 0xc0000000, 0xc0000000}, {0xc044, 0xffffffff, 0x00000040},
	{0xc080, 0xc0000000, 0xc0000000}, {0xc084, 0xffffffff, 0x00400040},
	{0xc0c0, 0xc0000000, 0xc0000000}, {0xc100, 0xc0000000, 0xc0000000},
	{0xc140, 0xc0000000, 0xc0000000}, {0xc180, 0xc0000000, 0xc0000000},
	{0xc1c0, 0xc0000000, 0xc0000000}, {0xc1c4, 0xffffffff, 0x006c0048},
	{0xc200, 0xc0000000, 0xc0000000}, {0xc204, 0xffffffff, 0x00b40048},
	{0xc240, 0xc0000000, 0xc0000000}, {0xc244, 0xffffffff, 0x00800034},
	{0xc280, 0xc0000000, 0xc0000000}, {0xc284, 0xffffffff, 0x00000018},
	{0xc2c0, 0xc0000000, 0xc0000000}, {0xc2c4, 0xffffffff, 0x00b40020},
	{0xc300, 0xc0000000, 0xc0000000}, {0xc340, 0xc0000000, 0xc0000000},
	{0xc380, 0xc0000000, 0xc0000000}, {0xc384, 0xffffffff, 0x00fc0038},
	{0xc3c0, 0xc0000000, 0xc0000000}, {0xc3c4, 0xffffffff, 0x00d40030},
	{0xc400, 0xc0000000, 0xc0000000}, {0xc404, 0xffffffff, 0x00180014},
	{0xc440, 0xc0000000, 0xc0000000}, {0xc444, 0xffffffff, 0x0104001c},
	{0xc480, 0xc0000000, 0xc0000000}, {0xc484, 0xffffffff, 0x002c0014},
	{0xc4c0, 0xc0000000, 0xc0000000}, {0xc4c4, 0xffffffff, 0x01200014},
	{0xc500, 0xc0000000, 0xc0000000}, {0xc504, 0xffffffff, 0x00400018},
	{0xc540, 0xc0000000, 0xc0000000}, {0xc544, 0xffffffff, 0x01340024},
	{0xc580, 0xc0000000, 0xc0000000}, {0xc584, 0xffffffff, 0x00580014},
	{0xc5c0, 0xc0000000, 0xc0000000}, {0xc5c4, 0xffffffff, 0x01580014},
	{0xc600, 0xc0000000, 0xc0000000}, {0xc604, 0xffffffff, 0x01340030},
	{0xc640, 0xc0000000, 0xc0000000}, {0xc644, 0xffffffff, 0x016c00b0},
	{0xc680, 0xc0000000, 0xc0000000}, {0xc684, 0xffffffff, 0x021c00b0},
	{0xc6c0, 0xc0000000, 0xc0000000}, {0xc700, 0xc0000000, 0xc0000000},
	{0xc740, 0xc0000000, 0xc0000000}, {0xc744, 0xffffffff, 0x01800018},
	{0xc780, 0xc0000000, 0xc0000000}, {0xc784, 0xffffffff, 0x02f40020},
	{0xc7c0, 0xc0000000, 0xc0000000}, {0xc7c4, 0xffffffff, 0x01980018},
	{0xc800, 0xc0000000, 0xc0000000}, {0xc804, 0xffffffff, 0x0314001c},
	{0xc840, 0xc0000000, 0xc0000000}, {0xc844, 0xffffffff, 0x0164001c},
	{0xc880, 0xc0000000, 0xc0000000}, {0xc884, 0xffffffff, 0x02cc0028},
	{0xc8c0, 0xc0000000, 0xc0000000}, {0xc8c4, 0xffffffff, 0x01b00024},
	{0xc900, 0xc0000000, 0xc0000000}, {0xc904, 0xffffffff, 0x03300040},
	{0xc940, 0xc0000000, 0xc0000000}, {0xc944, 0xffffffff, 0x01d4001c},
	{0xc980, 0xc0000000, 0xc0000000}, {0xc984, 0xffffffff, 0x0370002c},
	{0xc9c0, 0xc0000000, 0xc0000000}, {0xc9c4, 0xffffffff, 0x01f00030},
	{0xca00, 0xc0000000, 0xc0000000}, {0xca04, 0xffffffff, 0x039c003c},
	{0xca40, 0xc0000000, 0xc0000000}, {0xca44, 0xffffffff, 0x02200014},
	{0xca80, 0xc0000000, 0xc0000000}, {0xca84, 0xffffffff, 0x03d80014},
	{0xcac0, 0xc0000000, 0xc0000000}, {0xcac4, 0xffffffff, 0x02480080},
	{0xcb00, 0xc0000000, 0xc0000000}, {0xcb04, 0xffffffff, 0x02340014},
	{0xcb40, 0xc0000000, 0xc0000000}, {0xcb44, 0xffffffff, 0x03ec0014},
	{0xcb80, 0xc0000000, 0xc0000000}, {0xcb84, 0xffffffff, 0x03a4001c},
	{0xcbc0, 0xc0000000, 0xc0000000}, {0xcbc4, 0xffffffff, 0x04000040},
	{0xcc00, 0xc0000000, 0xc0000000}, {0xcc04, 0xffffffff, 0x03c00040},
	{0xcc40, 0xc0000000, 0xc0000000}, {0xcc44, 0xffffffff, 0x044000c0},
	{0xcc80, 0xc0000000, 0xc0000000},	// write zip
	{0xcc88, 0x0fff0fff, 0x02f00060}, {0xcc8c, 0x0fff0fff, 0x02c80014},
	{0xccc0, 0xc0000000, 0xc0000000},
	{0xccc8, 0x0fff0fff, 0x03500054}, {0xcccc, 0x0fff0fff, 0x02dc0014},
	{0xcd00, 0xc0000003, 0xc0000003},	// read zip
};


struct pipe_info {
	uint32	vp;				// its instruction register
	uint32	irqMask;		// its bits of the CM3 interrupt mask
	uint32	done;			// its "done" in the status register
	uint32	execMask;
};

// HEVC has two VPs (0, 1), H.264 one (2), VP9 one (3)
static const pipe_info kPipes[] = {
	{ 0, 0x7, 0x4, 0 },
	{ 2, 0x7 << 10, 0x1000, 0 },
	{ 3, 0x7 << 15, 0x20000, AVD_EXEC_VP9_MASK },
};


AppleAVD::AppleAVD(int node, bool interrupts)
	:
	fNode(node),
	fDartNode(-1),
	fStream(0),
	fCtrlArea(-1),
	fCtrl(NULL),
	fDart(NULL),
	fPowered(false),
	fClients(0),
	fNextClient(1),
	fCacheLine(64),
	fDecodes(0),
	fTimeouts(0),
	fResets(0),
	fQueueWaits(0),
	fBusyTime(0),
	fWantInterrupts(interrupts),
	fCodeArea(-1),
	fCode(NULL),
	fMailboxArea(-1),
	fMailbox(NULL),
	fVector(-1),
	fCM3Running(false),
	fThroughCount(0),
	fErrorCount(0),
	fOtherCount(0),
	fLastWord(0),
	fInterrupts(0),
	fMissedWakeups(0)
{
	mutex_init(&fLock, "apple_avd");
	fEvent.Init(this, "apple_avd picture");
	memset(fBuffers, 0, sizeof(fBuffers));
	memset(fClientSlots, 0, sizeof(fClientSlots));
}


AppleAVD::~AppleAVD()
{
	_PowerDown();
	_FreeBuffers(0);
	for (int32 i = 0; i < APPLE_AVD_MAX_CLIENTS; i++) {
		if (fClientSlots[i].fifo != NULL)
			agx::agx_memory_free(fClientSlots[i].fifo);
	}
	if (fVector >= 0)
		remove_io_interrupt_handler(fVector, &_Interrupt, this);
	if (fCodeArea >= 0)
		delete_area(fCodeArea);
	if (fMailboxArea >= 0)
		delete_area(fMailboxArea);
	if (fCtrlArea >= 0)
		delete_area(fCtrlArea);
	mutex_destroy(&fLock);
}


status_t
AppleAVD::Init()
{
	// "ctrl" is the decode block; the others (the Cortex-M3's memories and
	// mailbox) are not used
	int index = -1;
	int length;
	const char* names = (const char*)fdt_getprop(gFDT, fNode, "reg-names",
		&length);
	for (int i = 0, offset = 0; names != NULL && offset < length; i++) {
		if (strcmp(names + offset, "ctrl") == 0) {
			index = i;
			break;
		}
		offset += strlen(names + offset) + 1;
	}
	phys_addr_t base;
	size_t size;
	if (index < 0 || !apple_fdt_node_reg(fNode, index, &base, &size)
		|| size < AVD_CTRL_SIZE) {
		TRACE_ALWAYS("no \"ctrl\" registers in the device tree\n");
		return B_BAD_DATA;
	}

	const fdt32_t* iommus = (const fdt32_t*)fdt_getprop(gFDT, fNode, "iommus",
		&length);
	if (iommus == NULL || length != 8)
		return B_BAD_DATA;
	fDartNode = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(iommus[0]));
	fStream = fdt32_to_cpu(iommus[1]);
	if (fDartNode < 0 || fStream >= 16)
		return B_BAD_DATA;

	void* address;
	fCtrlArea = map_physical_memory("apple_avd registers", base, AVD_CTRL_SIZE,
		B_ANY_KERNEL_ADDRESS | B_UNCACHED_MEMORY,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fCtrlArea < 0)
		return fCtrlArea;
	fCtrl = (volatile uint32*)address;

	agx::agx_memory_init(2 * 1024 * 1024);
	fCacheLine = arm64_current_data_cache_line_size();
	TRACE_ALWAYS("decode block at %#" B_PRIxPHYSADDR ", IOMMU stream %" B_PRIu32
		"\n", base, fStream);

	if (fWantInterrupts) {
		status_t status = _InitInterrupts();
		if (status != B_OK) {
			TRACE_ALWAYS("no interrupts (%s): the status register is "
				"polled\n", strerror(status));
			fWantInterrupts = false;
		}
	} else
		TRACE_ALWAYS("\"interrupts false\": the status register is polled\n");
	return B_OK;
}


/*!	The Cortex-M3's memory and mailbox, and the mailbox's interrupt (the
	node's second: the first is the block's own, unused). */
status_t
AppleAVD::_InitInterrupts()
{
	int length;
	const char* names = (const char*)fdt_getprop(gFDT, fNode, "reg-names",
		&length);
	int codeIndex = -1;
	int mailboxIndex = -1;
	for (int i = 0, offset = 0; names != NULL && offset < length; i++) {
		if (strcmp(names + offset, "code") == 0)
			codeIndex = i;
		else if (strcmp(names + offset, "mbox") == 0)
			mailboxIndex = i;
		offset += strlen(names + offset) + 1;
	}
	phys_addr_t codeBase, mailboxBase;
	size_t codeSize, mailboxSize;
	if (codeIndex < 0 || mailboxIndex < 0
		|| !apple_fdt_node_reg(fNode, codeIndex, &codeBase, &codeSize)
		|| !apple_fdt_node_reg(fNode, mailboxIndex, &mailboxBase,
			&mailboxSize)
		|| codeSize < AVD_CODE_SIZE || mailboxSize < AVD_MBOX_SIZE
		|| sizeof(kAvdCM3Firmware) > AVD_CODE_SIZE) {
		return B_BAD_DATA;
	}

	// "interrupts": <type number flags> each (AIC); the second one
	const fdt32_t* interrupts = (const fdt32_t*)fdt_getprop(gFDT, fNode,
		"interrupts", &length);
	if (interrupts == NULL || length < 6 * 4)
		return B_BAD_DATA;
	uint32 interrupt = fdt32_to_cpu(interrupts[4]);

	void* address;
	fCodeArea = map_physical_memory("apple_avd cm3 code", codeBase,
		AVD_CODE_SIZE, B_ANY_KERNEL_ADDRESS | B_UNCACHED_MEMORY,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fCodeArea < 0)
		return fCodeArea;
	fCode = (volatile uint32*)address;
	fMailboxArea = map_physical_memory("apple_avd cm3 mailbox", mailboxBase,
		AVD_MBOX_SIZE, B_ANY_KERNEL_ADDRESS | B_UNCACHED_MEMORY,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fMailboxArea < 0)
		return fMailboxArea;
	fMailbox = (volatile uint32*)address;

	status_t status = install_io_interrupt_handler(32 + interrupt,
		&_Interrupt, this, 0);
	if (status != B_OK)
		return status;
	fVector = 32 + interrupt;
	TRACE_ALWAYS("Cortex-M3 firmware of %" B_PRIuSIZE " bytes, mailbox "
		"interrupt %" B_PRIu32 "\n", sizeof(kAvdCM3Firmware), interrupt);
	return B_OK;
}


/*!	Loads the firmware into the powered block's Cortex-M3 and starts it
	(the MIT avd-hw.c's avd_boot()); it says it is up in flag 0. */
void
AppleAVD::_StartCM3()
{
	fCM3Running = false;
	if (!fWantInterrupts)
		return;

	uint32 words[(sizeof(kAvdCM3Firmware) + 3) / 4];
	memset(words, 0, sizeof(words));
	memcpy(words, kAvdCM3Firmware, sizeof(kAvdCM3Firmware));
	for (size_t i = 0; i < B_COUNT_OF(words); i++)
		fCode[i] = words[i];
	asm volatile("dsb sy" ::: "memory");

	fMailbox[AVD_MBOX1_STATUS / 4] = AVD_MBOX_ENABLE;
	fMailbox[AVD_MBOX_IRQ_ENABLE / 4] = AVD_MBOX1_NOT_EMPTY;
	fMailbox[AVD_MBOX_RUN_CTRL / 4] = AVD_RUN_CTRL_RUN;

	bigtime_t start = system_time();
	while (fMailbox[AVD_MBOX_FLAG0_SET / 4] != 1) {
		if (system_time() - start > 10000) {
			TRACE_ALWAYS("the Cortex-M3 did not start (flag %#" B_PRIx32
				"): the status register is polled\n",
				fMailbox[AVD_MBOX_FLAG0_SET / 4]);
			_StopCM3();
			return;
		}
		spin(10);
	}
	fCM3Running = true;
}


void
AppleAVD::_StopCM3()
{
	if (fMailbox == NULL || !fPowered)
		return;
	fMailbox[AVD_MBOX_RUN_CTRL / 4] = AVD_RUN_CTRL_STOP;
	fMailbox[AVD_MBOX_FLAG0_CLEAR / 4] = 1;
	fMailbox[AVD_MBOX_IRQ_ENABLE / 4] = 0;
	fCM3Running = false;
}


/*static*/ int32
AppleAVD::_Interrupt(void* data)
{
	AppleAVD* self = (AppleAVD*)data;
	if (self->fMailbox == NULL || !self->fCM3Running)
		return B_UNHANDLED_INTERRUPT;

	uint32 word = self->fMailbox[AVD_MBOX1_RETRIEVE / 4];
	self->fMailbox[AVD_MBOX_IRQ_CLEAR / 4] = AVD_MBOX1_NOT_EMPTY;
	self->fInterrupts++;
	self->fLastWord = word;
	if (word == AVD_WORD_THROUGH)
		atomic_add(&self->fThroughCount, 1);
	else if ((word & ~0x3u) == 0)
		atomic_add(&self->fErrorCount, 1);
	else if ((word & ~0x3u) != AVD_WORD_DONE)
		atomic_add(&self->fOtherCount, 1);
	self->fEvent.NotifyAll();
	return B_INVOKE_SCHEDULER;
}


/*!	Every client gets an address space of its own in the DART: its
	instruction FIFO and the buffers it allocates, nothing else. Its
	pictures run with that space selected, so the device addresses in its
	instruction words reach its own memory or fault, never another
	client's (airos-works/haiku#295).
*/
status_t
AppleAVD::Open(uint32* _client)
{
	MutexLocker locker(fLock);
	Client* client = NULL;
	for (int32 i = 0; i < APPLE_AVD_MAX_CLIENTS; i++) {
		if (fClientSlots[i].id == 0) {
			client = &fClientSlots[i];
			break;
		}
	}
	if (client == NULL)
		return B_BUSY;

	bool first = fClients == 0;
	if (first) {
		agx::agx_memory_collect();
		status_t status = _PowerUp();
		if (status != B_OK) {
			_PowerDown();
			return status;
		}
		fDecodes = fTimeouts = fResets = fQueueWaits = 0;
		fBusyTime = 0;
		fInterrupts = fMissedWakeups = 0;
		fThroughCount = fErrorCount = fOtherCount = 0;
		if (fWantInterrupts && !fCM3Running)
			TRACE_ALWAYS("open: the Cortex-M3 is not running: polled\n");
	}

	uint32 space = 0;
	status_t status = fDart->CreateAddressSpace(fStream, &space);
	bool haveSpace = status == B_OK;
	if (status == B_OK)
		status = fDart->SelectAddressSpace(fStream, space);
	agx::AgxMemory* fifo = NULL;
	if (status == B_OK)
		status = agx::agx_memory_allocate(AVD_FIFO_SIZE, &fifo);
	uint64 deviceAddress = 0;
	if (status == B_OK) {
		phys_addr_t pages[AVD_FIFO_SIZE / APPLE_DART_PAGE_SIZE];
		for (uint32 i = 0; i < AVD_FIFO_SIZE / APPLE_DART_PAGE_SIZE; i++) {
			pages[i] = agx::agx_memory_physical(fifo,
				(uint64)i * APPLE_DART_PAGE_SIZE, NULL);
		}
		_CacheOp(fifo, 0, AVD_FIFO_SIZE, CACHE_CLEAN_INVALIDATE);
		status = fDart->MapPages(fStream, pages,
			AVD_FIFO_SIZE / APPLE_DART_PAGE_SIZE, &deviceAddress);
	}
	if (status != B_OK) {
		TRACE_ALWAYS("open: no address space: %s\n", strerror(status));
		if (fifo != NULL)
			agx::agx_memory_free(fifo);
		if (haveSpace) {
			fDart->SelectAddressSpace(fStream, 0);
			fDart->DeleteAddressSpace(fStream, space);
		}
		if (first)
			_PowerDown();
		return status;
	}

	client->id = fNextClient++;
	if (fNextClient == 0)
		fNextClient = 1;
	client->space = space;
	client->fifo = fifo;
	client->fifo_address = (uint32)deviceAddress;
	fClients++;
	*_client = client->id;
	TRACE_ALWAYS("open: client %" B_PRIu32 ", address space %" B_PRIu32
		", status %#" B_PRIx32 ", instruction FIFO at %#" B_PRIx32 ", instruction "
		"queue %" B_PRIu32 "\n", client->id, space, _Read(AVD_STATUS),
		client->fifo_address, _Read(AVD_QUEUE_MAX(kPipes[1].vp)));
	return B_OK;
}


/*!	The client's buffers and address space go; the last client's close
	powers the block down. The pipes are idle (Decode() returns only then,
	or after a reset): nothing walks the client's tables any more.
*/
void
AppleAVD::Close(uint32 id)
{
	MutexLocker locker(fLock);
	Client* client = _Client(id);
	if (client == NULL)
		return;
	if (fDart != NULL) {
		// space 0 is always empty: selecting it drops the client's
		// entries from the TLB before its tables are freed
		fDart->SelectAddressSpace(fStream, 0);
		fDart->DeleteAddressSpace(fStream, client->space);
	}
	_FreeBuffers(id);
	if (client->fifo != NULL)
		agx::agx_memory_free(client->fifo);
	memset(client, 0, sizeof(*client));
	if (--fClients > 0) {
		agx::agx_memory_collect();
		return;
	}
	TRACE_ALWAYS("closed: %" B_PRIu32 " pictures, %" B_PRIu32 " timeouts, %"
		B_PRIu32 " resets, %" B_PRIu32 " waits for the instruction queue, pipe "
		"time %" B_PRId64 " ms\n", fDecodes, fTimeouts, fResets, fQueueWaits,
		fBusyTime / 1000);
	if (fCM3Running || fInterrupts > 0) {
		TRACE_ALWAYS("Cortex-M3: %" B_PRIu32 " interrupts, %" B_PRId32
			" pictures through, %" B_PRId32 " errors, %" B_PRId32 " other "
			"words (the last %#" B_PRIx32 "), %" B_PRIu32 " waits of %d ms "
			"that ended without a word\n", fInterrupts, fThroughCount, fErrorCount,
			fOtherCount, fLastWord, fMissedWakeups, AVD_WAKEUP_SLICE / 1000);
	}
	_PowerDown();
	_FreeBuffers(0);
	agx::agx_memory_collect();
}


AppleAVD::Client*
AppleAVD::_Client(uint32 id)
{
	if (id == 0)
		return NULL;
	for (int32 i = 0; i < APPLE_AVD_MAX_CLIENTS; i++) {
		if (fClientSlots[i].id == id)
			return &fClientSlots[i];
	}
	return NULL;
}


//!	Called with the lock held, the pipes idle.
status_t
AppleAVD::_SelectSpace(const Client& client)
{
	if (fDart == NULL)
		return B_NO_INIT;
	return fDart->SelectAddressSpace(fStream, client.space);
}


void
AppleAVD::Shutdown()
{
	MutexLocker locker(fLock);
	_PowerDown();
}


/*!	A power cycle of the block's domain is its reset: switched on, its
	pipes and its DART are as new. Then the DART's stream (made at the
	first power-up; after a reset its tables are still there, every
	client's buffers mapped where they were) and the tunables.
*/
status_t
AppleAVD::_PowerUp()
{
	apple_pmgr_power_off_index(fNode, 0, "apple_avd");
	status_t status = apple_pmgr_power_on_index(fNode, 0, "apple_avd");
	if (status != B_OK)
		return status;
	fPowered = true;

	if (fDart != NULL)
		status = fDart->RestoreStream(fStream);
	else {
		fDart = new(std::nothrow) AppleDart;
		if (fDart == NULL)
			return B_NO_MEMORY;
		status = fDart->Init(fDartNode);
		if (status == B_OK)
			status = fDart->AttachStream(fStream);
	}
	if (status != B_OK) {
		TRACE_ALWAYS("DART: %s\n", strerror(status));
		return status;
	}
	_Tunables();
	_StartCM3();
	return B_OK;
}


//!	Everything off: the DART's tables (every address space) go too.
void
AppleAVD::_PowerDown()
{
	_StopCM3();
	if (fDart != NULL) {
		if (fDart->IsAttached(fStream))
			fDart->DetachStream(fStream);
		delete fDart;
		fDart = NULL;
	}
	if (fPowered)
		apple_pmgr_power_off_index(fNode, 0, "apple_avd");
	fPowered = false;
}


void
AppleAVD::_Tunables()
{
	for (size_t i = 0; i < B_COUNT_OF(kTunables); i++) {
		const avd_tunable& tunable = kTunables[i];
		uint32 value = _Read(tunable.offset);
		_Write(tunable.offset, (value & ~tunable.mask) | tunable.value);
	}
}


status_t
AppleAVD::_Reset(const char* why)
{
	fResets++;
	TRACE_ALWAYS("reset (%s): status %#" B_PRIx32 "\n", why,
		_Read(AVD_STATUS));
	status_t status = _PowerUp();
	if (status != B_OK) {
		TRACE_ALWAYS("reset failed: %s\n", strerror(status));
		// nothing reaches the block until the last close
		_PowerDown();
	}
	return status;
}


//!	\a client 0: everyone's.
void
AppleAVD::_FreeBuffers(uint32 client)
{
	for (int32 i = 0; i < APPLE_AVD_MAX_BUFFERS; i++) {
		if (fBuffers[i].memory == NULL
			|| (client != 0 && fBuffers[i].client != client)) {
			continue;
		}
		agx::agx_memory_free(fBuffers[i].memory);
		fBuffers[i].memory = NULL;
	}
}


AppleAVD::Buffer*
AppleAVD::_Buffer(uint32 client, uint32 index)
{
	if (index >= APPLE_AVD_MAX_BUFFERS || fBuffers[index].memory == NULL
		|| fBuffers[index].client != client) {
		return NULL;
	}
	return &fBuffers[index];
}


status_t
AppleAVD::GetInfo(uint32 client, apple_avd_info* info)
{
	MutexLocker locker(fLock);
	memset(info, 0, sizeof(*info));
	info->revision = 3;
	info->status = fPowered ? _Read(AVD_STATUS) : 0;
	info->decodes = fDecodes;
	info->timeouts = fTimeouts;
	info->resets = fResets;
	for (int32 i = 0; i < APPLE_AVD_MAX_BUFFERS; i++) {
		if (fBuffers[i].memory != NULL && fBuffers[i].client == client) {
			info->buffers++;
			info->buffer_bytes += fBuffers[i].memory->size;
		}
	}
	info->busy_time = fBusyTime;
	return B_OK;
}


status_t
AppleAVD::Allocate(uint32 clientID, apple_avd_allocate* request)
{
	MutexLocker locker(fLock);
	Client* client = _Client(clientID);
	if (client == NULL || fDart == NULL)
		return B_NO_INIT;
	if (request->size == 0 || request->size > 512 * 1024 * 1024)
		return B_BAD_VALUE;
	int32 index = -1;
	for (int32 i = 0; i < APPLE_AVD_MAX_BUFFERS; i++) {
		if (fBuffers[i].memory == NULL) {
			index = i;
			break;
		}
	}
	if (index < 0)
		return B_NO_MORE_FDS;

	agx::agx_memory_collect();
	AgxMemory* memory;
	status_t status = agx::agx_memory_allocate(request->size, &memory);
	if (status != B_OK)
		return status;
	// no dirty line may be written back over what the block writes
	_CacheOp(memory, 0, memory->size, CACHE_CLEAN_INVALIDATE);

	uint32 pageCount = memory->size / APPLE_DART_PAGE_SIZE;
	phys_addr_t* pages = (phys_addr_t*)malloc(pageCount * sizeof(phys_addr_t));
	if (pages == NULL) {
		agx::agx_memory_free(memory);
		return B_NO_MEMORY;
	}
	for (uint32 i = 0; i < pageCount; i++) {
		pages[i] = agx::agx_memory_physical(memory,
			(uint64)i * APPLE_DART_PAGE_SIZE, NULL);
	}
	uint64 deviceAddress = 0;
	status = _SelectSpace(*client);
	if (status == B_OK)
		status = fDart->MapPages(fStream, pages, pageCount, &deviceAddress);
	free(pages);
	if (status == B_OK && deviceAddress + memory->size > 0x100000000ULL) {
		fDart->Unmap(fStream, deviceAddress, memory->size);
		status = B_NO_MEMORY;
	}
	if (status != B_OK) {
		agx::agx_memory_free(memory);
		return status;
	}

	void* address = NULL;
	area_id area = vm_clone_area(team_get_current_team_id(), "apple_avd buffer",
		&address, B_RANDOMIZED_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA,
		REGION_NO_PRIVATE_MAP, memory->area, true);
	if (area < 0) {
		fDart->Unmap(fStream, deviceAddress, memory->size);
		agx::agx_memory_free(memory);
		return area;
	}
	fBuffers[index].memory = memory;
	fBuffers[index].device_address = (uint32)deviceAddress;
	fBuffers[index].client = clientID;
	request->size = memory->size;
	request->buffer = index;
	request->area = area;
	request->address = address;
	request->device_address = (uint32)deviceAddress;
	return B_OK;
}


status_t
AppleAVD::Free(uint32 client, uint32 index)
{
	MutexLocker locker(fLock);
	Buffer* found = _Buffer(client, index);
	if (found == NULL)
		return B_BAD_VALUE;
	Buffer& buffer = *found;
	// the pipes are idle between Decode()s
	Client* owner = _Client(client);
	if (owner != NULL && _SelectSpace(*owner) == B_OK)
		fDart->Unmap(fStream, buffer.device_address, buffer.memory->size);
	agx::agx_memory_free(buffer.memory);
	buffer.memory = NULL;
	agx::agx_memory_collect();
	return B_OK;
}


status_t
AppleAVD::Sync(uint32 client, const apple_avd_sync& request)
{
	MutexLocker locker(fLock);
	Buffer* buffer = _Buffer(client, request.buffer);
	if (buffer == NULL)
		return B_BAD_VALUE;
	AgxMemory* memory = buffer->memory;
	if (request.offset > memory->size
		|| request.size > memory->size - request.offset) {
		return B_BAD_VALUE;
	}
	if (request.direction == APPLE_AVD_SYNC_FOR_DEVICE)
		_CacheOp(memory, request.offset, request.size, CACHE_CLEAN);
	else if (request.direction == APPLE_AVD_SYNC_FOR_CPU)
		_CacheOp(memory, request.offset, request.size, CACHE_INVALIDATE);
	else
		return B_BAD_VALUE;
	return B_OK;
}


/*!	Cache maintenance of a buffer's bytes \a offset to \a offset + \a size,
	through the kernel's linear map of physical memory (KERNEL_PMAP_BASE),
	piece by piece. Not through the buffer's own kernel area: a "dc ivac"
	there took a permission fault the VM could not resolve (a panic in
	Sync(), seen on the M1 iMac with the GPU busy, 2026-12-04); the data
	cache is physically indexed, so any mapping of the line does.
*/
void
AppleAVD::_CacheOp(const agx::AgxMemory* memory, uint64 offset, uint64 size,
	cache_op op)
{
	uint64 pieceStart = 0;
	for (uint32 p = 0; p < memory->piece_count && size > 0; p++) {
		const agx::AgxPiece& piece = memory->pieces[p];
		uint64 pieceEnd = pieceStart + piece.size;
		if (offset < pieceEnd) {
			uint64 from = offset - pieceStart;
			uint64 length = min_c(size, piece.size - from);
			addr_t start = ROUNDDOWN(KERNEL_PMAP_BASE + piece.physical + from,
				fCacheLine);
			addr_t end = KERNEL_PMAP_BASE + piece.physical + from + length;
			for (addr_t line = start; line < end; line += fCacheLine) {
				if (op == CACHE_CLEAN)
					arm64_clean_data_cache_line_poc(line);
				else if (op == CACHE_INVALIDATE)
					arm64_invalidate_data_cache_line_poc(line);
				else
					arm64_clean_invalidate_data_cache_line_poc(line);
			}
			offset += length;
			size -= length;
		}
		pieceStart = pieceEnd;
	}
	asm volatile("dsb sy" ::: "memory");
}


status_t
AppleAVD::_WaitStatus(uint32 mask, uint32 value, bigtime_t deadline,
	uint32* _status)
{
	bigtime_t start = system_time();
	while (true) {
		uint32 status = _Read(AVD_STATUS);
		*_status = status;
		if ((status & mask) == value)
			return B_OK;
		bigtime_t now = system_time();
		if (now >= deadline)
			return B_TIMED_OUT;
		// a picture takes milliseconds: spin briefly, then sleep in small
		// steps
		if (now - start > 50)
			snooze(50);
		else
			cpu_pause();
	}
}


/*!	Until the Cortex-M3 said the post-processing pipe is through (the
	mailbox's word since \a before), then until the pipe's "full" says so.
	The status register is looked at every AVD_WAKEUP_SLICE as well: a
	word lost costs no more than that.
*/
status_t
AppleAVD::_WaitThrough(int32 before, bigtime_t deadline, uint32* _status)
{
	while (atomic_get(&fThroughCount) == before) {
		uint32 status = _Read(AVD_STATUS);
		*_status = status;
		// (the firmware has not cleared "done" yet)
		if ((status & AVD_STATUS_THROUGH) == AVD_STATUS_THROUGH)
			break;
		bigtime_t now = system_time();
		if (now >= deadline)
			return B_TIMED_OUT;
		ConditionVariableEntry entry;
		fEvent.Add(&entry);
		if (atomic_get(&fThroughCount) != before)
			break;
		if (entry.Wait(B_ABSOLUTE_TIMEOUT,
				min_c(deadline, now + AVD_WAKEUP_SLICE)) == B_TIMED_OUT
			&& atomic_get(&fThroughCount) == before) {
			fMissedWakeups++;
		}
	}
	return _WaitStatus(AVD_STATUS_PP_FULL, AVD_STATUS_PP_FULL, deadline,
		_status);
}


/*!	Until the pipe's instruction queue has room: how much, in \a _room. */
status_t
AppleAVD::_WaitQueue(uint32 vp, bigtime_t deadline, uint32* _room,
	uint32* _status)
{
	uint32 maximum = _Read(AVD_QUEUE_MAX(vp));
	if (maximum == 0 || maximum > 4096) {
		// not a queue size: as before, all at once
		*_room = UINT32_MAX;
		return B_OK;
	}
	bigtime_t start = 0;
	while (true) {
		uint32 current = _Read(AVD_QUEUE_CURRENT(vp));
		// one entry kept free
		if (current + 1 < maximum) {
			*_room = maximum - 1 - current;
			return B_OK;
		}
		if (start == 0) {
			start = system_time();
			fQueueWaits++;
		}
		bigtime_t now = system_time();
		if (now >= deadline) {
			*_status = _Read(AVD_STATUS);
			TRACE_ALWAYS("instruction queue full (%" B_PRIu32 " of %" B_PRIu32
				")\n", current, maximum);
			return B_TIMED_OUT;
		}
		if (now - start > 50)
			snooze(20);
		else
			cpu_pause();
	}
}


status_t
AppleAVD::Decode(uint32 client, uint32 pipeIndex, const uint32* userWords,
	uint32 count, uint32 submits, bigtime_t timeout, uint32* _status,
	uint32* _pipeTime)
{
	// VP9 has no word builder yet
	if (pipeIndex != APPLE_AVD_PIPE_H264 && pipeIndex != APPLE_AVD_PIPE_HEVC)
		return B_NOT_SUPPORTED;
	if (count == 0 || count > APPLE_AVD_MAX_WORDS
		|| !IS_USER_ADDRESS(userWords) || submits > APPLE_AVD_MAX_SUBMITS) {
		return B_BAD_VALUE;
	}
	if (submits == 0)
		submits = 1;
	if (timeout <= 0)
		timeout = AVD_DEFAULT_TIMEOUT;
	const pipe_info& pipe = kPipes[pipeIndex];

	MutexLocker locker(fLock);
	Client* owner = _Client(client);
	if (owner == NULL || fDart == NULL)
		return B_NO_INIT;
	// only the client's own memory from here on
	status_t selected = _SelectSpace(*owner);
	if (selected != B_OK)
		return selected;

	const uint32 fifo = 0;
	_Write(AVD_FIFO_ADDRESS(fifo), owner->fifo_address >> 8);
	_Write(AVD_FIFO_MASK(fifo), AVD_FIFO_SIZE);
	_Write(AVD_FIFO_CACHE(fifo), 0);
	_Write(AVD_FIFO_XFER(fifo), 0);
	_Write(AVD_VP_CTRL(pipe.vp), 0);
	_Write(AVD_CM3_IRQ_MASK, _Read(AVD_CM3_IRQ_MASK) | pipe.irqMask
		| (fCM3Running ? AVD_CM3_IRQ_PP : 0));
	const int32 throughBefore = atomic_get(&fThroughCount);

	bigtime_t start = system_time();
	bigtime_t deadline = start + timeout;
	uint32 status;
	status_t result = B_OK;
	uint32 chunk[256];
	uint32 room = 0;
	for (uint32 done = 0; done < count && result == B_OK; ) {
		uint32 n = min_c(count - done, (uint32)B_COUNT_OF(chunk));
		if (user_memcpy(chunk, userWords + done, n * 4) != B_OK) {
			// half a picture is in the pipe: start over
			_Reset("bad word address");
			return B_BAD_ADDRESS;
		}
		for (uint32 i = 0; i < n; i++) {
			// The pipe takes the words while they come, but a slice's
			// words wait in its queue until the slice before is decoded;
			// the queue is short (its size and fill level are registers
			// the Asahi Linux driver reads), and words beyond it are lost:
			// the picture then never ends (airos-works/haiku#292).
			if (room == 0) {
				result = _WaitQueue(pipe.vp, deadline, &room, &status);
				if (result != B_OK)
					break;
			}
			_Write(AVD_VP_SLOT(pipe.vp), chunk[i]);
			room--;
		}
		done += n;
	}
	if (result == B_OK) {
		// the post-processing pipe: the start word, then (HEVC, a picture
		// of several tiles) one more for each further tile (m1n1's
		// fw/avd, MIT; how often: the Asahi Linux driver)
		_Write(AVD_SUBMIT, AVD_EXEC_START | pipe.execMask | (fifo << 4)
			| 7);
		for (uint32 i = 1; i < submits; i++)
			_Write(AVD_SUBMIT, AVD_OP_EXEC | pipe.execMask | (fifo << 4) | 7);
		if (fCM3Running)
			result = _WaitThrough(throughBefore, deadline, &status);
		else {
			result = _WaitStatus(AVD_STATUS_THROUGH, AVD_STATUS_THROUGH,
				deadline, &status);
		}
	}
	uint32 through = status;
	if (result == B_OK) {
		_Write(AVD_STATUS, pipe.done);
		result = _WaitStatus(AVD_STATUS_FIFO_MASK, AVD_STATUS_FIFO_IDLE,
			deadline, &status);
		_Write(AVD_STATUS, AVD_STATUS_PP_DONE);
	}
	bigtime_t pipeTime = system_time() - start;
	fBusyTime += pipeTime;
	fDecodes++;
	*_status = through;
	*_pipeTime = (uint32)min_c(pipeTime, (bigtime_t)UINT32_MAX);
	if (result != B_OK) {
		fTimeouts++;
		TRACE_ALWAYS("picture %" B_PRIu32 " timed out (%" B_PRIu32 " words, "
			"status %#" B_PRIx32 ")\n", fDecodes, count, status);
		_Reset("timeout");
		return B_TIMED_OUT;
	}
	return B_OK;
}
