/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The audio driver's way through the device tree, and the NCO's
	arithmetic. See audio_tree.h.

	The tree, as the Linux bindings have it ("apple,macaudio", "apple,mca",
	"apple,admac", "apple,nco") and as m1n1 hands it over:

		sound { compatible = "apple,macaudio";
			dai-link@1 { link-name = "Headphone Jack";
				cpu { sound-dai = <&mca 2>; };
				codec { sound-dai = <&jack_codec>; }; }; };
		mca: i2s { reg = <clusters>, <switch>;
			clocks = <&nco 0>, <&nco 1>, ...;        one per cluster
			power-domains = <&audio>, <&mca0>, ...;  the block, the clusters
			dmas = <&admac 0>, <&admac 1>, ...;
			dma-names = "tx0a", "rx0a", "tx0b", "rx0b", "tx1a", ...; };
		admac: dma-controller { dma-channels = <24>;
			interrupts-extended = <0>, <&aic 0 626 4>, <0>, <0>;
			iommus = <&sio_dart 2>; };
		nco: clock-controller { clocks = <&nco_ref>; };

	The NCO's arithmetic is OpenBSD's (sys/arch/arm64/dev/aplnco.c, ISC).
*/


#include "audio_tree.h"

#include <stdio.h>
#include <string.h>

extern "C" {
#include <libfdt.h>
}


#define MCA_CLUSTER_STRIDE	0x4000
#define NCO_CHANNEL_STRIDE	0x4000

// the divider's integer part is kept as the state of an 11 bit shift
// register with feedback
#define NCO_LFSR_POLYNOMIAL	0xa01
#define NCO_LFSR_MASK		0x7ff


static uint32_t
cell(const fdt32_t* cells, int index)
{
	return fdt32_to_cpu(cells[index]);
}


static const fdt32_t*
cells_of(const void* fdt, int node, const char* property, int* _count)
{
	int length;
	const fdt32_t* cells = (const fdt32_t*)fdt_getprop(fdt, node, property,
		&length);
	if (cells == NULL || length < 0 || length % 4 != 0) {
		*_count = 0;
		return NULL;
	}
	*_count = length / 4;
	return cells;
}


static uint32_t
cell_property(const void* fdt, int node, const char* property,
	uint32_t defaultValue)
{
	int count;
	const fdt32_t* cells = cells_of(fdt, node, property, &count);
	return cells != NULL && count == 1 ? cell(cells, 0) : defaultValue;
}


//!	The size of the "reg" entry \a index, by the parent's cell counts.
static bool
reg_size(const void* fdt, int node, int index, uint64_t* _size)
{
	int parent = fdt_parent_offset(fdt, node);
	if (parent < 0)
		return false;
	int addressCells = (int)cell_property(fdt, parent, "#address-cells", 2);
	int sizeCells = (int)cell_property(fdt, parent, "#size-cells", 1);
	if (addressCells < 1 || addressCells > 2 || sizeCells < 1
		|| sizeCells > 2) {
		return false;
	}
	int count;
	const fdt32_t* reg = cells_of(fdt, node, "reg", &count);
	int entry = addressCells + sizeCells;
	if (reg == NULL || (index + 1) * entry > count)
		return false;
	uint64_t size = 0;
	for (int i = 0; i < sizeCells; i++)
		size = (size << 32) | cell(reg, index * entry + addressCells + i);
	*_size = size;
	return true;
}


static void
copy_string(const void* fdt, int node, const char* property, char* buffer,
	size_t size)
{
	int length;
	const char* string = (const char*)fdt_getprop(fdt, node, property,
		&length);
	buffer[0] = '\0';
	if (string == NULL || length <= 0 || string[length - 1] != '\0')
		return;
	snprintf(buffer, size, "%s", string);
}


//!	The index of \a name in the list of strings \a property, or negative.
static int
string_index(const void* fdt, int node, const char* property,
	const char* name)
{
	int length;
	const char* list = (const char*)fdt_getprop(fdt, node, property,
		&length);
	int index = 0;
	while (list != NULL && length > 0) {
		const char* end = (const char*)memchr(list, 0, length);
		if (end == NULL)
			break;
		if (strcmp(list, name) == 0)
			return index;
		length -= end - list + 1;
		list = end + 1;
		index++;
	}
	return -1;
}


