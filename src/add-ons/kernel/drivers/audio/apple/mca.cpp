/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Apple's I2S controller (MCA, "apple,mca") and the clock of one of its
	clusters (a channel of the NCO, "apple,nco").

	A cluster is a clock divider, a frame sync generator and serializers
	(two for sending, two for receiving); a port is a set of pins. The jack
	codec hangs on the port with the cluster's number, and the cluster's
	first transmitter and receiver do the work: the Mac gives the bit clock
	and the frame sync, the codec follows.

	The frame, as Linux sets it up for this codec on this machine: 64 bit
	clocks, the frame sync high for the first 32 (the left sample) and low
	for the second (the right one), the data one bit clock after the edge,
	changing on the rising edge of the bit clock. Slots of 32 bits whatever
	the sample size is: the DMA side says how many bits of a word are a
	sample ("pad").

	Registers after OpenBSD's aplmca.c and aplnco.c (ISC) and m1n1's
	proxyclient/m1n1/hw/mca.py (MIT), which also has the receiver's. What
	Linux' driver (GPL: read, not copied) does beyond those and is done
	here too, because the hardware asks for it: the serializer is reset
	before each start, with its sync source parked meanwhile; and a
	cluster's power domain comes up only once its clock runs.
*/


#include "apple_audio.h"

#include <string.h>

#include "apple_soc.h"


// a cluster's registers (the first block, 16 KiB for each cluster)
#define MCA_CLUSTER_STRIDE			0x4000
#define MCA_MCLK_STATUS				0x000
#define  MCA_MCLK_STATUS_ENABLE		(1 << 0)
#define MCA_MCLK_CONF				0x004
#define  MCA_MCLK_CONF_DIVIDER_SHIFT 8
#define MCA_SYNCGEN_STATUS			0x100
#define  MCA_SYNCGEN_STATUS_ENABLE	(1 << 0)
#define MCA_SYNCGEN_MCLK_SEL		0x104
#define MCA_SYNCGEN_HI_PERIOD		0x108
#define MCA_SYNCGEN_LO_PERIOD		0x10c
#define MCA_PORT_ENABLES			0x600
#define  MCA_PORT_ENABLES_CLOCKS	(3 << 1)
#define  MCA_PORT_ENABLES_TX_DATA	(1 << 3)
#define MCA_PORT_CLOCK_SEL			0x604
#define  MCA_PORT_CLOCK_SEL_SHIFT	8
#define MCA_PORT_DATA_SEL			0x608
#define  MCA_PORT_DATA_SEL_TXA(cluster)	(1 << ((cluster) * 2))

// the serializers of a cluster
#define MCA_RXA						0x200
#define MCA_TXA						0x300
#define MCA_SERDES_STATUS			0x00
#define  MCA_SERDES_STATUS_ENABLE	(1 << 0)
#define  MCA_SERDES_STATUS_RESET	(1 << 1)
#define MCA_TX_SERDES_CONF			0x04
#define MCA_TX_SERDES_BITSTART		0x08
#define MCA_TX_SERDES_SLOTMASK		0x0c	// four
#define MCA_RX_SERDES_PORT			0x04	// a bit for each port to listen to
#define MCA_RX_SERDES_CONF			0x08
#define MCA_RX_SERDES_BITSTART		0x0c
#define MCA_RX_SERDES_SLOTMASK		0x10	// two
#define  MCA_SERDES_CONF_SLOTS_MASK	(0xf << 0)	// slots less one
#define  MCA_SERDES_CONF_WIDTH_MASK	(0x1f << 4)
#define  MCA_SERDES_CONF_WIDTH_32	(0x10 << 4)
#define  MCA_SERDES_CONF_BCLK_POLARITY (1 << 10)
#define  MCA_SERDES_CONF_UNKNOWN1	(1 << 12)
#define  MCA_SERDES_CONF_UNKNOWN2	(1 << 13)
#define  MCA_SERDES_CONF_UNKNOWN3	(1 << 14)	// "idle undriven", sending
#define  MCA_SERDES_CONF_NO_FEEDBACK (1 << 15)	// receiving
#define  MCA_SERDES_CONF_SYNC_MASK	(7 << 16)
#define  MCA_SERDES_CONF_SYNC_SHIFT	16
#define  MCA_SERDES_CONF_SYNC_PARKED 7

