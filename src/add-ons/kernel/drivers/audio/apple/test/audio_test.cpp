/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Host test of the audio driver's hardware independent part
	(audio_tree.cpp): the way from the headphone codec through the device
	tree, and the NCO's arithmetic.

	audio_test nco
	audio_test codec
	audio_test tree <device tree blob> [<expectations>]
		expectations: "cluster=2,tx=8,rx=9,irq=1:626,stream=2,nco=2,
		parent=900000000,links=2,inverted=1"; without them every
		"cirrus,cs42l83" node has to have a route
	audio_test broken <device tree blob> <codec node name>
		the codec must have no route
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include <libfdt.h>
}

#include "audio_tree.h"


static int sFailures;


static void
check_rate(uint32_t parent, uint32_t rate)
{
	apple_nco_setting setting;
	if (!apple_nco_compute(parent, rate, &setting)) {
		printf("FAILED: no setting for %u from %u\n", rate, parent);
		sFailures++;
		return;
	}
	uint32_t back = apple_nco_rate(parent, &setting);
	if (back != rate) {
		printf("FAILED: %u from %u: divider %#x, increments %u and %d give "
			"%u\n", rate, parent, setting.divider, setting.increment1,
			(int32_t)setting.increment2, back);
		sFailures++;
	}
}


static int
test_nco()
{
	// the rates the driver asks for and what Linux and OpenBSD set on
	// these machines (bit clocks of 44.1 to 192 kHz, 64 and 256 bits)
	static const uint32_t kRates[] = { 3072000, 2822400, 6144000, 12288000,
		11289600, 6000000, 1536000, 24576000 };
	for (size_t i = 0; i < sizeof(kRates) / sizeof(kRates[0]); i++)
		check_rate(900000000, kRates[i]);

	// 48 kHz frames of 64 bits from 900 MHz, by hand: 1800 MHz / 3.072 MHz
	// is 585 and 2880000 / 3072000; 585 is 146 fours and 1
	apple_nco_setting setting;
	apple_nco_compute(900000000, 3072000, &setting);
	if (setting.increment1 != 2880000
		|| (int32_t)setting.increment2 != -192000
		|| (setting.divider & 3) != 1) {
		printf("FAILED: 3.072 MHz: divider %#x, increments %u and %d\n",
			setting.divider, setting.increment1, (int32_t)setting.increment2);
		sFailures++;
	}

	// what cannot be had
	if (apple_nco_compute(900000000, 0, &setting)
		|| apple_nco_compute(0, 48000, &setting)
		|| apple_nco_compute(900000000, 1000, &setting)
		|| apple_nco_compute(900000000, 900000000, &setting)) {
		printf("FAILED: an impossible rate got a setting\n");
		sFailures++;
	}
	return sFailures;
}


static void
check(bool condition, const char* what)
{
	if (!condition) {
		printf("FAILED: %s\n", what);
		sFailures++;
	}
}