/*!	The entry \a index of a list of references \a property: a phandle
	followed by as many cells as the node it names says in \a cellsProperty.
	An empty phandle is an entry without cells.
*/
static bool
reference_at(const void* fdt, int node, const char* property,
	const char* cellsProperty, int index, int* _target,
	const fdt32_t** _arguments, int* _argumentCount)
{
	int count;
	const fdt32_t* cells = cells_of(fdt, node, property, &count);
	int position = 0;
	for (int i = 0; cells != NULL && position < count; i++) {
		uint32_t phandle = cell(cells, position++);
		int target = -1;
		int arguments = 0;
		if (phandle != 0) {
			target = fdt_node_offset_by_phandle(fdt, phandle);
			if (target < 0)
				return false;
			arguments = (int)cell_property(fdt, target, cellsProperty, 0);
			if (arguments < 0 || arguments > 8
				|| position + arguments > count) {
				return false;
			}
		}
		if (i == index) {
			if (target < 0)
				return false;
			*_target = target;
			*_arguments = cells + position;
			*_argumentCount = arguments;
			return true;
		}
		position += arguments;
	}
	return false;
}


static bool
find_link(const void* fdt, int codecNode, apple_audio_route* route)
{
	uint32_t codecPhandle = fdt_get_phandle(fdt, codecNode);
	if (codecPhandle == 0 || codecPhandle == (uint32_t)-1)
		return false;

	int sound = fdt_node_offset_by_compatible(fdt, -1, "apple,macaudio");
	if (sound < 0)
		return false;
	route->sound_node = sound;
	copy_string(fdt, sound, "model", route->model, sizeof(route->model));

	bool found = false;
	int link;
	fdt_for_each_subnode(link, fdt, sound) {
		int cpu = fdt_subnode_offset(fdt, link, "cpu");
		int codec = fdt_subnode_offset(fdt, link, "codec");
		if (cpu < 0 || codec < 0)
			continue;
		route->link_count++;

		// The jack's link has this one codec, and one port of the I2S
		// controller. (A link of amplifiers lists several of each.)
		int target;
		const fdt32_t* arguments;
		int argumentCount;
		if (found || !reference_at(fdt, codec, "sound-dai",
				"#sound-dai-cells", 0, &target, &arguments, &argumentCount)
			|| target != codecNode
			|| reference_at(fdt, codec, "sound-dai", "#sound-dai-cells", 1,
				&target, &arguments, &argumentCount)) {
			continue;
		}
		if (!reference_at(fdt, cpu, "sound-dai", "#sound-dai-cells", 0,
				&target, &arguments, &argumentCount)
			|| argumentCount != 1) {
			continue;
		}
		int mca = target;
		uint32_t cluster = cell(arguments, 0);
		if (reference_at(fdt, cpu, "sound-dai", "#sound-dai-cells", 1,
				&target, &arguments, &argumentCount)) {
			continue;
		}
		route->link_node = link;
		route->mca_node = mca;
		route->cluster = cluster;
		copy_string(fdt, link, "link-name", route->link_name,
			sizeof(route->link_name));
		found = true;
	}
	return found;
}


/*!	Whether a link other than the jack's names the jack's I2S cluster: the
	speakers' amplifiers would then get what the jack is sent.
*/
static bool
cluster_shared(const void* fdt, const apple_audio_route* route)
{
	int link;
	fdt_for_each_subnode(link, fdt, route->sound_node) {
		if (link == route->link_node)
			continue;
		int cpu = fdt_subnode_offset(fdt, link, "cpu");
		if (cpu < 0)
			continue;
		for (int i = 0; i < 16; i++) {
			int target;
			const fdt32_t* arguments;
			int argumentCount;
			if (!reference_at(fdt, cpu, "sound-dai", "#sound-dai-cells", i,
					&target, &arguments, &argumentCount)) {
				break;
			}
			if (target == route->mca_node && argumentCount >= 1
				&& cell(arguments, 0) == route->cluster) {
				return true;
			}
		}
	}
	return false;
}


