/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The register names, the mode table and the sequences follow Linux'
 * drivers/phy/apple/atc.c, used under the BSD-2-Clause option of its
 * "GPL-2.0 OR BSD-2-Clause" license:
 *
 *	Copyright (C) The Asahi Linux Contributors
 *	Author: Sven Peter <sven@kernel.org>
 *
 *	Redistribution and use in source and binary forms, with or without
 *	modification, are permitted provided that the following conditions are
 *	met:
 *	1. Redistributions of source code must retain the above copyright
 *	   notice, this list of conditions and the following disclaimer.
 *	2. Redistributions in binary form must reproduce the above copyright
 *	   notice, this list of conditions and the following disclaimer in the
 *	   documentation and/or other materials provided with the distribution.
 *	THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 *	"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 *	LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 *	PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 *	HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 *	SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
 *	TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 *	PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
 *	LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 *	NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 *	SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * and m1n1's src/usb.c and proxyclient/m1n1/hw/atc.py, dwc3.py (MIT). The
 * order of the PHY, the DWC3 core and the PIPE mux was compared with a
 * trace of Linux bringing up this port on the lab's M1 iMac (m1n1's
 * hypervisor, proxyclient/hv/trace_atc.py).
 */


#include "apple_atcphy.h"

#include <stddef.h>


#define BIT(n)	(1u << (n))

// core: the lanes, the crossbar, the BIST block, the PLLs, power
#define ACIOPHY_CFG0						0x08
#define  ACIOPHY_CFG0_COMMON_BIG_OV			BIT(1)
#define  ACIOPHY_CFG0_COMMON_SMALL_OV		BIT(3)
#define  ACIOPHY_CFG0_COMMON_CLAMP_OV		BIT(5)
#define  ACIOPHY_CFG0_RX_SMALL_OV			(3u << 8)
#define  ACIOPHY_CFG0_RX_BIG_OV				(3u << 12)
#define  ACIOPHY_CFG0_RX_CLAMP_OV			(3u << 16)
#define ACIOPHY_LANE_MODE					0x48
#define  LANE_MODE_RX0_SHIFT				0
#define  LANE_MODE_TX0_SHIFT				3
#define  LANE_MODE_RX1_SHIFT				6
#define  LANE_MODE_TX1_SHIFT				9
#define  LANE_MODE_USB3						1
#define  LANE_MODE_DP						2
#define  LANE_MODE_OFF						3
#define ACIOPHY_CROSSBAR					0x4c
#define  CROSSBAR_PROTOCOL_MASK				0x1f
#define  CROSSBAR_PROTOCOL_USB3				0x0a
#define  CROSSBAR_PROTOCOL_USB3_SWAPPED		0x0b
#define  CROSSBAR_PROTOCOL_USB3_DP			0x10
#define  CROSSBAR_PROTOCOL_USB3_DP_SWAPPED	0x11
#define  CROSSBAR_DP_SINGLE_PMA_SHIFT		5
#define  CROSSBAR_DP_SINGLE_PMA_MASK		(0xfffu << 5)
#define  CROSSBAR_DP_SINGLE_PMA_UNK008		0x008
#define  CROSSBAR_DP_BOTH_PMA				BIT(17)
#define ACIOPHY_TOP_BIST_CIOPHY_CFG1		0x84
#define  BIST_CIOPHY_CFG1_CLK_EN			BIT(27)
#define  BIST_CIOPHY_CFG1_BIST_EN			BIT(28)
#define ACIOPHY_TOP_BIST_OV_CFG				0x8c
#define  BIST_OV_CFG_LN0_RESET_N_OV			BIT(13)
#define  BIST_OV_CFG_LN0_PWR_DOWN_OV		BIT(25)
#define ACIOPHY_TOP_BIST_READ_CTRL			0x90
#define  BIST_READ_CTRL_LN0_PHY_STATUS_RE	BIT(2)
#define ACIOPHY_TOP_PHY_STAT				0x9c
#define  PHY_STAT_LN0_UNK0					BIT(0)
#define  PHY_STAT_LN0_UNK23					BIT(23)
#define ACIOPHY_TOP_BIST_PHY_CFG0			0xa8
#define  BIST_PHY_CFG0_LN0_RESET_N			BIT(0)
#define ACIOPHY_TOP_BIST_PHY_CFG1			0xac
#define  BIST_PHY_CFG1_LN0_PWR_DOWN_MASK	(0xfu << 10)
#define  BIST_PHY_CFG1_LN0_PWR_DOWN(x)		((x) << 10)
#define ACIOPHY_SLEEP_CTRL					0x1b0
#define  SLEEP_CTRL_TX_BIG_OV				(3u << 2)
#define  SLEEP_CTRL_TX_SMALL_OV				(3u << 6)
#define  SLEEP_CTRL_TX_CLAMP_OV				(3u << 10)
#define AUSPLL_FSM_CTRL						0x1014
#define AUSPLL_APB_CMD_OVERRIDE				0x2000
#define  AUSPLL_APB_CMD_OVERRIDE_UNK28		BIT(28)
#define CIO3PLL_CLK_CTRL					0x2a00
#define  CIO3PLL_CLK_PCLK_EN				BIT(1)
#define  CIO3PLL_CLK_REFCLK_EN				BIT(5)
#define LN0_AUSPMA_RX_TOP					0x9000
#define LN1_AUSPMA_RX_TOP					0x10000
#define  LN_AUSPMA_RX_TOP_PMAFSM			0x10
#define  PMAFSM_PCS_OV						BIT(0)
#define  PMAFSM_PCS_REQ						BIT(9)
#define ATCPHY_POWER_CTRL					0x20000
#define ATCPHY_POWER_STAT					0x20004
#define  POWER_SLEEP_SMALL					BIT(0)
#define  POWER_SLEEP_BIG					BIT(1)
#define  POWER_CLAMP_EN						BIT(2)
#define  POWER_APB_RESET_N					BIT(3)
#define  POWER_PHY_RESET_N					BIT(4)
#define ATCPHY_MISC							0x20008
#define  MISC_RESET_N						BIT(0)
#define  MISC_LANE_SWAP						BIT(2)

