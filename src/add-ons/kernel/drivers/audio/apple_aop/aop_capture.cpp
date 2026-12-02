/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The receiving channel of the AOP's audio DMA controller ("apple,admac",
	the same kind as the headphone jack's: drivers/audio/apple/admac.cpp has
	the registers explained). The always-on processor feeds it the
	microphones' samples once their state is "pwrd": frames of three 32 bit
	floats. Linux sets the channel up for words of 32 bits in frames of four
	("port window" 4), which is done here too.

	The channel goes round DMA_BUFFERS buffers, each a descriptor whose
	completion interrupts. The client's buffers are separate: an exchange
	converts the oldest finished DMA buffer into the client's (floats to 32
	bit integers, with the gain) and hands that one over, so a client that
	is late loses buffers ("overruns") instead of reading one that is being
	written.

	Registers after OpenBSD's apldma.c (ISC) and m1n1's hw/admac.py (MIT).
*/


#include "apple_aop.h"

#include <string.h>

#include <kernel.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include "apple_soc.h"


#define ADMAC_RX_ENABLE				0x0008
#define ADMAC_RX_ENABLE_CLEAR		0x000c
#define ADMAC_RX_INTERRUPTS(output)	(0x0040 + (output) * 4)
#define ADMAC_RX_SRAM_SIZE			0x0098

#define ADMAC_CHANNEL(channel)		(0x8000 + (channel) * 0x200)
#define ADMAC_CHANNEL_CONTROL		0x00
#define  ADMAC_CONTROL_RESET_RINGS	(1 << 0)
#define  ADMAC_CONTROL_CLEAR_COUNTERS (1 << 1)
#define ADMAC_CHANNEL_STATUS(output)	(0x10 + (output) * 4)
#define ADMAC_CHANNEL_MASK(output)		(0x20 + (output) * 4)
#define  ADMAC_STATUS_DESCRIPTOR_DONE	(1 << 0)
#define  ADMAC_STATUS_RING_ERROR		(1 << 6)
#define ADMAC_CHANNEL_BUS_WIDTH		0x40
#define  ADMAC_BUS_WIDTH_MASK		0xff
#define  ADMAC_BUS_WIDTH_32BIT		0x02
#define  ADMAC_BUS_WIDTH_FRAME_4_WORDS 0x20
#define ADMAC_CHANNEL_SRAM_CARVEOUT	0x50
#define ADMAC_CHANNEL_FIFO_CONTROL	0x54
#define ADMAC_CHANNEL_DESCRIPTOR_RING 0x70
#define ADMAC_CHANNEL_REPORT_RING	0x74
#define  ADMAC_RING_EMPTY			(1 << 8)
#define  ADMAC_RING_FULL			(1 << 9)
#define  ADMAC_RING_ERROR			(1 << 10)
#define ADMAC_RX_DESCRIPTOR_WRITE(channel)	(0x14000 + ((channel) / 2) * 4)
#define ADMAC_RX_REPORT_READ(channel)		(0x14100 + ((channel) / 2) * 4)

#define ADMAC_DESCRIPTOR_NOTIFY		(1 << 16)
#define ADMAC_DESCRIPTOR_ID_MASK	0xff
#define ADMAC_RING_SIZE				4
#define ADMAC_SRAM_BLOCK			2048
#define ADMAC_REGISTER_SIZE			0x14200


static inline uint32
read32(aop_capture& capture, uint32 offset)
{
	return capture.registers[offset / 4];
}


static inline void
write32(aop_capture& capture, uint32 offset, uint32 value)
{
	capture.registers[offset / 4] = value;
}


static inline uint32
channel_read(aop_capture& capture, uint32 offset)
{
	return read32(capture, ADMAC_CHANNEL(capture.channel) + offset);
}


static inline void
channel_write(aop_capture& capture, uint32 offset, uint32 value)
{
	write32(capture, ADMAC_CHANNEL(capture.channel) + offset, value);
}


