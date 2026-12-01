/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Apple's audio DMA controller (ADMAC, "apple,admac"): it moves samples
	between memory and the I2S controller's serializers.

	A channel (even numbers send, odd ones receive) has a ring of four
	descriptors, each an address, a length and flags, written through one
	register a word at a time, and a ring of reports that tells which
	descriptors are done. A descriptor here is one of the stream's buffers,
	with its number as the descriptor's id: the ring is kept full with the
	buffers in turn, and every finished one raises the interrupt.

	The controller sits behind an IOMMU (the DART of the "SIO" block). Its
	stream is given translation and the buffers are mapped for it; a DART
	that is busy with something else is asked to let the stream bypass it
	instead.

	Registers after OpenBSD's apldma.c (ISC) and m1n1's
	proxyclient/m1n1/hw/admac.py (MIT), which also has the receive side
	and the channels' share of the controller's FIFO memory. That each
	channel has to be given such a share before it works on every machine
	is known from Linux' driver (GPL: read, not copied).
*/


#include "apple_audio.h"

#include <new>
#include <string.h>

#include <kernel.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include "apple_soc.h"


#define ADMAC_TX_ENABLE				0x0000	// a bit for each pair of channels
#define ADMAC_TX_ENABLE_CLEAR		0x0004
#define ADMAC_RX_ENABLE				0x0008
#define ADMAC_RX_ENABLE_CLEAR		0x000c
#define ADMAC_TX_INTERRUPTS(output)	(0x0030 + (output) * 4)
#define ADMAC_RX_INTERRUPTS(output)	(0x0040 + (output) * 4)
#define ADMAC_TX_SRAM_SIZE			0x0094
#define ADMAC_RX_SRAM_SIZE			0x0098

#define ADMAC_CHANNEL(channel)		(0x8000 + (channel) * 0x200)
#define ADMAC_CHANNEL_CONTROL		0x00
#define  ADMAC_CONTROL_RESET_RINGS	(1 << 0)
#define  ADMAC_CONTROL_CLEAR_COUNTERS (1 << 1)
#define ADMAC_CHANNEL_STATUS(output)	(0x10 + (output) * 4)
#define ADMAC_CHANNEL_MASK(output)		(0x20 + (output) * 4)
#define  ADMAC_STATUS_DESCRIPTOR_DONE	(1 << 0)
#define  ADMAC_STATUS_DESCRIPTORS_EMPTY	(1 << 4)
#define  ADMAC_STATUS_REPORTS_FULL		(1 << 5)
#define  ADMAC_STATUS_RING_ERROR		(1 << 6)
#define ADMAC_CHANNEL_BUS_WIDTH		0x40
#define  ADMAC_BUS_WIDTH_16BIT		0x01
#define  ADMAC_BUS_WIDTH_32BIT		0x02
#define  ADMAC_BUS_WIDTH_FRAME_2_WORDS 0x10
#define ADMAC_CHANNEL_SRAM_CARVEOUT	0x50	// size above, base below
#define ADMAC_CHANNEL_FIFO_CONTROL	0x54	// limit above, threshold below
#define ADMAC_CHANNEL_DESCRIPTOR_RING 0x70
#define ADMAC_CHANNEL_REPORT_RING	0x74
#define  ADMAC_RING_EMPTY			(1 << 8)
#define  ADMAC_RING_FULL			(1 << 9)
#define  ADMAC_RING_ERROR			(1 << 10)
#define ADMAC_TX_DESCRIPTOR_WRITE(channel)	(0x10000 + ((channel) / 2) * 4)
#define ADMAC_TX_REPORT_READ(channel)		(0x10100 + ((channel) / 2) * 4)
#define ADMAC_RX_DESCRIPTOR_WRITE(channel)	(0x14000 + ((channel) / 2) * 4)
#define ADMAC_RX_REPORT_READ(channel)		(0x14100 + ((channel) / 2) * 4)

#define ADMAC_DESCRIPTOR_NOTIFY		(1 << 16)
#define ADMAC_DESCRIPTOR_ID_MASK	0xff
#define ADMAC_RING_SIZE				4
#define ADMAC_SRAM_BLOCK			2048
#define ADMAC_REGISTER_SIZE			0x14200