// pipehandler: the DWC3 core's PIPE interface, and its reset
#define PIPEHANDLER_OVERRIDE				0x00
#define  OVERRIDE_RXVALID					BIT(0)
#define  OVERRIDE_RXDETECT					BIT(2)
#define PIPEHANDLER_OVERRIDE_VALUES			0x04
#define  OVERRIDE_VAL_RXDETECT0				BIT(1)
#define  OVERRIDE_VAL_RXDETECT1				BIT(2)
#define PIPEHANDLER_MUX_CTRL				0x0c
#define  MUX_CTRL_DATA_MASK					(7u << 0)
#define  MUX_CTRL_CLK_MASK					(7u << 3)
#define  MUX_DATA_USB3						0
#define  MUX_DATA_DUMMY						2
#define  MUX_CLK_OFF						0
#define  MUX_CLK_USB3						1
#define  MUX_CLK_DUMMY						4
#define PIPEHANDLER_LOCK_REQ				0x10
#define PIPEHANDLER_LOCK_ACK				0x14
#define  LOCK_EN							BIT(0)
#define PIPEHANDLER_AON_GEN					0x1c
#define  AON_GEN_DWC3_RESET_N				BIT(0)
#define  AON_GEN_DWC3_FORCE_CLAMP_EN		BIT(4)
#define PIPEHANDLER_NONSELECTED_OVERRIDE	0x20
#define  NONSELECTED_NATIVE_POWER_DOWN_MASK	0xfu
#define  NONSELECTED_NATIVE_RESET			BIT(12)

// the USB 2 PHY
#define USB2PHY_USBCTL						0x00
#define  USBCTL_RUN							2
#define  USBCTL_ISOLATION					4
#define USB2PHY_CTL							0x04
#define  CTL_RESET							BIT(0)
#define  CTL_PORT_RESET						BIT(1)
#define  CTL_APB_RESET_N					BIT(2)
#define  CTL_SIDDQ							BIT(3)
#define USB2PHY_SIG							0x08
#define  SIG_VBUS_FORCED					0xf
	// VBUS detect and VBUS valid, both forced on
#define  SIG_HOST							(7u << 12)
#define USB2PHY_MISCTUNE					0x1c
#define  MISCTUNE_APBCLK_GATE_OFF			BIT(29)
#define  MISCTUNE_REFCLK_GATE_OFF			BIT(30)

// waits, in microseconds: interval and limit
#define POWER_ON_POLL			100
#define POWER_ON_TIMEOUT		100000
#define POWER_OFF_POLL			10
#define POWER_OFF_TIMEOUT		1000
#define LOCK_POLL				10
#define LOCK_TIMEOUT			1000
#define BIST_POLL				10
#define BIST_TIMEOUT			10000


static const char* const kTunableNames[ATCPHY_TUNABLE_COUNT] = {
	"apple,tunable-common-a",
	"apple,tunable-axi2af",
	"apple,tunable-common-b",
	"apple,tunable-lane0-usb",
	"apple,tunable-lane1-usb",
	"apple,tunable-lane0-dp",
	"apple,tunable-lane1-dp",
};