static int
test_codec()
{
	// the chip's ID registers: 0x42, 0xa8, 0x3x
	check(cs42l83_device_id(0x42, 0xa8, 0x30) == 0x42a83, "device id");
	check(cs42l83_device_id(0x42, 0xa8, 0x3f) == 0x42a83,
		"device id, low nibble of the third register");
	check(cs42l83_device_id(0x42, 0xa4, 0x20) == 0x42a42, "CS42L42's id");

	// the mixer counts attenuation in dB, 0x3f is muted
	check(cs42l83_mixer_volume(0, false) == 0, "0 dB");
	check(cs42l83_mixer_volume(-20, false) == 20, "-20 dB");
	check(cs42l83_mixer_volume(-62, false) == 62, "-62 dB");
	check(cs42l83_mixer_volume(-100, false) == 62, "below -62 dB");
	check(cs42l83_mixer_volume(6, false) == 0, "above 0 dB");
	check(cs42l83_mixer_volume(-20, true) == 0x3f, "muted");

	// the microphone: the ADC's volume up to +12 dB, the boost above
	int8_t volume;
	bool boost;
	cs42l83_adc_gain(0, &volume, &boost);
	check(volume == 0 && !boost, "microphone 0 dB");
	cs42l83_adc_gain(12, &volume, &boost);
	check(volume == 12 && !boost, "microphone +12 dB");
	cs42l83_adc_gain(13, &volume, &boost);
	check(volume == -7 && boost, "microphone +13 dB");
	cs42l83_adc_gain(32, &volume, &boost);
	check(volume == 12 && boost, "microphone +32 dB");
	cs42l83_adc_gain(40, &volume, &boost);
	check(volume == 12 && boost, "microphone above +32 dB");
	cs42l83_adc_gain(-30, &volume, &boost);
	check(volume == -12 && !boost, "microphone below -12 dB");

	// the plug status register's tip bits (2 and 3)
	check(cs42l83_plug_state(0x0c) == 1, "plugged");
	check(cs42l83_plug_state(0x0f) == 1, "plugged, ring bits set");
	check(cs42l83_plug_state(0x00) == 0, "unplugged");
	check(cs42l83_plug_state(0x03) == 0, "unplugged, ring bits set");
	check(cs42l83_plug_state(0x04) == -1, "on its way");
	check(cs42l83_plug_state(0x08) == -1, "on its way, the other");

	// the PLL for the bit clock the I2S controller gives: 64 x 48 kHz
	const cs42l83_pll* pll = cs42l83_pll_for(3072000);
	check(pll != NULL, "a PLL setting for 3.072 MHz");
	if (pll != NULL) {
		// 3.072 MHz x (62 + 0.5) = 192 MHz, divided by 16: 12 MHz
		double vco = 3072000.0 * (pll->divider_int
			+ pll->divider_frac / 16777216.0);
		check(vco == 192000000.0, "3.072 MHz: 192 MHz from the PLL");
		check(vco / pll->divout == pll->internal_mclk,
			"3.072 MHz: the internal clock");
		check(pll->internal_mclk % 48000 == 0,
			"3.072 MHz: the internal clock is a multiple of 48 kHz");
		check(pll->cal_ratio == 125, "3.072 MHz: calibration ratio");
	}
	pll = cs42l83_pll_for(2822400);
	check(pll != NULL && 2822400.0 * pll->divider_int / pll->divout
		== pll->internal_mclk, "2.8224 MHz");
	check(cs42l83_pll_for(3000000) == NULL, "no setting for 3 MHz");
	return sFailures;
}


static void*
load(const char* path)
{
	FILE* file = fopen(path, "rb");
	if (file == NULL) {
		printf("FAILED: cannot open %s\n", path);
		exit(2);
	}
	fseek(file, 0, SEEK_END);
	long size = ftell(file);
	fseek(file, 0, SEEK_SET);
	void* blob = malloc(size);
	if (fread(blob, 1, size, file) != (size_t)size
		|| fdt_check_header(blob) != 0) {
		printf("FAILED: %s is no device tree\n", path);
		exit(2);
	}
	fclose(file);
	return blob;
}


static void
expect(const char* expectations, const char* key, long value)
{
	const char* found = strstr(expectations, key);
	if (found == NULL)
		return;
	found += strlen(key);
	if (strtol(found, NULL, 0) != value) {
		printf("FAILED: %s%ld, expected %.*s\n", key, value,
			(int)strcspn(found, ","), found);
		sFailures++;
	}
}