/*!	The registers and the interrupt. Nothing is written yet: the
	coprocessor powers the controller when the microphones' state becomes
	"pw1 ".
*/
status_t
AppleAOP::_CaptureInit()
{
	aop_capture& capture = fCapture;
	phys_addr_t base;
	size_t size;
	if (!apple_fdt_node_reg(capture.node, 0, &base, &size)
		|| size < ADMAC_REGISTER_SIZE) {
		return B_BAD_DATA;
	}
	void* mapped;
	capture.registers_area = map_physical_memory("apple aop admac", base,
		size, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (capture.registers_area < 0)
		return capture.registers_area;
	capture.registers = (volatile uint32*)mapped;

	capture.completed_sem = create_sem(0, "apple_aop buffers");
	if (capture.completed_sem < 0)
		return capture.completed_sem;

	capture.vector = 32 + capture.interrupt;
	status_t status = install_io_interrupt_handler(capture.vector,
		&_CaptureInterrupt, this, 0);
	if (status != B_OK)
		return status;
	capture.handler_installed = true;
	return B_OK;
}


void
AppleAOP::_CaptureUninit()
{
	aop_capture& capture = fCapture;
	if (capture.handler_installed) {
		remove_io_interrupt_handler(capture.vector, &_CaptureInterrupt, this);
		capture.handler_installed = false;
	}
	if (capture.completed_sem >= 0) {
		delete_sem(capture.completed_sem);
		capture.completed_sem = -1;
	}
	if (capture.registers_area >= 0) {
		delete_area(capture.registers_area);
		capture.registers_area = -1;
		capture.registers = NULL;
	}
}


/*!	The DMA buffers (uncached: the controller writes them, the CPU only
	reads) and the client's (cached, readable by the media add-on).
	fStreamLock is held, the microphones are off.
*/
status_t
AppleAOP::_CaptureAllocate(uint32 frames)
{
	aop_capture& capture = fCapture;
	_CaptureFree();

	size_t dmaSize = ROUNDUP((size_t)frames * MIC_FRAME_BYTES * DMA_BUFFERS,
		APPLE_DART_PAGE_SIZE);
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = APPLE_DART_PAGE_SIZE;
	void* address;
	area_id area = create_area_etc(B_SYSTEM_TEAM, "apple_aop dma", dmaSize,
		B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0,
		&virtualRestrictions, &physicalRestrictions, &address);
	if (area < 0)
		return area;
	physical_entry entry;
	status_t status = get_memory_map(address, dmaSize, &entry, 1);
	if (status == B_OK && entry.size < dmaSize)
		status = B_ERROR;
	if (status == B_OK) {
		status = vm_set_area_memory_type(area, entry.address,
			B_WRITE_COMBINING_MEMORY);
	}
	uint64 deviceAddress = 0;
	if (status == B_OK) {
		status = fDart.Map(capture.dart_stream, entry.address, dmaSize,
			&deviceAddress);
	}
	if (status != B_OK) {
		INFO("no DMA memory (%" B_PRIuSIZE " bytes): %s\n", dmaSize,
			strerror(status));
		delete_area(area);
		return status;
	}
	memset(address, 0, dmaSize);
	capture.dma_area = area;
	capture.dma = (uint8*)address;
	capture.dma_area_size = dmaSize;
	capture.dma_device_address = deviceAddress;
	capture.dma_mapped = true;

	size_t clientSize = ROUNDUP((size_t)frames * MIC_CHANNELS * sizeof(int32)
		* CLIENT_BUFFERS, B_PAGE_SIZE);
	capture.client_area = create_area("apple_aop record", &address,
		B_ANY_KERNEL_ADDRESS, clientSize, B_FULL_LOCK,
		B_READ_AREA | B_WRITE_AREA | B_KERNEL_READ_AREA
			| B_KERNEL_WRITE_AREA);
	if (capture.client_area < 0) {
		status = capture.client_area;
		_CaptureFree();
		return status;
	}
	memset(address, 0, clientSize);
	capture.client = (int32*)address;
	capture.client_area_size = clientSize;
	capture.buffer_frames = frames;
	TRACE("DMA buffers: %" B_PRIuSIZE " bytes at %#" B_PRIxPHYSADDR
		", for the controller at %#" B_PRIx64 "; %" B_PRIu32 " frames each\n",
		dmaSize, entry.address, deviceAddress, frames);
	return B_OK;
}


void
AppleAOP::_CaptureFree()
{
	aop_capture& capture = fCapture;
	if (capture.dma_area >= 0) {
		if (capture.dma_mapped) {
			fDart.Unmap(capture.dart_stream, capture.dma_device_address,
				capture.dma_area_size);
		}
		delete_area(capture.dma_area);
		capture.dma_area = -1;
		capture.dma = NULL;
		capture.dma_mapped = false;
	}
	if (capture.client_area >= 0) {
		delete_area(capture.client_area);
		capture.client_area = -1;
		capture.client = NULL;
	}
	capture.buffer_frames = 0;
}


/*!	Keeps the descriptor ring full; the capture lock is held. */
void
AppleAOP::_CaptureFill()
{
	aop_capture& capture = fCapture;
	const size_t bufferBytes = (size_t)capture.buffer_frames * MIC_FRAME_BYTES;
	while (capture.queued < min_c(ADMAC_RING_SIZE, DMA_BUFFERS)) {
		if ((channel_read(capture, ADMAC_CHANNEL_DESCRIPTOR_RING)
				& ADMAC_RING_FULL) != 0) {
			break;
		}
		uint64 address = capture.dma_device_address
			+ (uint64)capture.next_buffer * bufferBytes;
		const uint32 write = ADMAC_RX_DESCRIPTOR_WRITE(capture.channel);
		write32(capture, write, (uint32)address);
		write32(capture, write, (uint32)(address >> 32));
		write32(capture, write, (uint32)bufferBytes);
		write32(capture, write, ADMAC_DESCRIPTOR_NOTIFY | capture.next_buffer);
		capture.next_buffer = (capture.next_buffer + 1) % DMA_BUFFERS;
		capture.queued++;
	}
}


/*!	The channel's reports; the capture lock is held. */
void
AppleAOP::_CaptureService()
{
	aop_capture& capture = fCapture;
	const uint32 output = capture.interrupt_index;
	uint32 status = channel_read(capture, ADMAC_CHANNEL_STATUS(output));
	channel_write(capture, ADMAC_CHANNEL_STATUS(output), status);

	if ((status & ADMAC_STATUS_RING_ERROR) != 0) {
		capture.ring_errors++;
		channel_write(capture, ADMAC_CHANNEL_DESCRIPTOR_RING,
			ADMAC_RING_ERROR);
		channel_write(capture, ADMAC_CHANNEL_REPORT_RING, ADMAC_RING_ERROR);
	}
	if (!capture.running)
		return;

	bigtime_t now = system_time();
	int32 finished = 0;
	for (int i = 0; i < ADMAC_RING_SIZE; i++) {
		if ((channel_read(capture, ADMAC_CHANNEL_REPORT_RING)
				& ADMAC_RING_EMPTY) != 0) {
			break;
		}
		const uint32 read = ADMAC_RX_REPORT_READ(capture.channel);
		read32(capture, read);
		read32(capture, read);
		read32(capture, read);
		uint32 flags = read32(capture, read);
		uint32 buffer = (flags & ADMAC_DESCRIPTOR_ID_MASK) % DMA_BUFFERS;
		capture.completed_time[buffer] = now;
		capture.completed++;
		if (capture.queued > 0)
			capture.queued--;
		finished++;
	}
	_CaptureFill();
	if (finished > 0) {
		release_sem_etc(capture.completed_sem, finished,
			B_DO_NOT_RESCHEDULE);
	}
}


int32
AppleAOP::_CaptureInterrupt(void* data)
{
	AppleAOP* aop = (AppleAOP*)data;
	aop_capture& capture = aop->fCapture;
	if (capture.registers == NULL)
		return B_UNHANDLED_INTERRUPT;

	SpinLocker locker(capture.lock);
	if (!capture.running)
		return B_UNHANDLED_INTERRUPT;
	uint32 receiving = read32(capture,
		ADMAC_RX_INTERRUPTS(capture.interrupt_index));
	if ((receiving & (1u << (capture.channel / 2))) == 0)
		return B_UNHANDLED_INTERRUPT;
	capture.interrupts++;
	aop->_CaptureService();
	return B_INVOKE_SCHEDULER;
}


/*!	Starts the channel; fStreamLock is held, the microphones are powered. */
status_t
AppleAOP::_CaptureStart()
{
	aop_capture& capture = fCapture;
	if (capture.dma_area < 0 || capture.registers == NULL)
		return B_NO_INIT;
	const uint32 output = capture.interrupt_index;

	uint32 sramSize = read32(capture, ADMAC_RX_SRAM_SIZE);
	bool carveout = sramSize >= ADMAC_SRAM_BLOCK && sramSize <= 0x10000;
	TRACE("DMA controller: %" B_PRIu32 " bytes of receive FIFO memory, "
		"channel %" B_PRIu32 ": bus width %#" B_PRIx32 ", carveout %#" B_PRIx32
		", FIFO control %#" B_PRIx32 "\n", sramSize, capture.channel,
		channel_read(capture, ADMAC_CHANNEL_BUS_WIDTH),
		channel_read(capture, ADMAC_CHANNEL_SRAM_CARVEOUT),
		channel_read(capture, ADMAC_CHANNEL_FIFO_CONTROL));

	{
		InterruptsSpinLocker locker(capture.lock);

		write32(capture, ADMAC_RX_ENABLE_CLEAR, 1u << (capture.channel / 2));
		channel_write(capture, ADMAC_CHANNEL_CONTROL,
			ADMAC_CONTROL_RESET_RINGS | ADMAC_CONTROL_CLEAR_COUNTERS);
		channel_write(capture, ADMAC_CHANNEL_CONTROL, 0);

		uint32 busWidth = channel_read(capture, ADMAC_CHANNEL_BUS_WIDTH)
			& ~(uint32)ADMAC_BUS_WIDTH_MASK;
		channel_write(capture, ADMAC_CHANNEL_BUS_WIDTH,
			busWidth | ADMAC_BUS_WIDTH_32BIT | ADMAC_BUS_WIDTH_FRAME_4_WORDS);
		channel_write(capture, ADMAC_CHANNEL_FIFO_CONTROL,
			((0x30 * MIC_SAMPLE_BYTES) << 16) | (0x18 * MIC_SAMPLE_BYTES));
		if (carveout) {
			channel_write(capture, ADMAC_CHANNEL_SRAM_CARVEOUT,
				ADMAC_SRAM_BLOCK << 16);
		}

		channel_write(capture, ADMAC_CHANNEL_STATUS(output),
			ADMAC_STATUS_DESCRIPTOR_DONE | ADMAC_STATUS_RING_ERROR);
		channel_write(capture, ADMAC_CHANNEL_MASK(output),
			ADMAC_STATUS_DESCRIPTOR_DONE | ADMAC_STATUS_RING_ERROR);

		capture.next_buffer = 0;
		capture.queued = 0;
		capture.completed = 0;
		capture.ring_errors = 0;
		capture.interrupts = 0;
		capture.consumed = 0;
		capture.overruns = 0;
		capture.start_time = system_time();
		capture.running = true;
		_CaptureFill();
		write32(capture, ADMAC_RX_ENABLE, 1u << (capture.channel / 2));
	}

	// whatever an earlier run left counted
	int32 count;
	if (get_sem_count(capture.completed_sem, &count) == B_OK && count > 0)
		acquire_sem_etc(capture.completed_sem, count, B_RELATIVE_TIMEOUT, 0);
	return B_OK;
}


void
AppleAOP::_CaptureStop()
{
	aop_capture& capture = fCapture;
	if (capture.registers == NULL)
		return;
	const uint32 output = capture.interrupt_index;
	InterruptsSpinLocker locker(capture.lock);
	write32(capture, ADMAC_RX_ENABLE_CLEAR, 1u << (capture.channel / 2));
	channel_write(capture, ADMAC_CHANNEL_MASK(output), 0);
	channel_write(capture, ADMAC_CHANNEL_STATUS(output),
		channel_read(capture, ADMAC_CHANNEL_STATUS(output)));
	capture.running = false;
	locker.Unlock();
	// a waiting exchange gives up
	release_sem_etc(capture.completed_sem, 1, B_DO_NOT_RESCHEDULE);
}


/*!	Floats in [-1, 1] to 32 bit integers, with the gain. */
void
AppleAOP::_Convert(uint32 dmaBuffer, uint32 clientBuffer)
{
	aop_capture& capture = fCapture;
	const uint32 samples = capture.buffer_frames * MIC_CHANNELS;
	const float* source = (const float*)(capture.dma
		+ (size_t)dmaBuffer * capture.buffer_frames * MIC_FRAME_BYTES);
	int32* target = capture.client + (size_t)clientBuffer * samples;
	const float factor = fGainFactor * 2147483648.0f;
	for (uint32 i = 0; i < samples; i++) {
		float value = source[i] * factor;
		if (value >= 2147483520.0f)
			target[i] = INT32_MAX;
		else if (value <= -2147483648.0f)
			target[i] = INT32_MIN;
		else if (value == value)
			target[i] = (int32)value;
		else
			target[i] = 0;
	}
}


/*!	Waits for the next finished DMA buffer and gives it to the client. */
status_t
AppleAOP::_CaptureExchange(multi_buffer_info* info)
{
	aop_capture& capture = fCapture;
	while (true) {
		status_t status = acquire_sem_etc(capture.completed_sem, 1,
			B_CAN_INTERRUPT | B_RELATIVE_TIMEOUT, 500000);
		if (status == B_TIMED_OUT) {
			INFO("no buffer for 0.5 s (%" B_PRIu64 " so far, %" B_PRIu32
				" interrupts, %" B_PRId32 " ring errors)\n", capture.completed,
				capture.interrupts, capture.ring_errors);
		}
		if (status != B_OK)
			return status;

		InterruptsSpinLocker locker(capture.lock);
		if (!capture.running)
			return B_INTERRUPTED;
		uint64 completed = capture.completed;
		if (completed == capture.consumed)
			continue;
		if (completed - capture.consumed >= DMA_BUFFERS) {
			// the oldest is being written again: the two newest are kept
			capture.overruns += completed - capture.consumed - 2;
			capture.consumed = completed - 2;
		}
		uint32 dmaBuffer = capture.consumed % DMA_BUFFERS;
		bigtime_t time = capture.completed_time[dmaBuffer];
		locker.Unlock();

		uint32 clientBuffer = capture.consumed % CLIENT_BUFFERS;
		_Convert(dmaBuffer, clientBuffer);
		capture.consumed++;

		info->flags = B_MULTI_BUFFER_RECORD;
		info->playback_buffer_cycle = -1;
		info->played_frames_count = 0;
		info->played_real_time = 0;
		info->record_buffer_cycle = clientBuffer;
		info->recorded_frames_count = capture.consumed * capture.buffer_frames;
		info->recorded_real_time = time;
		return B_OK;
	}
}