const char*
atcphy_tunable_name(int list)
{
	if (list < 0 || list >= ATCPHY_TUNABLE_COUNT)
		return NULL;
	return kTunableNames[list];
}


atcphy_block
atcphy_tunable_block(int list)
{
	return list == ATCPHY_TUNABLE_AXI2AF ? ATCPHY_AXI2AF : ATCPHY_CORE;
}


AppleAtcPhy::AppleAtcPhy(AtcPhyIO& io, const char* name)
	:
	fIO(io),
	fName(name),
	fHasTunables(false),
	fMode(ATCPHY_MODE_OFF),
	fFlipped(false),
	fPipeUp(false)
{
	for (int i = 0; i < ATCPHY_TUNABLE_COUNT; i++) {
		fTunables[i].entries = NULL;
		fTunables[i].count = 0;
	}
}


void
AppleAtcPhy::SetTunables(const atcphy_tunable* lists, const uint32* blockSizes)
{
	fHasTunables = false;
	for (int i = 0; i < ATCPHY_TUNABLE_COUNT; i++) {
		fTunables[i] = lists[i];
		if (lists[i].entries == NULL || lists[i].count == 0) {
			fIO.Log("%s: no %s: USB 2 only\n", fName, kTunableNames[i]);
			return;
		}
		uint32 size = blockSizes[atcphy_tunable_block(i)];
		for (uint32 j = 0; j < lists[i].count; j++) {
			uint32 offset = lists[i].entries[j].offset;
			if ((offset & 3) != 0 || size < 4 || offset > size - 4) {
				fIO.Log("%s: %s: entry %" B_PRIu32 " at %#" B_PRIx32
					" is not in its block: USB 2 only\n", fName,
					kTunableNames[i], j, offset);
				return;
			}
		}
	}
	fHasTunables = true;
}


uint32
AppleAtcPhy::_Read(atcphy_block block, uint32 offset)
{
	return fIO.Read(block, offset);
}


void
AppleAtcPhy::_Write(atcphy_block block, uint32 offset, uint32 value)
{
	fIO.Write(block, offset, value);
}


void
AppleAtcPhy::_Mask(atcphy_block block, uint32 offset, uint32 clear,
	uint32 set)
{
	_Write(block, offset, (_Read(block, offset) & ~clear) | set);
}


bool
AppleAtcPhy::_Wait(atcphy_block block, uint32 offset, uint32 mask,
	uint32 value, uint32 interval, uint32 timeout, const char* what)
{
	uint32 waited = 0;
	while (true) {
		uint32 current = _Read(block, offset);
		if ((current & mask) == value)
			return true;
		if (waited >= timeout) {
			fIO.Log("%s: %s: no answer after %" B_PRIu32 " us (%#" B_PRIx32
				")\n", fName, what, waited, current);
			return false;
		}
		fIO.Delay(interval);
		waited += interval;
	}
}


void
AppleAtcPhy::Dump(const char* when)
{
	fIO.Log("%s: %s: power %#" B_PRIx32 "/%#" B_PRIx32 ", misc %#" B_PRIx32
		"; pipe mux %#" B_PRIx32 ", lock %#" B_PRIx32 "/%#" B_PRIx32
		", aon %#" B_PRIx32 ", nonselected %#" B_PRIx32 ", override %#"
		B_PRIx32 "/%#" B_PRIx32 "; usb2 usbctl %#" B_PRIx32 ", ctl %#"
		B_PRIx32 ", sig %#" B_PRIx32 ", misctune %#" B_PRIx32 "\n", fName,
		when, _Read(ATCPHY_CORE, ATCPHY_POWER_CTRL),
		_Read(ATCPHY_CORE, ATCPHY_POWER_STAT),
		_Read(ATCPHY_CORE, ATCPHY_MISC),
		_Read(ATCPHY_PIPEHANDLER, PIPEHANDLER_MUX_CTRL),
		_Read(ATCPHY_PIPEHANDLER, PIPEHANDLER_LOCK_REQ),
		_Read(ATCPHY_PIPEHANDLER, PIPEHANDLER_LOCK_ACK),
		_Read(ATCPHY_PIPEHANDLER, PIPEHANDLER_AON_GEN),
		_Read(ATCPHY_PIPEHANDLER, PIPEHANDLER_NONSELECTED_OVERRIDE),
		_Read(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE),
		_Read(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE_VALUES),
		_Read(ATCPHY_USB2PHY, USB2PHY_USBCTL),
		_Read(ATCPHY_USB2PHY, USB2PHY_CTL),
		_Read(ATCPHY_USB2PHY, USB2PHY_SIG),
		_Read(ATCPHY_USB2PHY, USB2PHY_MISCTUNE));
	// the rest of the core block answers only with its APB reset released
	if ((_Read(ATCPHY_CORE, ATCPHY_POWER_CTRL) & POWER_APB_RESET_N) != 0) {
		fIO.Log("%s: %s: lane mode %#" B_PRIx32 ", crossbar %#" B_PRIx32
			", cfg0 %#" B_PRIx32 ", sleep %#" B_PRIx32 ", cio3pll %#" B_PRIx32
			", bist status %#" B_PRIx32 "\n", fName, when,
			_Read(ATCPHY_CORE, ACIOPHY_LANE_MODE),
			_Read(ATCPHY_CORE, ACIOPHY_CROSSBAR),
			_Read(ATCPHY_CORE, ACIOPHY_CFG0),
			_Read(ATCPHY_CORE, ACIOPHY_SLEEP_CTRL),
			_Read(ATCPHY_CORE, CIO3PLL_CLK_CTRL),
			_Read(ATCPHY_CORE, ACIOPHY_TOP_PHY_STAT));
	}
}