static inline uint32
read32(audio_device* device, uint32 offset)
{
	return device->admac[offset / 4];
}


static inline void
write32(audio_device* device, uint32 offset, uint32 value)
{
	device->admac[offset / 4] = value;
}


static inline uint32
channel_read(audio_device* device, const audio_stream& stream, uint32 offset)
{
	return read32(device, ADMAC_CHANNEL(stream.channel) + offset);
}


static inline void
channel_write(audio_device* device, const audio_stream& stream, uint32 offset,
	uint32 value)
{
	write32(device, ADMAC_CHANNEL(stream.channel) + offset, value);
}


static size_t
frames_per_buffer(audio_device* device, const audio_stream& stream)
{
	return stream.buffer_bytes / apple_audio_frame_bytes(device);
}


/*!	Keeps the channel's descriptor ring full with the stream's buffers in
	turn. The stream lock is held.
*/
static void
fill_descriptors(audio_device* device, audio_stream& stream)
{
	const uint32 write = stream.capture
		? ADMAC_RX_DESCRIPTOR_WRITE(stream.channel)
		: ADMAC_TX_DESCRIPTOR_WRITE(stream.channel);

	// one descriptor for each buffer: the buffer the client is filling is
	// never also queued
	const uint32 limit = min_c(ADMAC_RING_SIZE, AUDIO_BUFFER_COUNT);
	while (stream.queued < limit) {
		if ((channel_read(device, stream, ADMAC_CHANNEL_DESCRIPTOR_RING)
				& ADMAC_RING_FULL) != 0) {
			break;
		}
		uint64 address = stream.device_address
			+ (uint64)stream.next_buffer * stream.buffer_bytes;
		write32(device, write, (uint32)address);
		write32(device, write, (uint32)(address >> 32));
		write32(device, write, (uint32)stream.buffer_bytes);
		write32(device, write, ADMAC_DESCRIPTOR_NOTIFY | stream.next_buffer);
		stream.next_buffer = (stream.next_buffer + 1) % AUDIO_BUFFER_COUNT;
		stream.queued++;
	}
}


/*!	What the channel has to say. Returns whether a buffer was finished.
	The stream lock is held.
*/
static bool
service_channel(audio_device* device, audio_stream& stream)
{
	const uint32 output = device->route.admac_interrupt_index;
	uint32 status = channel_read(device, stream,
		ADMAC_CHANNEL_STATUS(output));
	channel_write(device, stream, ADMAC_CHANNEL_STATUS(output), status);

	if ((status & ADMAC_STATUS_RING_ERROR) != 0) {
		// cleared by writing the error bit of either ring
		stream.ring_errors++;
		channel_write(device, stream, ADMAC_CHANNEL_DESCRIPTOR_RING,
			ADMAC_RING_ERROR);
		channel_write(device, stream, ADMAC_CHANNEL_REPORT_RING,
			ADMAC_RING_ERROR);
	}
	if (!stream.running)
		return false;

	// a report for each finished descriptor: four words, the last one has
	// the descriptor's id
	const uint32 read = stream.capture
		? ADMAC_RX_REPORT_READ(stream.channel)
		: ADMAC_TX_REPORT_READ(stream.channel);
	bool finished = false;
	for (int i = 0; i < ADMAC_RING_SIZE; i++) {
		if ((channel_read(device, stream, ADMAC_CHANNEL_REPORT_RING)
				& ADMAC_RING_EMPTY) != 0) {
			break;
		}
		read32(device, read);
		read32(device, read);
		read32(device, read);
		uint32 flags = read32(device, read);

		stream.done_buffer = (flags & ADMAC_DESCRIPTOR_ID_MASK)
			% AUDIO_BUFFER_COUNT;
		stream.first_done = true;
		stream.frames += frames_per_buffer(device, stream);
		if (stream.queued > 0)
			stream.queued--;
		finished = true;
	}
	if (finished)
		stream.real_time = system_time();
	fill_descriptors(device, stream);
	return finished;
}