static int
test_tree(const char* path, const char* expectations)
{
	void* fdt = load(path);
	int routes = 0;
	int node = -1;
	while ((node = fdt_node_offset_by_compatible(fdt, node,
			"cirrus,cs42l83")) >= 0) {
		apple_audio_route route;
		const char* problem = apple_audio_find_route(fdt, node, &route);
		const char* name = fdt_get_name(fdt, node, NULL);
		if (problem != NULL) {
			if (expectations != NULL && routes > 0) {
				// a codec no link names is no error in a test tree
				continue;
			}
			printf("FAILED: %s: %s: %s\n", path, name, problem);
			sFailures++;
			continue;
		}
		routes++;
		printf("%s: %s: \"%s\", link \"%s\" (1 of %u), %s cluster %u of %u, "
			"%s channels %u and %u%s of %u, interrupt output %u (AIC %u), "
			"%s stream %u, %s channel %u of %u from %u Hz, tip sense %s\n",
			path, name, route.model, route.link_name, route.link_count,
			fdt_get_name(fdt, route.mca_node, NULL), route.cluster,
			route.cluster_count, fdt_get_name(fdt, route.admac_node, NULL),
			route.tx_channel, route.rx_channel,
			route.has_rx_channel ? "" : " (none)", route.admac_channels,
			route.admac_interrupt_index, route.admac_interrupt,
			route.dart_node >= 0 ? fdt_get_name(fdt, route.dart_node, NULL)
				: "no IOMMU", route.dart_stream,
			fdt_get_name(fdt, route.nco_node, NULL), route.nco_channel,
			route.nco_channel_count, route.nco_parent_rate,
			route.tip_sense_inverted ? "inverted" : "plain");
		if (expectations != NULL) {
			expect(expectations, "cluster=", route.cluster);
			expect(expectations, "tx=", route.tx_channel);
			expect(expectations, "rx=", route.rx_channel);
			expect(expectations, "irq=", route.admac_interrupt_index);
			expect(expectations, "aic=", route.admac_interrupt);
			expect(expectations, "stream=", route.dart_stream);
			expect(expectations, "nco=", route.nco_channel);
			expect(expectations, "parent=", route.nco_parent_rate);
			expect(expectations, "links=", route.link_count);
			expect(expectations, "inverted=", route.tip_sense_inverted);
		}
		apple_nco_setting setting;
		if (!apple_nco_compute(route.nco_parent_rate, 3072000, &setting)
			|| apple_nco_rate(route.nco_parent_rate, &setting) != 3072000) {
			printf("FAILED: %s: no 3.072 MHz from %u Hz\n", path,
				route.nco_parent_rate);
			sFailures++;
		}
	}
	if (routes == 0) {
		printf("FAILED: %s: no codec with a route\n", path);
		sFailures++;
	}
	free(fdt);
	return sFailures;
}


static int
test_broken(const char* path, const char* codec)
{
	void* fdt = load(path);
	int node = -1;
	bool seen = false;
	while ((node = fdt_node_offset_by_compatible(fdt, node,
			"cirrus,cs42l83")) >= 0) {
		if (strcmp(fdt_get_name(fdt, node, NULL), codec) != 0)
			continue;
		seen = true;
		apple_audio_route route;
		const char* problem = apple_audio_find_route(fdt, node, &route);
		if (problem == NULL) {
			printf("FAILED: %s: %s has a route\n", path, codec);
			sFailures++;
		} else
			printf("%s: %s: refused: %s\n", path, codec, problem);
	}
	if (!seen) {
		// the codec's node itself was what the test took away
		printf("%s: no %s\n", path, codec);
	}
	free(fdt);
	return sFailures;
}


/*!	A tree of a Mac the driver is not for (another headphone codec, or
	none): no route may come out of it.
*/
static int
test_none(const char* path)
{
	void* fdt = load(path);
	int node = -1;
	int codecs = 0;
	while ((node = fdt_node_offset_by_compatible(fdt, node,
			"cirrus,cs42l83")) >= 0) {
		codecs++;
		apple_audio_route route;
		const char* problem = apple_audio_find_route(fdt, node, &route);
		if (problem == NULL) {
			printf("FAILED: %s: %s has a route\n", path,
				fdt_get_name(fdt, node, NULL));
			sFailures++;
		}
	}
	// what the tree has instead, for the log
	const char* other = "none";
	static const char* const kOthers[] = { "cirrus,cs42l84", "cirrus,cs42l42" };
	for (const char* compatible : kOthers) {
		if (fdt_node_offset_by_compatible(fdt, -1, compatible) >= 0)
			other = compatible;
	}
	if (sFailures == 0) {
		printf("%s: declined (%d CS42L83 with a route; headphone codec: %s)\n",
			path, 0, codecs > 0 ? "cirrus,cs42l83" : other);
	}
	free(fdt);
	return sFailures;
}


int
main(int argc, char** argv)
{
	if (argc == 2 && strcmp(argv[1], "nco") == 0)
		return test_nco() != 0;
	if (argc == 2 && strcmp(argv[1], "codec") == 0)
		return test_codec() != 0;
	if (argc >= 3 && strcmp(argv[1], "tree") == 0)
		return test_tree(argv[2], argc > 3 ? argv[3] : NULL) != 0;
	if (argc == 4 && strcmp(argv[1], "broken") == 0)
		return test_broken(argv[2], argv[3]) != 0;
	if (argc == 3 && strcmp(argv[1], "none") == 0)
		return test_none(argv[2]) != 0;
	fprintf(stderr, "usage: audio_test nco | codec | tree <dtb> [<expectations>] | "
		"broken <dtb> <codec> | none <dtb>\n");
	return 2;
}