//	#pragma mark - power


void
AppleAtcPhy::_USB2PowerOn()
{
	_Set(ATCPHY_USB2PHY, USB2PHY_SIG, SIG_VBUS_FORCED);
	fIO.Delay(10);
	// out of its low power state, then out of reset
	_Clear(ATCPHY_USB2PHY, USB2PHY_CTL, CTL_SIDDQ);
	fIO.Delay(10);
	_Clear(ATCPHY_USB2PHY, USB2PHY_CTL, CTL_RESET);
	fIO.Delay(10);
	_Clear(ATCPHY_USB2PHY, USB2PHY_CTL, CTL_PORT_RESET);
	fIO.Delay(10);
	_Set(ATCPHY_USB2PHY, USB2PHY_CTL, CTL_APB_RESET_N);
	fIO.Delay(10);
	_Clear(ATCPHY_USB2PHY, USB2PHY_MISCTUNE, MISCTUNE_APBCLK_GATE_OFF);
	_Clear(ATCPHY_USB2PHY, USB2PHY_MISCTUNE, MISCTUNE_REFCLK_GATE_OFF);
	_Write(ATCPHY_USB2PHY, USB2PHY_USBCTL, USBCTL_RUN);
}


void
AppleAtcPhy::_USB2PowerOff()
{
	_Write(ATCPHY_USB2PHY, USB2PHY_USBCTL, USBCTL_ISOLATION);
	fIO.Delay(10);
	_Set(ATCPHY_USB2PHY, USB2PHY_CTL, CTL_SIDDQ);
	fIO.Delay(10);
	_Set(ATCPHY_USB2PHY, USB2PHY_CTL, CTL_PORT_RESET);
	fIO.Delay(10);
	_Set(ATCPHY_USB2PHY, USB2PHY_CTL, CTL_RESET);
	fIO.Delay(10);
	_Clear(ATCPHY_USB2PHY, USB2PHY_CTL, CTL_APB_RESET_N);
	fIO.Delay(10);
	_Set(ATCPHY_USB2PHY, USB2PHY_MISCTUNE, MISCTUNE_APBCLK_GATE_OFF);
	_Set(ATCPHY_USB2PHY, USB2PHY_MISCTUNE, MISCTUNE_REFCLK_GATE_OFF);
}


status_t
AppleAtcPhy::_PowerOn()
{
	_USB2PowerOn();

	_Set(ATCPHY_CORE, ATCPHY_MISC, MISC_RESET_N);

	_Set(ATCPHY_CORE, ATCPHY_POWER_CTRL, POWER_SLEEP_SMALL);
	if (!_Wait(ATCPHY_CORE, ATCPHY_POWER_STAT, POWER_SLEEP_SMALL,
			POWER_SLEEP_SMALL, POWER_ON_POLL, POWER_ON_TIMEOUT,
			"wake up \"small\"")) {
		return B_TIMED_OUT;
	}
	_Set(ATCPHY_CORE, ATCPHY_POWER_CTRL, POWER_SLEEP_BIG);
	if (!_Wait(ATCPHY_CORE, ATCPHY_POWER_STAT, POWER_SLEEP_BIG,
			POWER_SLEEP_BIG, POWER_ON_POLL, POWER_ON_TIMEOUT,
			"wake up \"big\"")) {
		return B_TIMED_OUT;
	}

	_Clear(ATCPHY_CORE, ATCPHY_POWER_CTRL, POWER_CLAMP_EN);
	_Set(ATCPHY_CORE, ATCPHY_POWER_CTRL, POWER_APB_RESET_N);
	return B_OK;
}