// the second block: what sits between a cluster and its DMA channels
#define MCA_SWITCH_STRIDE			0x8000
#define MCA_DMA_ADAPTER_A			0x0000
#define  MCA_DMA_ADAPTER_TX_PAD_SHIFT		0	// low bits to fill in
#define  MCA_DMA_ADAPTER_TX_CHANNELS_SHIFT	5
#define  MCA_DMA_ADAPTER_RX_PAD_SHIFT		8	// high bits to keep
#define  MCA_DMA_ADAPTER_RX_CHANNELS_SHIFT	13
#define  MCA_DMA_ADAPTER_CHANNELS_SHIFT		20

// a channel of the NCO
#define NCO_CHANNEL_STRIDE			0x4000
#define NCO_CONTROL					0x00
#define  NCO_CONTROL_ENABLE			(1u << 31)
#define NCO_DIVIDER					0x04
#define NCO_INCREMENT1				0x08
#define NCO_INCREMENT2				0x0c


static inline uint32
read32(volatile uint32* base, uint32 offset)
{
	return base[offset / 4];
}


static inline void
write32(volatile uint32* base, uint32 offset, uint32 value)
{
	base[offset / 4] = value;
}


static inline void
modify32(volatile uint32* base, uint32 offset, uint32 mask, uint32 value)
{
	base[offset / 4] = (base[offset / 4] & ~mask) | value;
}