const char*
apple_audio_find_route(const void* fdt, int codecNode,
	apple_audio_route* route)
{
	memset(route, 0, sizeof(*route));
	route->sound_node = route->link_node = route->mca_node = -1;
	route->admac_node = route->dart_node = route->nco_node = -1;
	route->codec_node = codecNode;

	if (fdt == NULL || codecNode < 0)
		return "no device tree";
	if (fdt_node_check_compatible(fdt, codecNode, "cirrus,cs42l83") != 0)
		return "the codec is not a CS42L83";
	route->tip_sense_inverted
		= cell_property(fdt, codecNode, "cirrus,ts-inv", 0) != 0;

	if (!find_link(fdt, codecNode, route))
		return "no link of the sound node has this codec alone";
	if (cluster_shared(fdt, route)) {
		// never a way to the speakers' amplifiers
		return "the jack's I2S cluster is also another link's (the "
			"speakers'?)";
	}

	// the I2S controller: two register blocks, a cluster every 16 KiB
	uint64_t size;
	if (fdt_node_check_compatible(fdt, route->mca_node, "apple,mca") != 0)
		return "the link's interface is not an MCA";
	if (!reg_size(fdt, route->mca_node, 0, &size)
		|| !reg_size(fdt, route->mca_node, 1, &size)) {
		return "the MCA lacks its two register blocks";
	}
	reg_size(fdt, route->mca_node, 0, &size);
	route->cluster_count = size / MCA_CLUSTER_STRIDE;
	if (route->cluster >= route->cluster_count)
		return "the link names a cluster the MCA does not have";

	// the cluster's clock: an output of the NCO
	int target;
	const fdt32_t* arguments;
	int argumentCount;
	if (!reference_at(fdt, route->mca_node, "clocks", "#clock-cells",
			route->cluster, &target, &arguments, &argumentCount)
		|| argumentCount != 1
		|| fdt_node_check_compatible(fdt, target, "apple,nco") != 0) {
		return "the cluster's clock is not an NCO channel";
	}
	route->nco_node = target;
	route->nco_channel = cell(arguments, 0);
	if (!reg_size(fdt, target, 0, &size))
		return "the NCO has no registers";
	route->nco_channel_count = size / NCO_CHANNEL_STRIDE;
	if (route->nco_channel >= route->nco_channel_count)
		return "the cluster's clock is a channel the NCO does not have";
	if (!reference_at(fdt, route->nco_node, "clocks", "#clock-cells", 0,
			&target, &arguments, &argumentCount)) {
		return "the NCO has no input clock";
	}
	route->nco_parent_rate = cell_property(fdt, target, "clock-frequency", 0);
	if (route->nco_parent_rate == 0)
		return "the NCO's input clock has no fixed rate";

	// the DMA channels of the cluster's first transmitter and receiver
	char name[16];
	snprintf(name, sizeof(name), "tx%ua", (unsigned)route->cluster);
	int index = string_index(fdt, route->mca_node, "dma-names", name);
	if (index < 0 || !reference_at(fdt, route->mca_node, "dmas",
			"#dma-cells", index, &target, &arguments, &argumentCount)
		|| argumentCount != 1
		|| fdt_node_check_compatible(fdt, target, "apple,admac") != 0) {
		return "the cluster's transmitter has no ADMAC channel";
	}
	route->admac_node = target;
	route->tx_channel = cell(arguments, 0);
	route->admac_channels = cell_property(fdt, target, "dma-channels", 0);
	// transmitters have the even channel numbers, receivers the odd ones
	if (route->tx_channel >= route->admac_channels
		|| route->tx_channel % 2 != 0) {
		return "the transmitter's DMA channel is not a transmit channel";
	}

	snprintf(name, sizeof(name), "rx%ua", (unsigned)route->cluster);
	index = string_index(fdt, route->mca_node, "dma-names", name);
	if (index >= 0 && reference_at(fdt, route->mca_node, "dmas",
			"#dma-cells", index, &target, &arguments, &argumentCount)
		&& argumentCount == 1 && target == route->admac_node
		&& cell(arguments, 0) < route->admac_channels
		&& cell(arguments, 0) % 2 == 1) {
		route->rx_channel = cell(arguments, 0);
		route->has_rx_channel = true;
	}

	// The DMA controller has four interrupt outputs, of which a machine
	// wires one: the first entry that names an interrupt controller.
	bool interrupt = false;
	for (int i = 0; i < 4 && !interrupt; i++) {
		if (!reference_at(fdt, route->admac_node, "interrupts-extended",
				"#interrupt-cells", i, &target, &arguments, &argumentCount)) {
			continue;
		}
		// <type number flags>; type 0 is an ordinary interrupt
		if (argumentCount < 3 || cell(arguments, 0) != 0)
			return "the ADMAC's interrupt is of an unknown kind";
		route->admac_interrupt_index = i;
		route->admac_interrupt = cell(arguments, 1);
		interrupt = true;
	}
	if (!interrupt)
		return "the ADMAC has no interrupt";

	if (reference_at(fdt, route->admac_node, "iommus", "#iommu-cells", 0,
			&target, &arguments, &argumentCount)) {
		if (argumentCount != 1)
			return "the ADMAC's IOMMU is of an unknown kind";
		route->dart_node = target;
		route->dart_stream = cell(arguments, 0);
	}
	return NULL;
}


// #pragma mark - NCO