status_t
AppleAtcPhy::_PowerOff()
{
	// (the DisplayPort AUX channel is never switched on here)
	_Clear(ATCPHY_CORE, ATCPHY_POWER_CTRL, POWER_PHY_RESET_N);
	_Set(ATCPHY_CORE, ATCPHY_POWER_CTRL, POWER_CLAMP_EN);
	_Clear(ATCPHY_CORE, ATCPHY_MISC, MISC_RESET_N | MISC_LANE_SWAP);
	_Clear(ATCPHY_CORE, ATCPHY_POWER_CTRL, POWER_APB_RESET_N);

	_Clear(ATCPHY_CORE, ATCPHY_POWER_CTRL, POWER_SLEEP_BIG);
	if (!_Wait(ATCPHY_CORE, ATCPHY_POWER_STAT, POWER_SLEEP_BIG, 0,
			POWER_OFF_POLL, POWER_OFF_TIMEOUT, "sleep \"big\"")) {
		return B_TIMED_OUT;
	}
	_Clear(ATCPHY_CORE, ATCPHY_POWER_CTRL, POWER_SLEEP_SMALL);
	if (!_Wait(ATCPHY_CORE, ATCPHY_POWER_STAT, POWER_SLEEP_SMALL, 0,
			POWER_OFF_POLL, POWER_OFF_TIMEOUT, "sleep \"small\"")) {
		return B_TIMED_OUT;
	}
	return B_OK;
}


//	#pragma mark - lanes


/*!	A list in its order, repeated offsets and all; a register is written
	only if the entry changes it.
*/
void
AppleAtcPhy::_ApplyTunable(int list)
{
	atcphy_block block = atcphy_tunable_block(list);
	const atcphy_tunable& tunable = fTunables[list];
	for (uint32 i = 0; i < tunable.count; i++) {
		const atcphy_tunable_entry& entry = tunable.entries[i];
		uint32 old = _Read(block, entry.offset);
		uint32 value = (old & ~entry.mask) | entry.value;
		if (value != old)
			_Write(block, entry.offset, value);
	}
}


void
AppleAtcPhy::_ConfigureLanes(atcphy_mode mode)
{
	// USB 3 on lane 0 and lane 1 set up for DisplayPort, the other way
	// round when the plug is flipped; both off for USB 2 alone
	uint32 lane[2];
	bool dpLane[2] = { false, false };
	uint32 protocol;
	uint32 singlePMA = 0;
	bool swap = false;
	if (mode == ATCPHY_MODE_USB3) {
		lane[0] = fFlipped ? LANE_MODE_DP : LANE_MODE_USB3;
		lane[1] = fFlipped ? LANE_MODE_USB3 : LANE_MODE_DP;
		dpLane[0] = fFlipped;
		dpLane[1] = !fFlipped;
		protocol = fFlipped ? CROSSBAR_PROTOCOL_USB3_DP_SWAPPED
			: CROSSBAR_PROTOCOL_USB3_DP;
		singlePMA = CROSSBAR_DP_SINGLE_PMA_UNK008;
		swap = fFlipped;
	} else {
		lane[0] = lane[1] = LANE_MODE_OFF;
		protocol = fFlipped ? CROSSBAR_PROTOCOL_USB3_SWAPPED
			: CROSSBAR_PROTOCOL_USB3;
	}

	_Mask(ATCPHY_CORE, ACIOPHY_LANE_MODE, 7u << LANE_MODE_RX0_SHIFT,
		lane[0] << LANE_MODE_RX0_SHIFT);
	_Mask(ATCPHY_CORE, ACIOPHY_LANE_MODE, 7u << LANE_MODE_TX0_SHIFT,
		lane[0] << LANE_MODE_TX0_SHIFT);
	_Mask(ATCPHY_CORE, ACIOPHY_LANE_MODE, 7u << LANE_MODE_RX1_SHIFT,
		lane[1] << LANE_MODE_RX1_SHIFT);
	_Mask(ATCPHY_CORE, ACIOPHY_LANE_MODE, 7u << LANE_MODE_TX1_SHIFT,
		lane[1] << LANE_MODE_TX1_SHIFT);
	_Mask(ATCPHY_CORE, ACIOPHY_CROSSBAR, CROSSBAR_PROTOCOL_MASK, protocol);

	if (swap)
		_Set(ATCPHY_CORE, ATCPHY_MISC, MISC_LANE_SWAP);
	else
		_Clear(ATCPHY_CORE, ATCPHY_MISC, MISC_LANE_SWAP);

	_Mask(ATCPHY_CORE, ACIOPHY_CROSSBAR, CROSSBAR_DP_SINGLE_PMA_MASK,
		singlePMA << CROSSBAR_DP_SINGLE_PMA_SHIFT);
	_Clear(ATCPHY_CORE, ACIOPHY_CROSSBAR, CROSSBAR_DP_BOTH_PMA);

	// the receiver state machine of a DisplayPort lane is overridden
	static const uint32 kRxTop[2] = { LN0_AUSPMA_RX_TOP, LN1_AUSPMA_RX_TOP };
	for (int i = 0; i < 2; i++) {
		uint32 pmafsm = kRxTop[i] + LN_AUSPMA_RX_TOP_PMAFSM;
		if (dpLane[i]) {
			_Set(ATCPHY_CORE, pmafsm, PMAFSM_PCS_OV);
			fIO.Delay(10);
			_Clear(ATCPHY_CORE, pmafsm, PMAFSM_PCS_REQ);
		} else {
			_Clear(ATCPHY_CORE, pmafsm, PMAFSM_PCS_OV);
			fIO.Delay(10);
		}
	}
}