static int32
admac_interrupt(void* data)
{
	audio_device* device = (audio_device*)data;
	const uint32 output = device->route.admac_interrupt_index;

	SpinLocker locker(device->stream_lock);
	uint32 transmitting = read32(device, ADMAC_TX_INTERRUPTS(output));
	uint32 receiving = read32(device, ADMAC_RX_INTERRUPTS(output));
	bool ours = false;
	bool wake = false;

	// The receiver first: started a moment before the transmitter, it is
	// done a moment before it, and what is told with the transmitter's
	// buffer includes it.
	if ((receiving & (1u << (device->record.channel / 2))) != 0
		&& device->record.area >= 0) {
		ours = true;
		service_channel(device, device->record);
	}
	if ((transmitting & (1u << (device->playback.channel / 2))) != 0) {
		ours = true;
		wake = service_channel(device, device->playback);
	}
	locker.Unlock();

	if (!ours)
		return B_UNHANDLED_INTERRUPT;
	if (wake) {
		// one buffer, one exchange: a client that fell behind does not
		// get to catch up with a burst
		int32 count;
		if (get_sem_count(device->buffer_sem, &count) == B_OK && count <= 0)
			release_sem_etc(device->buffer_sem, 1, B_DO_NOT_RESCHEDULE);
		return B_INVOKE_SCHEDULER;
	}
	return B_HANDLED_INTERRUPT;
}