//!	The shift register's state after \a steps steps, counted downwards.
static uint32_t
nco_lfsr(uint32_t steps)
{
	uint32_t state = NCO_LFSR_MASK;
	for (uint32_t i = NCO_LFSR_MASK; i > 0; i--) {
		if ((state & 1) != 0)
			state = (state >> 1) ^ (NCO_LFSR_POLYNOMIAL >> 1);
		else
			state >>= 1;
		if (i == steps)
			return state;
	}
	return 0;
}


static bool
nco_lfsr_steps(uint32_t wanted, uint32_t* _steps)
{
	uint32_t state = NCO_LFSR_MASK;
	for (uint32_t i = NCO_LFSR_MASK; i > 0; i--) {
		if ((state & 1) != 0)
			state = (state >> 1) ^ (NCO_LFSR_POLYNOMIAL >> 1);
		else
			state >>= 1;
		if (state == wanted) {
			*_steps = i;
			return true;
		}
	}
	return false;
}


bool
apple_nco_compute(uint32_t parentRate, uint32_t rate,
	apple_nco_setting* setting)
{
	if (rate == 0 || parentRate == 0 || parentRate > 0x7fffffff)
		return false;

	// The output is twice the input divided by "divider" quarters... in
	// OpenBSD's words: div = 2 * parent / rate, of which the upper bits
	// (less 2) go through the shift register and the lower two stay.
	uint64_t doubled = (uint64_t)parentRate * 2;
	uint64_t divider = doubled / rate;
	if (divider < 8 || (divider >> 2) - 2 > NCO_LFSR_MASK)
		return false;
	uint32_t coarse = (uint32_t)(divider >> 2) - 2;
	if (coarse == 0)
		return false;
			// the shift register has no state for "no steps"

	uint64_t increment1 = doubled - divider * rate;
		// below the rate: the remainder of the division
	setting->increment1 = (uint32_t)increment1;
	setting->increment2 = (uint32_t)(increment1 - rate);
	setting->divider = (nco_lfsr(coarse) << 2) | (uint32_t)(divider & 3);
	return true;
}


uint32_t
apple_nco_rate(uint32_t parentRate, const apple_nco_setting* setting)
{
	uint32_t steps;
	if (!nco_lfsr_steps((setting->divider >> 2) & NCO_LFSR_MASK, &steps))
		return 0;
	int64_t divider = ((int64_t)(steps + 2) << 2) | (setting->divider & 3);
	int64_t increment1 = (int32_t)setting->increment1;
	int64_t increment2 = (int32_t)setting->increment2;
	if (increment1 < 0 || increment2 > 0
		|| (increment1 == 0 && increment2 == 0)) {
		return 0;
	}
	int64_t denominator = divider * (increment1 - increment2) + increment1;
	if (denominator == 0)
		return 0;
	return (uint32_t)((int64_t)parentRate * 2 * (increment1 - increment2)
		/ denominator);
}


// #pragma mark - CS42L83


uint32_t
cs42l83_device_id(uint8_t idAB, uint8_t idCD, uint8_t idE)
{
	return ((uint32_t)idAB << 12) | ((uint32_t)idCD << 4) | (idE >> 4);
}


uint8_t
cs42l83_mixer_volume(int32_t dB, bool mute)
{
	if (mute)
		return 0x3f;
	if (dB > 0)
		dB = 0;
	if (dB < -62)
		dB = -62;
	return (uint8_t)-dB;
}


void
cs42l83_adc_gain(int32_t dB, int8_t* _volume, bool* _boost)
{
	if (dB > 32)
		dB = 32;
	if (dB < -12)
		dB = -12;
	// the boost only where the volume alone cannot reach
	*_boost = dB > 12;
	*_volume = (int8_t)(*_boost ? dB - 20 : dB);
}


int
cs42l83_plug_state(uint8_t plugStatus)
{
	// bits 2 and 3: "tip plugged" and "tip unplugged", debounced; both set
	// is plugged in, neither is unplugged (the CS42L42's data sheet)
	switch ((plugStatus >> 2) & 3) {
		case 3:
			return 1;
		case 0:
			return 0;
		default:
			return -1;
	}
}


const cs42l83_pll*
cs42l83_pll_for(uint32_t sclk)
{
	// the data sheet's table of PLL settings for common bit clocks: the
	// ones of frames of 64 bits at 44.1 and 48 kHz
	static const cs42l83_pll kSettings[] = {
		{ 2822400, 0, 0x40, 0x000000, 3, 0x10, 128, 11289600 },
		{ 3072000, 0, 0x3e, 0x800000, 3, 0x10, 125, 12000000 },
	};
	for (size_t i = 0; i < sizeof(kSettings) / sizeof(kSettings[0]); i++) {
		if (kSettings[i].sclk == sclk)
			return &kSettings[i];
	}
	return NULL;
}