status_t
AppleAtcPhy::Configure(atcphy_mode mode, bool flipped)
{
	if (fPipeUp) {
		fIO.Log("%s: the PIPE interface is still on the PHY: no new mode\n",
			fName);
		return B_BUSY;
	}
	if (mode == ATCPHY_MODE_USB3 && !fHasTunables)
		return B_NOT_SUPPORTED;

	if (mode == ATCPHY_MODE_OFF) {
		status_t status = _PowerOff();
		fMode = ATCPHY_MODE_OFF;
		return status;
	}

	fFlipped = flipped;
	status_t status = _PowerOn();
	if (status != B_OK)
		return status;

	// calibration: the chip's own, the bus bridge's, the PHY's, then the
	// USB list to the USB lane and the DisplayPort list to the other
	_ApplyTunable(ATCPHY_TUNABLE_COMMON_A);
	_ApplyTunable(ATCPHY_TUNABLE_AXI2AF);
	_ApplyTunable(ATCPHY_TUNABLE_COMMON_B);
	_ApplyTunable(flipped ? ATCPHY_TUNABLE_LANE1_USB
		: ATCPHY_TUNABLE_LANE0_USB);
	_ApplyTunable(flipped ? ATCPHY_TUNABLE_LANE0_DP
		: ATCPHY_TUNABLE_LANE1_DP);

	// the M1's power overrides after the lists
	_Set(ATCPHY_CORE, AUSPLL_FSM_CTRL, 0x1fe000);
	_Set(ATCPHY_CORE, AUSPLL_APB_CMD_OVERRIDE, AUSPLL_APB_CMD_OVERRIDE_UNK28);
	static const uint32 kCommon[] = { ACIOPHY_CFG0_COMMON_SMALL_OV,
		ACIOPHY_CFG0_COMMON_BIG_OV, ACIOPHY_CFG0_COMMON_CLAMP_OV };
	for (size_t i = 0; i < sizeof(kCommon) / sizeof(kCommon[0]); i++) {
		_Set(ATCPHY_CORE, ACIOPHY_CFG0, kCommon[i]);
		fIO.Delay(10);
	}
	static const uint32 kTx[] = { SLEEP_CTRL_TX_SMALL_OV,
		SLEEP_CTRL_TX_BIG_OV, SLEEP_CTRL_TX_CLAMP_OV };
	for (size_t i = 0; i < sizeof(kTx) / sizeof(kTx[0]); i++) {
		_Mask(ATCPHY_CORE, ACIOPHY_SLEEP_CTRL, kTx[i], kTx[i]);
		fIO.Delay(10);
	}
	static const uint32 kRx[] = { ACIOPHY_CFG0_RX_BIG_OV,
		ACIOPHY_CFG0_RX_SMALL_OV, ACIOPHY_CFG0_RX_CLAMP_OV };
	for (size_t i = 0; i < sizeof(kRx) / sizeof(kRx[0]); i++) {
		_Mask(ATCPHY_CORE, ACIOPHY_CFG0, kRx[i], kRx[i]);
		fIO.Delay(10);
	}

	// clocks, the lanes, and the PHY out of its reset
	_Set(ATCPHY_CORE, CIO3PLL_CLK_CTRL, CIO3PLL_CLK_PCLK_EN);
	_Set(ATCPHY_CORE, CIO3PLL_CLK_CTRL, CIO3PLL_CLK_REFCLK_EN);
	_ConfigureLanes(mode);
	_Set(ATCPHY_CORE, ATCPHY_POWER_CTRL, POWER_PHY_RESET_N);

	fMode = mode;
	return B_OK;
}


//	#pragma mark - the DWC3 core's side


void
AppleAtcPhy::PowerUSB2()
{
	_USB2PowerOn();
}


