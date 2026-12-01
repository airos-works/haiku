/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The headphone codec of Apple Silicon Macs: a Cirrus Logic CS42L83 (the
	CS42L42's register map) on an I2C bus of the SoC, at 0x48 on the M1
	iMac. It takes the I2S frames of the MCA cluster (mca.cpp) as a clock
	follower and drives the headphone jack; its ADC takes a headset's
	microphone. It also senses the jack's tip and raises a pin of the SoC
	for it.

	Registers are 16 bits wide: a page (the high byte), selected by writing
	it to register 0 of any page, and the register in it. Values and
	sequences after the CS42L42's data sheet, which the CS42L83 shares, and
	m1n1's proxyclient/experiments/audio_capture.py (MIT), which records
	from this codec on M1 machines. Linux' driver (GPL: read, not copied)
	showed what the hardware needs beyond the data sheet's register
	descriptions: the PLL is started only while the headphone amplifier or
	the ADC is powered, the codec moves from its own oscillator to the bit
	clock only once that runs and back before it stops, and the detection
	mode stays 0 while both the amplifier and the ADC are off.

	The frame (Linux' "I2S, clock follower, inverted bit clock and frame
	sync" for this codec on these machines): 64 bit clocks, the left
	sample in the first half, which the I2S controller marks with its frame
	sync high; slots of 32 bits, data one bit clock after the edge.
*/


#include "apple_audio.h"

#include <string.h>

#include <util/AutoLock.h>

#include "apple_soc.h"

extern "C" {
#include <libfdt.h>
}


extern void* gFDT;


// page 0x10: global
#define CS_PAGE_SELECT				0x00
#define CS_DEVID_AB					0x1001
#define CS_DEVID_CD					0x1002
#define CS_DEVID_E					0x1003
#define CS_REVID					0x1005
#define CS_MCLK_CTL					0x1009
#define  CS_MCLK_CTL_INTERNAL_FS	(1 << 1)	// internal clock 12.288 MHz
#define CS_SFTRAMP_RATE				0x100a

// page 0x11: power and headset detection
#define CS_PWR_CTL1					0x1101
#define  CS_PWR1_ASP_DAO_PDN		(1 << 7)	// serial port out (capture)
#define  CS_PWR1_ASP_DAI_PDN		(1 << 6)	// serial port in (playback)
#define  CS_PWR1_MIXER_PDN			(1 << 5)
#define  CS_PWR1_EQ_PDN				(1 << 4)
#define  CS_PWR1_HP_PDN				(1 << 3)	// DAC and amplifier
#define  CS_PWR1_ADC_PDN			(1 << 2)
#define  CS_PWR1_PDN_ALL			(1 << 0)
#define CS_OSC_SWITCH				0x1107
#define  CS_OSC_SWITCH_SCLK_PRESENT	(1 << 0)
#define CS_TSENSE_CTL				0x1113
#define  CS_TSENSE_INVERT			(1 << 7)
#define CS_HS_SWITCH_CTL			0x1121
#define  CS_HS_SWITCH_CTIA			0xa6
	// type 1: microphone on the sleeve, ground on the second ring
#define  CS_HS_SWITCH_OMTP			0x59
	// type 2: the other way round
#define CS_HS_CLAMP_DISABLE			0x1129

// page 0x12: clocks and the serial port's frame
#define CS_MCLK_SRC_SEL				0x1201
#define  CS_MCLK_SRC_PLL			(1 << 0)
#define CS_FSYNC_PW_LOWER			0x1203
#define CS_FSYNC_PW_UPPER			0x1204
#define CS_FSYNC_P_LOWER			0x1205
#define CS_FSYNC_P_UPPER			0x1206
#define CS_ASP_CLK_CFG				0x1207
#define  CS_ASP_SCLK_ENABLE			(1 << 5)
#define  CS_ASP_CLOCK_PROVIDER		(1 << 4)
#define  CS_ASP_SCPOL_MASK			(3 << 2)
#define  CS_ASP_LCPOL_MASK			(3 << 0)
#define  CS_ASP_LCPOL_INVERTED		(3 << 0)
#define CS_ASP_FRM_CFG				0x1208
#define  CS_ASP_FRAME_START_RISING	(1 << 4)
#define  CS_ASP_FRAME_5050			(1 << 3)
#define  CS_ASP_FRAME_DELAY_MASK	(7 << 0)
#define  CS_ASP_FRAME_DELAY_1		(2 << 0)	// one bit clock
#define CS_FS_RATE_EN				0x1209
#define  CS_FS_RATE_96K_IN_OUT		0x3
#define CS_IN_ASRC_CLK				0x120a
#define CS_OUT_ASRC_CLK				0x120b
#define CS_PLL_DIV_CFG1				0x120c

// page 0x13: interrupts (status registers clear when read)
#define CS_PLL_LOCK_STATUS			0x130e
#define CS_TSRS_PLUG_STATUS			0x130f
#define CS_TSRS_PLUG_INT_MASK		0x1320
#define  CS_TS_PLUG					(1 << 2)
#define  CS_TS_UNPLUG				(1 << 3)

// page 0x15: PLL
#define CS_PLL_CTL1					0x1501
#define  CS_PLL_START				(1 << 0)
#define CS_PLL_DIV_FRAC0			0x1502
#define CS_PLL_DIV_FRAC1			0x1503
#define CS_PLL_DIV_FRAC2			0x1504
#define CS_PLL_DIV_INT				0x1505
#define CS_PLL_CTL3					0x1508
#define CS_PLL_CAL_RATIO			0x150a
#define CS_PLL_CTL4					0x151b

// page 0x1b: headset interface
#define CS_HSBIAS_SC_AUTOCTL		0x1b70
#define CS_TIPSENSE_CTL				0x1b73
#define  CS_TIPSENSE_ENABLE			(3 << 6)
#define  CS_TIPSENSE_INVERT			(1 << 5)
#define  CS_TIPSENSE_DEBOUNCE		(2 << 0)
#define CS_MISC_DET_CTL				0x1b74
#define  CS_MISC_DET_IDLE			0x03
	// detection mode 0, headset bias grounded, microphone level detect off
#define  CS_MISC_DET_MICROPHONE		0x1f
	// the headset bias at its voltage (m1n1's recording)
#define CS_MIC_DET_CTL1				0x1b75
#define  CS_MIC_DET_LATCH_TO_VP		(1 << 7)
#define  CS_MIC_DET_EVENT_STAT_SEL	(1 << 6)
#define CS_DET_INT1_MASK			0x1b79
#define CS_DET_INT2_MASK			0x1b7a

// page 0x1c: headset bias
#define CS_HS_BIAS_CTL				0x1c03
#define  CS_HS_BIAS_ON				0xc0

// page 0x1d: ADC
#define CS_ADC_CTL					0x1d01
#define  CS_ADC_DIGITAL_BOOST		(1 << 0)
#define CS_ADC_VOLUME				0x1d03

// page 0x20: headphone amplifier
#define CS_HP_CTL					0x2001
#define  CS_HP_MUTE_B				(1 << 3)
#define  CS_HP_MUTE_A				(1 << 2)

// page 0x23: mixer
#define CS_MIXER_CHA_VOL			0x2301
#define CS_MIXER_ADC_VOL			0x2302
#define CS_MIXER_CHB_VOL			0x2303

// page 0x25: the serial port's channels
#define CS_SP_RX_CH_SEL				0x2501
#define  CS_SP_RX_CHB_SEL_MASK		(3 << 2)
#define  CS_SP_RX_CHB_SECOND		(1 << 2)

// page 0x29: serial port out (capture)
#define CS_ASP_TX_SZ_EN				0x2901
#define  CS_ASP_TX_ENABLE			(1 << 0)
#define CS_ASP_TX_CH_EN				0x2902
#define  CS_ASP_TX_CH1_CH2			0x3
#define CS_ASP_TX_CH_AP_RES			0x2903
#define  CS_ASP_TX_CH2_HIGH_32		0x4f
	// channel 1 in the low half of the frame sync, channel 2 in the high
	// one (the codec's own sense, inverted above), 32 bits each

// page 0x2a: serial port in (playback)
#define CS_ASP_RX_DAI0_EN			0x2a01
#define  CS_ASP_RX0_CH1_CH2			(3 << 2)
#define CS_ASP_RX_DAI0_CH1_AP_RES	0x2a02
#define CS_ASP_RX_DAI0_CH2_AP_RES	0x2a05
#define  CS_ASP_RX_HIGH				(1 << 6)
#define  CS_ASP_RX_RES_32			3

#define CS42L83_ID					0x42a83
#define CS_BOOT_TIME				3000		// µs after the reset
#define CS_CLOCK_SWITCH_TIME		150
#define CS_POWER_UP_TIME			20000		// amplifier, ADC


// #pragma mark - registers


/*!	One register access: the page if it is not the one selected, then the
	register. The bus is held for both.
*/
static status_t
codec_access(audio_device* device, uint16 reg, uint8* value, bool write)
{
	uint8 page = reg >> 8;
	uint8 offset = reg & 0xff;

	status_t status = device->i2c->acquire_bus(device->i2c_cookie);
	if (status != B_OK)
		return status;

	if (!device->codec_page_valid || device->codec_page != page) {
		uint8 select = CS_PAGE_SELECT;
		status = device->i2c->exec_command(device->i2c_cookie,
			I2C_OP_WRITE_STOP, &select, 1, &page, 1);
		device->codec_page_valid = status == B_OK;
		device->codec_page = page;
	}
	if (status == B_OK) {
		status = device->i2c->exec_command(device->i2c_cookie,
			write ? I2C_OP_WRITE_STOP : I2C_OP_READ_STOP, &offset, 1, value,
			1);
	}
	if (status != B_OK)
		device->codec_page_valid = false;
	device->i2c->release_bus(device->i2c_cookie);

	if (status != B_OK) {
		ERROR("codec: %s of register %#x failed: %s\n",
			write ? "write" : "read", reg, strerror(status));
	} else if (write) {
		TRACE("codec: %#06x <- %#04x\n", reg, *value);
	}
	return status;
}


static status_t
codec_read(audio_device* device, uint16 reg, uint8* _value)
{
	return codec_access(device, reg, _value, false);
}


static status_t
codec_write(audio_device* device, uint16 reg, uint8 value)
{
	return codec_access(device, reg, &value, true);
}


static status_t
codec_update(audio_device* device, uint16 reg, uint8 mask, uint8 value)
{
	uint8 current;
	status_t status = codec_read(device, reg, &current);
	if (status != B_OK)
		return status;
	uint8 updated = (current & ~mask) | (value & mask);
	if (updated == current)
		return B_OK;
	return codec_write(device, reg, updated);
}


//!	Writes a list of registers; stops at the first failure.
struct codec_write_entry {
	uint16	reg;
	uint8	value;
};

static status_t
codec_write_list(audio_device* device, const codec_write_entry* entries,
	size_t count)
{
	for (size_t i = 0; i < count; i++) {
		status_t status = codec_write(device, entries[i].reg,
			entries[i].value);
		if (status != B_OK)
			return status;
	}
	return B_OK;
}


// #pragma mark - reset, identity, jack


/*!	The codec's reset line ("reset-gpios"). The binding's active level is
	the one at which the codec runs: low holds it in reset (m1n1 writes 0,
	then 1, to take it out of reset).
*/
static status_t
codec_reset(audio_device* device)
{
	int length;
	const void* spec = fdt_getprop(gFDT, device->route.codec_node,
		"reset-gpios", &length);
	if (spec == NULL || length != 12) {
		INFO("codec: no reset line in the device tree: not reset\n");
		return B_OK;
	}
	status_t status = apple_gpio_output(spec, false);
	if (status != B_OK) {
		ERROR("codec: its reset line cannot be driven: %s\n",
			strerror(status));
		return status;
	}
	snooze(1000);
	status = apple_gpio_output(spec, true);
	if (status != B_OK)
		return status;
	snooze(CS_BOOT_TIME);
	device->codec_page_valid = false;
	return B_OK;
}


status_t
codec_init(audio_device* device)
{
	status_t status = codec_reset(device);
	if (status != B_OK)
		return status;

	uint8 ab = 0, cd = 0, e = 0, revision = 0;
	status = codec_read(device, CS_DEVID_AB, &ab);
	if (status == B_OK)
		status = codec_read(device, CS_DEVID_CD, &cd);
	if (status == B_OK)
		status = codec_read(device, CS_DEVID_E, &e);
	if (status == B_OK)
		status = codec_read(device, CS_REVID, &revision);
	if (status != B_OK) {
		ERROR("codec: does not answer: %s\n", strerror(status));
		return status;
	}
	uint32 id = cs42l83_device_id(ab, cd, e);
	if (id != CS42L83_ID) {
		ERROR("codec: the chip is %#" B_PRIx32 ", not a CS42L83: left "
			"alone\n", id);
		return B_DEVICE_NOT_FOUND;
	}
	device->codec_revision = revision;

	// Everything off but the chip itself; the headphones muted; quick
	// soft ramps (the default ramp is heard as a fade-in at each start).
	status = codec_update(device, CS_PWR_CTL1,
		CS_PWR1_ASP_DAO_PDN | CS_PWR1_ASP_DAI_PDN | CS_PWR1_MIXER_PDN
			| CS_PWR1_EQ_PDN | CS_PWR1_HP_PDN | CS_PWR1_ADC_PDN
			| CS_PWR1_PDN_ALL,
		CS_PWR1_ASP_DAO_PDN | CS_PWR1_ASP_DAI_PDN | CS_PWR1_MIXER_PDN
			| CS_PWR1_EQ_PDN | CS_PWR1_HP_PDN | CS_PWR1_ADC_PDN);
	if (status != B_OK)
		return status;
	const codec_write_entry kSetup[] = {
		{ CS_SFTRAMP_RATE, 0xa1 },
		{ CS_HP_CTL, 0x0d },
			// both channels muted, as after the reset
		{ CS_MIXER_CHA_VOL, 0x3f },
		{ CS_MIXER_CHB_VOL, 0x3f },
		{ CS_MIXER_ADC_VOL, 0x3f },
			// nothing of the microphone into the headphones
		{ CS_MISC_DET_CTL, CS_MISC_DET_IDLE },
		{ CS_HS_CLAMP_DISABLE, 1 },
	};
	status = codec_write_list(device, kSetup, B_COUNT_OF(kSetup));

	// The tip sense: on, with the polarity the board has
	// ("cirrus,ts-inv"), and the analog controls latched to the supply
	// the sense runs from.
	if (status == B_OK) {
		status = codec_update(device, CS_MIC_DET_CTL1,
			CS_MIC_DET_LATCH_TO_VP | CS_MIC_DET_EVENT_STAT_SEL,
			CS_MIC_DET_LATCH_TO_VP);
	}
	if (status == B_OK) {
		status = codec_update(device, CS_TSENSE_CTL, CS_TSENSE_INVERT,
			CS_TSENSE_INVERT);
	}
	if (status == B_OK) {
		status = codec_write(device, CS_TIPSENSE_CTL, CS_TIPSENSE_ENABLE
			| (device->route.tip_sense_inverted ? 0 : CS_TIPSENSE_INVERT)
			| CS_TIPSENSE_DEBOUNCE);
	}

	// Its interrupt line for the tip only: every other source masked (a
	// mask bit set is masked; these are the masks after a reset), the
	// tip's plug and unplug events not.
	const codec_write_entry kMasks[] = {
		{ 0x1316, 0x01 }, { 0x1317, 0x0f }, { 0x1318, 0x0f },
		{ 0x1319, 0x1f }, { 0x131a, 0x0f }, { 0x131b, 0x03 },
		{ 0x131c, 0x7f }, { 0x131e, 0x01 }, { 0x131f, 0x01 },
		{ CS_DET_INT1_MASK, 0xe0 }, { CS_DET_INT2_MASK, 0xff },
		{ CS_TSRS_PLUG_INT_MASK, 0x0f & ~(CS_TS_PLUG | CS_TS_UNPLUG) },
	};
	if (status == B_OK)
		status = codec_write_list(device, kMasks, B_COUNT_OF(kMasks));
	if (status != B_OK)
		return status;

	codec_acknowledge_interrupts(device);
	codec_update_jack(device);
	INFO("codec: CS42L83 revision %#x, the headphone jack is %s\n",
		revision, !device->jack_known ? "in an unknown state"
			: device->jack_present ? "in use" : "empty");
	return B_OK;
}


void
codec_uninit(audio_device* device)
{
	if (device->i2c == NULL)
		return;
	codec_stop(device);
	// no more interrupts; everything off
	codec_write(device, CS_TSRS_PLUG_INT_MASK, 0x0f);
	codec_update(device, CS_PWR_CTL1, 0xff, 0xff);
}


bool
codec_update_jack(audio_device* device)
{
	uint8 status;
	if (codec_read(device, CS_TSRS_PLUG_STATUS, &status) != B_OK)
		return false;
	int state = cs42l83_plug_state(status);
	if (state < 0)
		return false;
	bool present = state > 0;
	bool changed = !device->jack_known || present != device->jack_present;
	device->jack_present = present;
	device->jack_known = true;
	return changed;
}


void
codec_acknowledge_interrupts(audio_device* device)
{
	// the status registers clear when they are read
	static const uint16 kStatus[] = { 0x1301, 0x1302, 0x1303, 0x1304, 0x1305,
		0x1308, 0x1309, 0x130a, 0x130b, 0x130d, 0x130e, 0x130f };
	for (size_t i = 0; i < B_COUNT_OF(kStatus); i++) {
		uint8 value;
		if (codec_read(device, kStatus[i], &value) != B_OK)
			break;
		if (value != 0 && kStatus[i] != CS_TSRS_PLUG_STATUS)
			TRACE("codec: status %#x: %#x\n", kStatus[i], value);
	}
}


// #pragma mark - playback and capture


status_t
codec_apply_volume(audio_device* device)
{
	status_t status = codec_write(device, CS_MIXER_CHA_VOL,
		cs42l83_mixer_volume(device->volume[0], device->mute));
	if (status == B_OK) {
		status = codec_write(device, CS_MIXER_CHB_VOL,
			cs42l83_mixer_volume(device->volume[1], device->mute));
	}
	return status;
}


status_t
codec_apply_microphone_gain(audio_device* device)
{
	int8 volume;
	bool boost;
	cs42l83_adc_gain(device->microphone_gain, &volume, &boost);
	status_t status = codec_write(device, CS_ADC_VOLUME, (uint8)volume);
	if (status == B_OK) {
		status = codec_update(device, CS_ADC_CTL, CS_ADC_DIGITAL_BOOST,
			boost ? CS_ADC_DIGITAL_BOOST : 0);
	}
	return status;
}


/*!	The headphone output's analog mute: on while nothing plays, while the
	user wants silence, and while nothing is plugged in.
*/
static status_t
codec_apply_mute(audio_device* device)
{
	bool mute = !device->codec_clocked || device->mute
		|| (device->jack_known && !device->jack_present);
	return codec_update(device, CS_HP_CTL, CS_HP_MUTE_A | CS_HP_MUTE_B,
		mute ? CS_HP_MUTE_A | CS_HP_MUTE_B : 0);
}


status_t
codec_jack_changed(audio_device* device)
{
	return codec_apply_mute(device);
}


/*!	The frame, the PLL and the sample rate converters for the bit clock the
	I2S controller runs. The codec still runs on its oscillator.
*/
static status_t
codec_configure(audio_device* device)
{
	const cs42l83_pll* pll = cs42l83_pll_for(AUDIO_BIT_CLOCK);
	if (pll == NULL)
		return B_BAD_VALUE;
	const uint32 period = AUDIO_FRAME_BITS - 1;
	const uint32 pulse = AUDIO_FRAME_BITS / 2 - 1;

	const codec_write_entry kFrame[] = {
		// a follower of the bit clock and frame sync, both inverted
		{ CS_ASP_CLK_CFG, CS_ASP_LCPOL_INVERTED },
		{ CS_ASP_FRM_CFG, CS_ASP_FRAME_5050 | CS_ASP_FRAME_DELAY_1 },
		{ CS_FSYNC_P_LOWER, (uint8)(period & 0xff) },
		{ CS_FSYNC_P_UPPER, (uint8)(period >> 8) },
		{ CS_FSYNC_PW_LOWER, (uint8)(pulse & 0xff) },
		{ CS_FSYNC_PW_UPPER, (uint8)(pulse >> 8) },

		// the PLL: from the bit clock to the internal clock
		{ CS_PLL_DIV_CFG1, pll->sclk_prediv },
		{ CS_PLL_DIV_INT, pll->divider_int },
		{ CS_PLL_DIV_FRAC0, (uint8)(pll->divider_frac & 0xff) },
		{ CS_PLL_DIV_FRAC1, (uint8)((pll->divider_frac >> 8) & 0xff) },
		{ CS_PLL_DIV_FRAC2, (uint8)((pll->divider_frac >> 16) & 0xff) },
		{ CS_PLL_CTL4, pll->mode },
		{ CS_PLL_CTL3, pll->divout },
		{ CS_PLL_CAL_RATIO, pll->cal_ratio },

		// the sample rate converters: 48 kHz, their clock the one for
		// rates up to 48 kHz
		{ CS_FS_RATE_EN, CS_FS_RATE_96K_IN_OUT },
		{ CS_IN_ASRC_CLK, 0 },
		{ CS_OUT_ASRC_CLK, 0 },

		// playback: the left sample in the first half, 32 bit slots
		{ CS_ASP_RX_DAI0_CH1_AP_RES, CS_ASP_RX_RES_32 },
		{ CS_ASP_RX_DAI0_CH2_AP_RES, CS_ASP_RX_HIGH | CS_ASP_RX_RES_32 },
	};
	status_t status = codec_update(device, CS_MCLK_CTL,
		CS_MCLK_CTL_INTERNAL_FS,
		pll->internal_mclk == 12000000 ? 0 : CS_MCLK_CTL_INTERNAL_FS);
	if (status == B_OK)
		status = codec_write_list(device, kFrame, B_COUNT_OF(kFrame));
	if (status == B_OK) {
		// channel B is the second slot
		status = codec_update(device, CS_SP_RX_CH_SEL, CS_SP_RX_CHB_SEL_MASK,
			CS_SP_RX_CHB_SECOND);
	}
	if (status == B_OK) {
		status = codec_write(device, CS_ASP_RX_DAI0_EN, CS_ASP_RX0_CH1_CH2);
	}
	return status;
}


/*!	The headset's microphone: the switches for its kind of plug, its bias,
	the ADC, the serial port out. The headphone amplifier is on already
	(the detection mode may only leave 0 while it or the ADC is).
*/
static status_t
codec_start_capture(audio_device* device)
{
	status_t status = codec_write(device, CS_HS_SWITCH_CTL,
		device->headset_type == 2 ? CS_HS_SWITCH_OMTP : CS_HS_SWITCH_CTIA);
	if (status == B_OK) {
		status = codec_update(device, CS_PWR_CTL1,
			CS_PWR1_ADC_PDN | CS_PWR1_ASP_DAO_PDN, 0);
	}
	if (status == B_OK)
		status = codec_apply_microphone_gain(device);
	const codec_write_entry kMicrophone[] = {
		// the bias with its short circuit sense
		{ CS_HSBIAS_SC_AUTOCTL, 0xc3 },
		{ CS_HS_BIAS_CTL, CS_HS_BIAS_ON },
		{ CS_MISC_DET_CTL, CS_MISC_DET_MICROPHONE },
		// the ADC on both slots
		{ CS_ASP_TX_CH_AP_RES, CS_ASP_TX_CH2_HIGH_32 },
		{ CS_ASP_TX_CH_EN, CS_ASP_TX_CH1_CH2 },
		{ CS_ASP_TX_SZ_EN, CS_ASP_TX_ENABLE },
	};
	if (status == B_OK)
		status = codec_write_list(device, kMicrophone, B_COUNT_OF(kMicrophone));
	if (status == B_OK)
		device->codec_recording = true;
	return status;
}


static void
codec_stop_capture(audio_device* device)
{
	if (!device->codec_recording)
		return;
	codec_write(device, CS_ASP_TX_SZ_EN, 0);
	codec_write(device, CS_ASP_TX_CH_EN, 0);
	codec_write(device, CS_MISC_DET_CTL, CS_MISC_DET_IDLE);
	codec_update(device, CS_PWR_CTL1, CS_PWR1_ADC_PDN | CS_PWR1_ASP_DAO_PDN,
		CS_PWR1_ADC_PDN | CS_PWR1_ASP_DAO_PDN);
	device->codec_recording = false;
}


/*!	Playback (and capture, if the device is set up for it) from the bit
	clock, which runs: the frame and the PLL set up, the paths powered, the
	PLL started and locked, the codec moved from its oscillator to the
	bit clock, the headphones unmuted.
*/
status_t
codec_start(audio_device* device)
{
	if (device->codec_clocked)
		return B_OK;

	status_t status = codec_configure(device);
	if (status == B_OK) {
		status = codec_update(device, CS_ASP_CLK_CFG, CS_ASP_SCLK_ENABLE,
			CS_ASP_SCLK_ENABLE);
	}
	if (status == B_OK)
		status = codec_apply_volume(device);
	if (status == B_OK) {
		// the serial port in, the mixer, the DAC and the amplifier
		status = codec_update(device, CS_PWR_CTL1,
			CS_PWR1_ASP_DAI_PDN | CS_PWR1_MIXER_PDN | CS_PWR1_HP_PDN, 0);
	}
	if (status == B_OK && device->capture_enabled) {
		if (codec_start_capture(device) != B_OK) {
			ERROR("codec: the headset microphone does not start: playback "
				"only\n");
			codec_stop_capture(device);
		}
	}
	if (status != B_OK) {
		codec_stop(device);
		return status;
	}
	snooze(CS_POWER_UP_TIME);

	// the PLL, now that the amplifier is powered (its filter supply does
	// not charge otherwise)
	status = codec_write(device, CS_PLL_CTL1, CS_PLL_START);
	bool locked = false;
	for (int i = 0; status == B_OK && i < 40 && !locked; i++) {
		snooze(250);
		uint8 lock;
		status = codec_read(device, CS_PLL_LOCK_STATUS, &lock);
		locked = (lock & 1) != 0;
	}
	if (status == B_OK && !locked)
		ERROR("codec: its PLL does not lock to the bit clock\n");
	if (status == B_OK)
		status = codec_write(device, CS_MCLK_SRC_SEL, CS_MCLK_SRC_PLL);
	// the bit clock is there: the oscillator goes
	if (status == B_OK) {
		status = codec_write(device, CS_OSC_SWITCH,
			CS_OSC_SWITCH_SCLK_PRESENT);
		spin(CS_CLOCK_SWITCH_TIME);
	}
	if (status != B_OK) {
		codec_stop(device);
		return status;
	}
	device->codec_clocked = true;

	status = codec_apply_mute(device);
	TRACE("codec: started from the bit clock (PLL %s)%s\n",
		locked ? "locked" : "not locked",
		device->codec_recording ? ", headset microphone on" : "");
	return status;
}


/*!	Back to the codec's oscillator, while the bit clock still runs: the
	headphones muted, the codec's clock switched over, the PLL stopped, the
	paths off. The I2C bus needs one of the two clocks.
*/
void
codec_stop(audio_device* device)
{
	codec_update(device, CS_HP_CTL, CS_HP_MUTE_A | CS_HP_MUTE_B,
		CS_HP_MUTE_A | CS_HP_MUTE_B);
	if (device->codec_clocked) {
		codec_write(device, CS_OSC_SWITCH, 0);
		spin(CS_CLOCK_SWITCH_TIME);
		// the PLL is let go before it stops
		codec_write(device, CS_MCLK_SRC_SEL, 0);
		snooze(200);
		device->codec_clocked = false;
	}
	codec_write(device, CS_PLL_CTL1, 0);
	codec_stop_capture(device);
	codec_update(device, CS_PWR_CTL1,
		CS_PWR1_ASP_DAI_PDN | CS_PWR1_MIXER_PDN | CS_PWR1_HP_PDN,
		CS_PWR1_ASP_DAI_PDN | CS_PWR1_MIXER_PDN | CS_PWR1_HP_PDN);
	codec_update(device, CS_ASP_CLK_CFG, CS_ASP_SCLK_ENABLE, 0);
}
