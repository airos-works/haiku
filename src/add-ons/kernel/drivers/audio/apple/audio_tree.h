/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_AUDIO_TREE_H
#define APPLE_AUDIO_TREE_H


/*!	What of the audio driver needs neither the kernel nor the hardware: the
	way through the device tree from the headphone codec to everything that
	carries its samples, and the arithmetic of the clock that paces them.
	Apart, so that it can be tried on a build machine (test/).
*/


#include <stddef.h>
#include <stdint.h>


struct apple_audio_route {
	// the "sound" node and its link whose codec is ours
	int			sound_node;
	int			link_node;
	char		model[48];
	char		link_name[48];
	uint32_t	link_count;
		// links of the sound node (the others are amplifiers: not ours)

	// the codec
	int			codec_node;
	bool		tip_sense_inverted;
		// "cirrus,ts-inv"

	// the I2S controller (MCA) and which of its clusters the link names
	int			mca_node;
	uint32_t	cluster;
	uint32_t	cluster_count;

	// the DMA controller (ADMAC): the channels of the cluster's first
	// transmitter and receiver, and the one interrupt that is wired
	int			admac_node;
	uint32_t	admac_channels;
	uint32_t	tx_channel;
	uint32_t	rx_channel;
	bool		has_rx_channel;
	uint32_t	admac_interrupt_index;
		// which of the controller's four interrupt outputs
	uint32_t	admac_interrupt;
		// its input of the interrupt controller

	// the IOMMU in front of the DMA controller, if any
	int			dart_node;
	uint32_t	dart_stream;

	// the clock of the cluster: a channel of the NCO, and what feeds that
	int			nco_node;
	uint32_t	nco_channel;
	uint32_t	nco_channel_count;
	uint32_t	nco_parent_rate;
};


/*!	Fills in \a route for the codec at \a codecNode of the device tree
	\a fdt. Returns NULL, or what is missing or not as expected: the driver
	then leaves everything alone.

	The route is the headphone jack's and nothing else's: a link whose codec
	is this one codec alone, and an I2S cluster that no other link of the
	sound node names. The other links are the speakers' amplifiers, which
	must never be driven without the protection a speaker model gives
	(docs/apple-silicon/LAB.md): a tree in which the jack's cluster also
	feeds them, or in which the jack's link names an amplifier, is refused.
*/
const char* apple_audio_find_route(const void* fdt, int codecNode,
	apple_audio_route* route);


/*!	A channel of the NCO ("numerically controlled oscillator") divides its
	input by a fraction: a divider, and two increments that say how often
	the divider is one longer.
*/
struct apple_nco_setting {
	uint32_t	divider;
		// register value: bits 2 to 12 are the state of a shift register
		// after as many steps as the integer part says, bits 0 and 1 the
		// quarters
	uint32_t	increment1;
	uint32_t	increment2;
		// negative, as a 32 bit two's complement
};

bool apple_nco_compute(uint32_t parentRate, uint32_t rate,
	apple_nco_setting* setting);
//!	The rate a setting gives, or 0 for one that is none (for the log, and
//!	to check apple_nco_compute() with).
uint32_t apple_nco_rate(uint32_t parentRate,
	const apple_nco_setting* setting);


/*!	The headphone codec (Cirrus Logic CS42L83, the CS42L42's register
	map): what of it is arithmetic. Values from the CS42L42 data sheet.
*/

//!	The chip's identity from its three ID registers (0x42a83 expected).
uint32_t cs42l83_device_id(uint8_t idAB, uint8_t idCD, uint8_t idE);

/*!	The headphone mixer's attenuation register for \a dB (0 to -62; the
	register counts dB of attenuation, 0x3f is muted): clamped, or muted.
*/
uint8_t cs42l83_mixer_volume(int32_t dB, bool mute);

/*!	The microphone's gain \a dB (-12 to +32) as the ADC's volume register
	(dB, signed, -97 to +12) and its digital boost of +20 dB.
*/
void cs42l83_adc_gain(int32_t dB, int8_t* _volume, bool* _boost);

/*!	The tip sense state of the plug status register: 1 plugged in, 0
	nothing plugged in, -1 on its way (debouncing).
*/
int cs42l83_plug_state(uint8_t plugStatus);

//!	How the codec makes its internal clock from the bit clock (its PLL).
struct cs42l83_pll {
	uint32_t	sclk;
	uint8_t		sclk_prediv;
	uint8_t		divider_int;
	uint32_t	divider_frac;
		// 24 bits
	uint8_t		mode;
	uint8_t		divout;
	uint8_t		cal_ratio;
	uint32_t	internal_mclk;
		// 12 or 12.288 MHz
};

//!	The PLL's setting for a bit clock of \a sclk Hz, or NULL.
const cs42l83_pll* cs42l83_pll_for(uint32_t sclk);


#endif	// APPLE_AUDIO_TREE_H