void
AppleAtcPhy::SetUSB2Host(bool host)
{
	if (host)
		_Set(ATCPHY_USB2PHY, USB2PHY_SIG, SIG_HOST);
	else
		_Clear(ATCPHY_USB2PHY, USB2PHY_SIG, SIG_HOST);
}


void
AppleAtcPhy::ControllerReset(bool assert)
{
	if (!assert) {
		_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_AON_GEN,
			AON_GEN_DWC3_FORCE_CLAMP_EN);
		_Set(ATCPHY_PIPEHANDLER, PIPEHANDLER_AON_GEN, AON_GEN_DWC3_RESET_N);
		return;
	}

	_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_AON_GEN, AON_GEN_DWC3_RESET_N);
	_Set(ATCPHY_PIPEHANDLER, PIPEHANDLER_AON_GEN, AON_GEN_DWC3_FORCE_CLAMP_EN);
	if (fPipeUp && _PipeToDummy() == B_OK)
		fPipeUp = false;
	_USB2PowerOff();
}


status_t
AppleAtcPhy::Reset()
{
	_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_AON_GEN, AON_GEN_DWC3_RESET_N);
	_Set(ATCPHY_PIPEHANDLER, PIPEHANDLER_AON_GEN, AON_GEN_DWC3_FORCE_CLAMP_EN);
	_USB2PowerOff();
	status_t status = _PowerOff();
	fMode = ATCPHY_MODE_OFF;
	_PipeMux(MUX_DATA_DUMMY, MUX_CLK_DUMMY);
	fPipeUp = false;
	return status;
}


bool
AppleAtcPhy::_PipeLock()
{
	if ((_Read(ATCPHY_PIPEHANDLER, PIPEHANDLER_LOCK_REQ) & LOCK_EN) != 0) {
		fIO.Log("%s: PIPE interface already locked\n", fName);
		return true;
	}
	_Set(ATCPHY_PIPEHANDLER, PIPEHANDLER_LOCK_REQ, LOCK_EN);
	if (!_Wait(ATCPHY_PIPEHANDLER, PIPEHANDLER_LOCK_ACK, LOCK_EN, LOCK_EN,
			LOCK_POLL, LOCK_TIMEOUT, "lock of the PIPE interface")) {
		_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_LOCK_REQ, LOCK_EN);
		return false;
	}
	return true;
}


bool
AppleAtcPhy::_PipeUnlock()
{
	_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_LOCK_REQ, LOCK_EN);
	return _Wait(ATCPHY_PIPEHANDLER, PIPEHANDLER_LOCK_ACK, LOCK_EN, 0,
		LOCK_POLL, LOCK_TIMEOUT, "unlock of the PIPE interface");
}


//!	A lock left from before is released first.
bool
AppleAtcPhy::_PipeCheck()
{
	if ((_Read(ATCPHY_PIPEHANDLER, PIPEHANDLER_LOCK_ACK) & LOCK_EN) == 0)
		return true;
	fIO.Log("%s: PIPE interface found locked\n", fName);
	return _PipeUnlock();
}


void
AppleAtcPhy::_PipeMux(uint32 data, uint32 clock)
{
	_Mask(ATCPHY_PIPEHANDLER, PIPEHANDLER_MUX_CTRL, MUX_CTRL_CLK_MASK,
		MUX_CLK_OFF << 3);
	fIO.Delay(10);
	_Mask(ATCPHY_PIPEHANDLER, PIPEHANDLER_MUX_CTRL, MUX_CTRL_DATA_MASK, data);
	fIO.Delay(10);
	_Mask(ATCPHY_PIPEHANDLER, PIPEHANDLER_MUX_CTRL, MUX_CTRL_CLK_MASK,
		clock << 3);
	fIO.Delay(10);
}