status_t
admac_init(audio_device* device)
{
	const apple_audio_route& route = device->route;

	status_t status = apple_pmgr_power_on(route.admac_node, "apple_audio dma");
	if (status != B_OK)
		return status;

	phys_addr_t base;
	size_t size;
	if (!apple_fdt_node_reg(route.admac_node, 0, &base, &size)
		|| size < ADMAC_REGISTER_SIZE) {
		return B_BAD_DATA;
	}
	void* mapped;
	device->admac_area = map_physical_memory("apple admac", base, size,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (device->admac_area < 0)
		return device->admac_area;
	device->admac = (volatile uint32*)mapped;

	device->playback.capture = false;
	device->playback.channel = route.tx_channel;
	device->record.capture = true;
	device->record.channel = route.rx_channel;

	// nothing of ours runs, nothing of ours interrupts
	const uint32 output = route.admac_interrupt_index;
	write32(device, ADMAC_TX_ENABLE_CLEAR, 1u << (route.tx_channel / 2));
	channel_write(device, device->playback, ADMAC_CHANNEL_MASK(output), 0);
	if (route.has_rx_channel) {
		write32(device, ADMAC_RX_ENABLE_CLEAR, 1u << (route.rx_channel / 2));
		channel_write(device, device->record, ADMAC_CHANNEL_MASK(output), 0);
	}

	// The memory the controller may reach: its stream of the IOMMU gets
	// translation, or, where that DART is not ours to set up, bypass.
	if (route.dart_node >= 0) {
		AppleDart* dart = new(std::nothrow) AppleDart();
		if (dart == NULL)
			return B_NO_MEMORY;
		status = dart->Init(route.dart_node);
		if (status == B_OK)
			status = dart->AttachStream(route.dart_stream);
		if (status == B_OK)
			device->dart = dart;
		else {
			delete dart;
			INFO("the DMA controller's IOMMU cannot translate for it (%s): "
				"trying bypass\n", strerror(status));
			status = apple_dart_bypass(route.admac_node, "apple_audio");
			if (status != B_OK) {
				ERROR("no way through the DMA controller's IOMMU: %s\n",
					strerror(status));
				return status;
			}
			device->dart_bypass = true;
		}
	}

	// the interrupt controller's input n is vector 32 + n
	device->admac_vector = 32 + route.admac_interrupt;
	status = install_io_interrupt_handler(device->admac_vector,
		admac_interrupt, device, 0);
	if (status != B_OK) {
		ERROR("no interrupt handler on vector %" B_PRId32 ": %s\n",
			device->admac_vector, strerror(status));
		return status;
	}
	device->admac_handler = true;

	INFO("DMA controller: channels %" B_PRIu32 " (out) and %" B_PRIu32
		" (in%s), interrupt output %" B_PRIu32 " on vector %" B_PRId32
		", FIFO memory %" B_PRIu32 " and %" B_PRIu32 " bytes, %s\n",
		route.tx_channel, route.rx_channel,
		route.has_rx_channel ? "" : ", none", output, device->admac_vector,
		read32(device, ADMAC_TX_SRAM_SIZE), read32(device, ADMAC_RX_SRAM_SIZE),
		device->dart != NULL ? "translated by its IOMMU"
			: device->dart_bypass ? "IOMMU bypassed" : "no IOMMU");
	return B_OK;
}


void
admac_uninit(audio_device* device)
{
	if (device->admac != NULL) {
		admac_stop(device, device->playback);
		if (device->route.has_rx_channel)
			admac_stop(device, device->record);
	}
	if (device->admac_handler) {
		remove_io_interrupt_handler(device->admac_vector, admac_interrupt,
			device);
		device->admac_handler = false;
	}
	admac_free(device, device->playback);
	admac_free(device, device->record);
	// (the stream of the IOMMU stays as it is: translating, with nothing
	// mapped, it lets the controller reach nothing)
	delete device->dart;
	device->dart = NULL;
	if (device->admac_area >= 0)
		delete_area(device->admac_area);
	device->admac_area = -1;
	device->admac = NULL;
}


/*!	The stream's buffers: one piece of memory that the Media Kit's add-on
	writes to or reads from and the controller moves, in whole pages of the
	IOMMU (16 KiB).
*/
status_t
admac_allocate(audio_device* device, audio_stream& stream, size_t bufferBytes)
{
	admac_free(device, stream);

	size_t size = ROUNDUP(bufferBytes * AUDIO_BUFFER_COUNT,
		APPLE_DART_PAGE_SIZE);
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = APPLE_DART_PAGE_SIZE;

	void* address;
	area_id area = create_area_etc(B_SYSTEM_TEAM,
		stream.capture ? "apple audio record" : "apple audio playback", size,
		B_CONTIGUOUS, B_READ_AREA | B_WRITE_AREA | B_KERNEL_READ_AREA
			| B_KERNEL_WRITE_AREA, 0, 0, &virtualRestrictions,
		&physicalRestrictions, &address);
	if (area < 0)
		return area;

	physical_entry entry;
	status_t status = get_memory_map(address, size, &entry, 1);
	if (status == B_OK && entry.size < size)
		status = B_ERROR;
	uint64 deviceAddress = entry.address;
	if (status == B_OK && device->dart != NULL) {
		status = device->dart->Map(device->route.dart_stream, entry.address,
			size, &deviceAddress);
	}
	if (status != B_OK) {
		ERROR("no DMA memory (%" B_PRIuSIZE " bytes): %s\n", size,
			strerror(status));
		delete_area(area);
		return status;
	}
	// Uncached for the CPU, as Linux has the buffers of this controller
	// (write combining): whatever the client writes is in memory when the
	// controller reads it, without cache maintenance.
	status = vm_set_area_memory_type(area, entry.address,
		B_WRITE_COMBINING_MEMORY);
	if (status != B_OK) {
		ERROR("DMA memory not made uncached: %s\n", strerror(status));
		if (device->dart != NULL) {
			device->dart->Unmap(device->route.dart_stream, deviceAddress,
				size);
		}
		delete_area(area);
		return status;
	}
	memset(address, 0, size);

	stream.area = area;
	stream.buffers = (uint8*)address;
	stream.buffer_bytes = bufferBytes;
	stream.area_size = size;
	stream.device_address = deviceAddress;
	stream.mapped = device->dart != NULL;
	TRACE("%s buffers: %" B_PRIuSIZE " bytes at %#" B_PRIxPHYSADDR
		", for the controller at %#" B_PRIx64 "\n",
		stream.capture ? "record" : "playback", size, entry.address,
		deviceAddress);
	return B_OK;
}


void
admac_free(audio_device* device, audio_stream& stream)
{
	if (stream.area < 0)
		return;
	if (stream.mapped && device->dart != NULL) {
		device->dart->Unmap(device->route.dart_stream, stream.device_address,
			stream.area_size);
	}
	delete_area(stream.area);
	stream.area = -1;
	stream.buffers = NULL;
	stream.buffer_bytes = 0;
	stream.mapped = false;
}


status_t
admac_start(audio_device* device, audio_stream& stream)
{
	if (stream.area < 0)
		return B_NO_INIT;
	const uint32 output = device->route.admac_interrupt_index;
	const bool narrow = device->format == B_FMT_16BIT;
	const uint32 wordBytes = narrow ? 2 : 4;

	// A share of the controller's FIFO memory: the first block of the
	// direction's, which no other channel is using (this driver is the
	// only one the controller has).
	uint32 sramSize = read32(device,
		stream.capture ? ADMAC_RX_SRAM_SIZE : ADMAC_TX_SRAM_SIZE);
	if (sramSize >= ADMAC_SRAM_BLOCK && sramSize <= 0x10000) {
		stream.carveout = ADMAC_SRAM_BLOCK << 16;
		stream.has_carveout = true;
	} else {
		stream.has_carveout = false;
		INFO("channel %" B_PRIu32 ": the controller reports %" B_PRIu32
			" bytes of FIFO memory: the channel's share is left as it is "
			"(%#" B_PRIx32 ")\n", stream.channel, sramSize,
			channel_read(device, stream, ADMAC_CHANNEL_SRAM_CARVEOUT));
	}

	InterruptsSpinLocker locker(device->stream_lock);

	channel_write(device, stream, ADMAC_CHANNEL_CONTROL,
		ADMAC_CONTROL_RESET_RINGS | ADMAC_CONTROL_CLEAR_COUNTERS);
	channel_write(device, stream, ADMAC_CHANNEL_CONTROL, 0);

	// words of a sample each, two to a frame
	channel_write(device, stream, ADMAC_CHANNEL_BUS_WIDTH,
		(narrow ? ADMAC_BUS_WIDTH_16BIT : ADMAC_BUS_WIDTH_32BIT)
			| ADMAC_BUS_WIDTH_FRAME_2_WORDS);
	// how full the FIFO may get, and from where on it asks for more
	// (48 and 24 words, as the references set it)
	channel_write(device, stream, ADMAC_CHANNEL_FIFO_CONTROL,
		((0x30 * wordBytes) << 16) | (0x18 * wordBytes));
	if (stream.has_carveout) {
		channel_write(device, stream, ADMAC_CHANNEL_SRAM_CARVEOUT,
			stream.carveout);
	}

	channel_write(device, stream, ADMAC_CHANNEL_STATUS(output),
		ADMAC_STATUS_DESCRIPTOR_DONE | ADMAC_STATUS_RING_ERROR);
	channel_write(device, stream, ADMAC_CHANNEL_MASK(output),
		ADMAC_STATUS_DESCRIPTOR_DONE | ADMAC_STATUS_RING_ERROR);

	stream.next_buffer = 0;
	stream.queued = 0;
	stream.done_buffer = 0;
	stream.first_done = false;
	stream.frames = 0;
	stream.real_time = system_time();
	stream.ring_errors = 0;
	stream.running = true;
	fill_descriptors(device, stream);

	write32(device, stream.capture ? ADMAC_RX_ENABLE : ADMAC_TX_ENABLE,
		1u << (stream.channel / 2));
	return B_OK;
}


void
admac_stop(audio_device* device, audio_stream& stream)
{
	const uint32 output = device->route.admac_interrupt_index;

	InterruptsSpinLocker locker(device->stream_lock);
	write32(device,
		stream.capture ? ADMAC_RX_ENABLE_CLEAR : ADMAC_TX_ENABLE_CLEAR,
		1u << (stream.channel / 2));
	channel_write(device, stream, ADMAC_CHANNEL_MASK(output), 0);
	channel_write(device, stream, ADMAC_CHANNEL_STATUS(output),
		channel_read(device, stream, ADMAC_CHANNEL_STATUS(output)));
	int32 errors = stream.running ? stream.ring_errors : 0;
	stream.running = false;
	locker.Unlock();

	if (errors > 0) {
		INFO("channel %" B_PRIu32 " had %" B_PRId32 " ring errors\n",
			stream.channel, errors);
	}
}