static status_t
map_registers(const char* name, int node, int index, size_t minSize,
	area_id* _area, volatile uint32** _registers)
{
	phys_addr_t base;
	size_t size;
	if (!apple_fdt_node_reg(node, index, &base, &size) || size < minSize
		|| (base & (B_PAGE_SIZE - 1)) != 0) {
		return B_BAD_DATA;
	}
	void* mapped;
	area_id area = map_physical_memory(name, base, size,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (area < 0)
		return area;
	*_area = area;
	*_registers = (volatile uint32*)mapped;
	return B_OK;
}


static void
quiesce(audio_device* device)
{
	modify32(device->mca, MCA_TXA + MCA_SERDES_STATUS,
		MCA_SERDES_STATUS_ENABLE, 0);
	modify32(device->mca, MCA_RXA + MCA_SERDES_STATUS,
		MCA_SERDES_STATUS_ENABLE, 0);
	modify32(device->mca, MCA_SYNCGEN_STATUS, MCA_SYNCGEN_STATUS_ENABLE, 0);
	modify32(device->mca, MCA_MCLK_STATUS, MCA_MCLK_STATUS_ENABLE, 0);
}


status_t
mca_init(audio_device* device)
{
	const apple_audio_route& route = device->route;

	// The block's own power domain is the first of the node's; the
	// clusters' follow and wait for their clocks (mca_start_clocks()).
	status_t status = apple_pmgr_power_on_index(route.mca_node, 0,
		"apple_audio");
	if (status != B_OK)
		return status;
	// Whatever the boot loader did with the block is undone: the
	// controllers start from their reset state, as under Linux. (The DMA
	// controller names the same reset.)
	status = apple_pmgr_reset(route.mca_node, "apple_audio");
	if (status != B_OK && status != B_ENTRY_NOT_FOUND) {
		ERROR("no reset of the audio block: %s\n", strerror(status));
		return status;
	}

	volatile uint32* clusters;
	status = map_registers("apple mca", route.mca_node, 0,
		(route.cluster + 1) * MCA_CLUSTER_STRIDE, &device->mca_area,
		&clusters);
	if (status == B_OK) {
		status = map_registers("apple mca switch", route.mca_node, 1,
			route.cluster * MCA_SWITCH_STRIDE + B_PAGE_SIZE,
			&device->switch_area, &device->mca_switch);
	}
	volatile uint32* channels = NULL;
	if (status == B_OK) {
		status = map_registers("apple nco", route.nco_node, 0,
			(route.nco_channel + 1) * NCO_CHANNEL_STRIDE, &device->nco_area,
			&channels);
	}
	if (status != B_OK) {
		ERROR("registers of the I2S controller or its clock not mapped: "
			"%s\n", strerror(status));
		return status;
	}
	device->mca = clusters + route.cluster * MCA_CLUSTER_STRIDE / 4;
	device->mca_switch += route.cluster * MCA_SWITCH_STRIDE / 4;
	device->nco = channels + route.nco_channel * NCO_CHANNEL_STRIDE / 4;

	INFO("cluster %" B_PRIu32 ": clock status %#" B_PRIx32 ", sync generator "
		"%#" B_PRIx32 ", transmitter %#" B_PRIx32 " (configuration %#"
		B_PRIx32 "), port %#" B_PRIx32 "; NCO channel %" B_PRIu32
		": control %#" B_PRIx32 "\n", route.cluster,
		read32(device->mca, MCA_MCLK_STATUS),
		read32(device->mca, MCA_SYNCGEN_STATUS),
		read32(device->mca, MCA_TXA + MCA_SERDES_STATUS),
		read32(device->mca, MCA_TXA + MCA_TX_SERDES_CONF),
		read32(device->mca, MCA_PORT_ENABLES), route.nco_channel,
		read32(device->nco, NCO_CONTROL));

	quiesce(device);
	return B_OK;
}


void
mca_uninit(audio_device* device)
{
	if (device->mca != NULL)
		mca_stop_clocks(device);
	area_id* areas[] = { &device->mca_area, &device->switch_area,
		&device->nco_area };
	for (size_t i = 0; i < B_COUNT_OF(areas); i++) {
		if (*areas[i] >= 0)
			delete_area(*areas[i]);
		*areas[i] = -1;
	}
	device->mca = device->mca_switch = device->nco = NULL;
}


static void
configure_serializers(audio_device* device)
{
	const uint32 cluster = device->route.cluster;
	const uint32 sync = (cluster + 1) << MCA_SERDES_CONF_SYNC_SHIFT;
	const uint32 unusedSlots = ~((1u << AUDIO_CHANNELS) - 1);

	// sending: data changes on the rising edge of the bit clock (the
	// polarity bit clear), one bit clock after the frame sync's edge
	modify32(device->mca, MCA_TXA + MCA_TX_SERDES_CONF,
		MCA_SERDES_CONF_SLOTS_MASK | MCA_SERDES_CONF_WIDTH_MASK
			| MCA_SERDES_CONF_BCLK_POLARITY | MCA_SERDES_CONF_UNKNOWN1
			| MCA_SERDES_CONF_UNKNOWN2 | MCA_SERDES_CONF_UNKNOWN3
			| MCA_SERDES_CONF_SYNC_MASK,
		(AUDIO_CHANNELS - 1) | MCA_SERDES_CONF_WIDTH_32
			| MCA_SERDES_CONF_UNKNOWN1 | MCA_SERDES_CONF_UNKNOWN2
			| MCA_SERDES_CONF_UNKNOWN3 | sync);
	write32(device->mca, MCA_TXA + MCA_TX_SERDES_BITSTART, 1);
	write32(device->mca, MCA_TXA + MCA_TX_SERDES_SLOTMASK, 0xffffffff);
	write32(device->mca, MCA_TXA + MCA_TX_SERDES_SLOTMASK + 4, unusedSlots);
	write32(device->mca, MCA_TXA + MCA_TX_SERDES_SLOTMASK + 8, 0xffffffff);
	write32(device->mca, MCA_TXA + MCA_TX_SERDES_SLOTMASK + 12, unusedSlots);

	if (device->capture_enabled) {
		modify32(device->mca, MCA_RXA + MCA_RX_SERDES_CONF,
			MCA_SERDES_CONF_SLOTS_MASK | MCA_SERDES_CONF_WIDTH_MASK
				| MCA_SERDES_CONF_BCLK_POLARITY | MCA_SERDES_CONF_UNKNOWN1
				| MCA_SERDES_CONF_UNKNOWN2 | MCA_SERDES_CONF_UNKNOWN3
				| MCA_SERDES_CONF_NO_FEEDBACK | MCA_SERDES_CONF_SYNC_MASK,
			(AUDIO_CHANNELS - 1) | MCA_SERDES_CONF_WIDTH_32
				| MCA_SERDES_CONF_UNKNOWN1 | MCA_SERDES_CONF_UNKNOWN2
				| MCA_SERDES_CONF_NO_FEEDBACK | sync);
		write32(device->mca, MCA_RXA + MCA_RX_SERDES_BITSTART, 1);
		write32(device->mca, MCA_RXA + MCA_RX_SERDES_SLOTMASK, 0xffffffff);
		write32(device->mca, MCA_RXA + MCA_RX_SERDES_SLOTMASK + 4,
			unusedSlots);
		// the receiver listens to the data pin of the cluster's own port
		write32(device->mca, MCA_RXA + MCA_RX_SERDES_PORT, 1u << cluster);
	}

	// A DMA word is a sample at its low end: "pad" is what is missing to
	// 32 bits. Sending, that many low bits are added; receiving, only the
	// upper bits of a slot are kept. (24 bit samples come from the Media
	// Kit as 32 bit numbers already: nothing to pad.)
	const uint32 pad = device->format == B_FMT_16BIT ? 16 : 0;
	write32(device->mca_switch, MCA_DMA_ADAPTER_A,
		(pad << MCA_DMA_ADAPTER_TX_PAD_SHIFT)
			| (2 << MCA_DMA_ADAPTER_TX_CHANNELS_SHIFT)
			| (pad << MCA_DMA_ADAPTER_RX_PAD_SHIFT)
			| (2 << MCA_DMA_ADAPTER_RX_CHANNELS_SHIFT)
			| (AUDIO_CHANNELS << MCA_DMA_ADAPTER_CHANNELS_SHIFT));
}


/*!	Bit clock and frame sync at the port's pins, nothing sent or received
	yet. The codec needs them before it can do anything with samples.
*/
status_t
mca_start_clocks(audio_device* device)
{
	const apple_audio_route& route = device->route;
	const uint32 cluster = route.cluster;
	if (device->clocks_running)
		return B_OK;

	apple_nco_setting setting;
	if (!apple_nco_compute(route.nco_parent_rate, AUDIO_BIT_CLOCK, &setting))
		return B_BAD_VALUE;

	quiesce(device);

	// the port's pins are the cluster's: its clocks out, its first
	// transmitter's data out
	write32(device->mca, MCA_PORT_ENABLES,
		MCA_PORT_ENABLES_CLOCKS | MCA_PORT_ENABLES_TX_DATA);
	write32(device->mca, MCA_PORT_CLOCK_SEL,
		(cluster + 1) << MCA_PORT_CLOCK_SEL_SHIFT);
	write32(device->mca, MCA_PORT_DATA_SEL, MCA_PORT_DATA_SEL_TXA(cluster));

	configure_serializers(device);

	// the frame sync: high for the first half of a frame, low for the
	// second (each register is a count of bit clocks less one); the bit
	// clock is the NCO's output undivided
	write32(device->mca, MCA_SYNCGEN_HI_PERIOD, AUDIO_FRAME_BITS / 2 - 1);
	write32(device->mca, MCA_SYNCGEN_LO_PERIOD, AUDIO_FRAME_BITS / 2 - 1);
	write32(device->mca, MCA_MCLK_CONF, 1 << MCA_MCLK_CONF_DIVIDER_SHIFT);

	// the clock: changed only while it is off
	uint32 control = read32(device->nco, NCO_CONTROL);
	write32(device->nco, NCO_CONTROL, control & ~NCO_CONTROL_ENABLE);
	write32(device->nco, NCO_DIVIDER, setting.divider);
	write32(device->nco, NCO_INCREMENT1, setting.increment1);
	write32(device->nco, NCO_INCREMENT2, setting.increment2);
	write32(device->nco, NCO_CONTROL, control | NCO_CONTROL_ENABLE);

	// The cluster's power domain is "externally clocked": it only comes
	// up now that its clock runs.
	status_t status = apple_pmgr_power_on_index(route.mca_node, cluster + 1,
		"apple_audio cluster");
	if (status != B_OK) {
		write32(device->nco, NCO_CONTROL, control & ~NCO_CONTROL_ENABLE);
		return status;
	}

	write32(device->mca, MCA_SYNCGEN_MCLK_SEL, cluster + 1);
	modify32(device->mca, MCA_SYNCGEN_STATUS, MCA_SYNCGEN_STATUS_ENABLE,
		MCA_SYNCGEN_STATUS_ENABLE);
	modify32(device->mca, MCA_MCLK_STATUS, MCA_MCLK_STATUS_ENABLE,
		MCA_MCLK_STATUS_ENABLE);

	device->clocks_running = true;
	TRACE("clocks: NCO divider %#" B_PRIx32 ", increments %" B_PRIu32 " and %"
		B_PRId32 " (%" B_PRIu32 " Hz), control %#" B_PRIx32 "; clock status %#"
		B_PRIx32 ", sync generator %#" B_PRIx32 ", transmitter configuration "
		"%#" B_PRIx32 ", DMA adapter %#" B_PRIx32 "\n", setting.divider,
		setting.increment1, (int32)setting.increment2,
		apple_nco_rate(route.nco_parent_rate, &setting),
		read32(device->nco, NCO_CONTROL),
		read32(device->mca, MCA_MCLK_STATUS),
		read32(device->mca, MCA_SYNCGEN_STATUS),
		read32(device->mca, MCA_TXA + MCA_TX_SERDES_CONF),
		read32(device->mca_switch, MCA_DMA_ADAPTER_A));
	return B_OK;
}


void
mca_stop_clocks(audio_device* device)
{
	quiesce(device);
	write32(device->mca, MCA_PORT_ENABLES, 0);
	write32(device->mca, MCA_PORT_DATA_SEL, 0);
	modify32(device->nco, NCO_CONTROL, NCO_CONTROL_ENABLE, 0);
	device->clocks_running = false;
}


/*!	A serializer wants a reset before it starts, and its sync source parked
	while it has it. Call this before the DMA channel is started.
*/
void
mca_prepare_stream(audio_device* device, bool capture)
{
	const uint32 unit = capture ? MCA_RXA : MCA_TXA;
	const uint32 conf = unit
		+ (capture ? MCA_RX_SERDES_CONF : MCA_TX_SERDES_CONF);
	const uint32 parked
		= MCA_SERDES_CONF_SYNC_PARKED << MCA_SERDES_CONF_SYNC_SHIFT;
	const uint32 sync
		= (device->route.cluster + 1) << MCA_SERDES_CONF_SYNC_SHIFT;

	modify32(device->mca, conf, MCA_SERDES_CONF_SYNC_MASK, 0);
	modify32(device->mca, conf, MCA_SERDES_CONF_SYNC_MASK, parked);
	modify32(device->mca, unit + MCA_SERDES_STATUS,
		MCA_SERDES_STATUS_ENABLE | MCA_SERDES_STATUS_RESET,
		MCA_SERDES_STATUS_RESET);
	// the reset bit clears itself; Linux gives it 25 µs
	bigtime_t deadline = system_time() + 1000;
	spin(25);
	while ((read32(device->mca, unit + MCA_SERDES_STATUS)
			& MCA_SERDES_STATUS_RESET) != 0) {
		if (system_time() > deadline) {
			ERROR("the %s's reset does not end (status %#" B_PRIx32 ")\n",
				capture ? "receiver" : "transmitter",
				read32(device->mca, unit + MCA_SERDES_STATUS));
			break;
		}
		spin(25);
	}
	modify32(device->mca, conf, MCA_SERDES_CONF_SYNC_MASK, 0);
	modify32(device->mca, conf, MCA_SERDES_CONF_SYNC_MASK, sync);
	// the DMA channel starts next: Linux gives the serializer 100 µs to
	// settle before that, which it found necessary for a reliable start
	spin(100);
}


void
mca_start_stream(audio_device* device, bool capture)
{
	modify32(device->mca,
		(capture ? MCA_RXA : MCA_TXA) + MCA_SERDES_STATUS,
		MCA_SERDES_STATUS_ENABLE | MCA_SERDES_STATUS_RESET,
		MCA_SERDES_STATUS_ENABLE);
}


void
mca_stop_stream(audio_device* device, bool capture)
{
	modify32(device->mca,
		(capture ? MCA_RXA : MCA_TXA) + MCA_SERDES_STATUS,
		MCA_SERDES_STATUS_ENABLE, 0);
}