/*!	The host's way: no link seen while the mux moves, the lock, a BIST
	sequence nobody has a description of (the references: "only host mode
	requires this"), the mux, the overrides off, unlocked.
*/
status_t
AppleAtcPhy::_PipeToUSB3()
{
	if (!_PipeCheck())
		return B_BUSY;

	_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE_VALUES,
		OVERRIDE_VAL_RXDETECT0 | OVERRIDE_VAL_RXDETECT1);
	_Set(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE, OVERRIDE_RXVALID);
	_Set(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE, OVERRIDE_RXDETECT);

	if (!_PipeLock()) {
		_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE,
			OVERRIDE_RXVALID | OVERRIDE_RXDETECT);
		return B_TIMED_OUT;
	}

	_Set(ATCPHY_CORE, ACIOPHY_TOP_BIST_PHY_CFG0, BIST_PHY_CFG0_LN0_RESET_N);
	_Set(ATCPHY_CORE, ACIOPHY_TOP_BIST_OV_CFG, BIST_OV_CFG_LN0_RESET_N_OV);
	_Wait(ATCPHY_CORE, ACIOPHY_TOP_PHY_STAT, PHY_STAT_LN0_UNK23, 0, BIST_POLL,
		BIST_TIMEOUT, "BIST status bit 23 (1)");

	_Set(ATCPHY_CORE, ACIOPHY_TOP_BIST_READ_CTRL,
		BIST_READ_CTRL_LN0_PHY_STATUS_RE);
	_Clear(ATCPHY_CORE, ACIOPHY_TOP_BIST_READ_CTRL,
		BIST_READ_CTRL_LN0_PHY_STATUS_RE);

	_Mask(ATCPHY_CORE, ACIOPHY_TOP_BIST_PHY_CFG1,
		BIST_PHY_CFG1_LN0_PWR_DOWN_MASK, BIST_PHY_CFG1_LN0_PWR_DOWN(3));
	_Set(ATCPHY_CORE, ACIOPHY_TOP_BIST_OV_CFG, BIST_OV_CFG_LN0_PWR_DOWN_OV);
	_Set(ATCPHY_CORE, ACIOPHY_TOP_BIST_CIOPHY_CFG1, BIST_CIOPHY_CFG1_CLK_EN);
	_Set(ATCPHY_CORE, ACIOPHY_TOP_BIST_CIOPHY_CFG1, BIST_CIOPHY_CFG1_BIST_EN);
	_Write(ATCPHY_CORE, ACIOPHY_TOP_BIST_CIOPHY_CFG1, 0);

	_Wait(ATCPHY_CORE, ACIOPHY_TOP_PHY_STAT, PHY_STAT_LN0_UNK0,
		PHY_STAT_LN0_UNK0, BIST_POLL, BIST_TIMEOUT, "BIST status bit 0");
	_Wait(ATCPHY_CORE, ACIOPHY_TOP_PHY_STAT, PHY_STAT_LN0_UNK23, 0, BIST_POLL,
		BIST_TIMEOUT, "BIST status bit 23 (2)");

	// the PHY that is not selected: powered, out of reset
	_Mask(ATCPHY_PIPEHANDLER, PIPEHANDLER_NONSELECTED_OVERRIDE,
		NONSELECTED_NATIVE_POWER_DOWN_MASK, 3);
	_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_NONSELECTED_OVERRIDE,
		NONSELECTED_NATIVE_RESET);

	_Write(ATCPHY_CORE, ACIOPHY_TOP_BIST_OV_CFG, 0);
	_Set(ATCPHY_CORE, ACIOPHY_TOP_BIST_CIOPHY_CFG1, BIST_CIOPHY_CFG1_CLK_EN);
	_Set(ATCPHY_CORE, ACIOPHY_TOP_BIST_CIOPHY_CFG1, BIST_CIOPHY_CFG1_BIST_EN);

	_PipeMux(MUX_DATA_USB3, MUX_CLK_USB3);

	_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE, OVERRIDE_RXVALID);
	_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE, OVERRIDE_RXDETECT);

	_PipeUnlock();
	return B_OK;
}


status_t
AppleAtcPhy::_PipeToDummy()
{
	if (!_PipeCheck())
		return B_BUSY;

	_Clear(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE_VALUES,
		OVERRIDE_VAL_RXDETECT0 | OVERRIDE_VAL_RXDETECT1);
	_Set(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE, OVERRIDE_RXVALID);
	_Set(ATCPHY_PIPEHANDLER, PIPEHANDLER_OVERRIDE, OVERRIDE_RXDETECT);

	// a lock that is not acknowledged is no reason to stay on the PHY
	_PipeLock();
	_PipeMux(MUX_DATA_DUMMY, MUX_CLK_DUMMY);
	_PipeUnlock();

	_Mask(ATCPHY_PIPEHANDLER, PIPEHANDLER_NONSELECTED_OVERRIDE,
		NONSELECTED_NATIVE_POWER_DOWN_MASK, 2);
	_Set(ATCPHY_PIPEHANDLER, PIPEHANDLER_NONSELECTED_OVERRIDE,
		NONSELECTED_NATIVE_RESET);
	return B_OK;
}


status_t
AppleAtcPhy::SetPipe(bool usb3)
{
	if (!usb3) {
		status_t status = _PipeToDummy();
		fPipeUp = false;
		return status;
	}
	if (fMode != ATCPHY_MODE_USB3)
		return B_NOT_ALLOWED;
	if (fPipeUp)
		return B_OK;
	status_t status = _PipeToUSB3();
	if (status == B_OK)
		fPipeUp = true;
	return status;
}
