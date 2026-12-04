/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_ATCPHY_H
#define APPLE_ATCPHY_H


/*!	The Type-C PHY ("ATC PHY") of an Apple M1 (t8103) Thunderbolt port: the
	USB 2 PHY, the lanes that carry USB 3 (or DisplayPort, or Thunderbolt),
	the mux of the DWC3 core's PIPE interface ("pipehandler") and the core's
	reset line. Only what USB 3 as a host needs is here.

	This part has no kernel calls: it works through an AtcPhyIO, so that
	the sequences run on the build host against a register file too
	(test/run.sh). apple_atcphy_fdt.cpp gives it the hardware.
*/


#include <SupportDefs.h>


enum atcphy_block {
	ATCPHY_CORE = 0,
	ATCPHY_AXI2AF,
	ATCPHY_USB2PHY,
	ATCPHY_PIPEHANDLER,
	ATCPHY_LPDPTX,		// the DisplayPort AUX channel's PHY
	ATCPHY_BLOCK_COUNT
};

enum atcphy_mode {
	ATCPHY_MODE_OFF = 0,
		// lanes off, PHY powered down; USB 2 is the USB 2 PHY's alone
	ATCPHY_MODE_USB3,
		// USB 3 on one lane (which one: the orientation), the other lane
		// set up as DisplayPort's but without its AUX channel, as the
		// references do: "USB 3 on both" does not work
	ATCPHY_MODE_USB3_DP,
		// the same with the DisplayPort AUX channel powered: DisplayPort
		// alternate mode, pin assignment D (two lanes for DisplayPort)
	ATCPHY_MODE_DP
		// DisplayPort on both lanes (pin assignments C and E), the AUX
		// channel powered; no USB 3, the PIPE interface stays on the dummy
};

//!	Whether \a mode sets the DisplayPort AUX channel up.
static inline bool
atcphy_mode_has_dp(int mode)
{
	return mode == ATCPHY_MODE_USB3_DP || mode == ATCPHY_MODE_DP;
}

//!	Whether \a mode has a USB 3 lane.
static inline bool
atcphy_mode_has_usb3(int mode)
{
	return mode == ATCPHY_MODE_USB3 || mode == ATCPHY_MODE_USB3_DP;
}


/*!	One entry of a calibration list ("apple,tunable-*" in the PHY's node):
	the register at \a offset of its block gets \a value in the bits of
	\a mask.
*/
struct atcphy_tunable_entry {
	uint32	offset;
	uint32	mask;
	uint32	value;
};

struct atcphy_tunable {
	const atcphy_tunable_entry*	entries;
	uint32						count;
};

enum atcphy_tunable_list {
	ATCPHY_TUNABLE_COMMON_A = 0,	// "apple,tunable-common-a"	-> core
	ATCPHY_TUNABLE_AXI2AF,			// "apple,tunable-axi2af"	-> axi2af
	ATCPHY_TUNABLE_COMMON_B,		// "apple,tunable-common-b"	-> core
	ATCPHY_TUNABLE_LANE0_USB,		// "apple,tunable-lane0-usb"
	ATCPHY_TUNABLE_LANE1_USB,
	ATCPHY_TUNABLE_LANE0_DP,		// "apple,tunable-lane0-dp"
	ATCPHY_TUNABLE_LANE1_DP,
	ATCPHY_TUNABLE_COUNT
};

//! The device tree property of \a list.
const char* atcphy_tunable_name(int list);
//! The block \a list is applied to.
atcphy_block atcphy_tunable_block(int list);


/*!	Register access. Every wait polls through Read() and Delay(). */
class AtcPhyIO {
public:
	virtual						~AtcPhyIO() {}
	virtual	uint32				Read(atcphy_block block, uint32 offset) = 0;
	virtual	void				Write(atcphy_block block, uint32 offset,
									uint32 value) = 0;
	virtual	void				Delay(uint32 microseconds) = 0;
	virtual	void				Log(const char* format, ...) = 0;
};


class AppleAtcPhy {
public:
								AppleAtcPhy(AtcPhyIO& io, const char* name);

	/*!	The lists, checked against \a blockSizes (offsets aligned and
		inside their block). They are not copied: they have to stay. A
		missing or bad list makes HasTunables() false, and then nothing but
		USB 2 is possible (Configure() refuses USB 3).
	*/
			void				SetTunables(const atcphy_tunable* lists,
									const uint32* blockSizes);
			bool				HasTunables() const { return fHasTunables; }

	//!	Logs the registers that may be read in any state. Writes nothing.
			void				Dump(const char* when);
	/*!	Reads back what the DisplayPort part of the last Configure() wrote
		(lane modes, crossbar, lane swap, the lanes' receiver override, the
		DP transmitter's clocks, the AUX channel) and compares it with what
		\a mode and the orientation need. Logs every register; returns
		B_OK if all are as written, B_ERROR otherwise. Writes nothing.
	*/
			status_t			CheckDP();

	/*!	Everything into a known state, as the reference does when its
		driver starts: the DWC3 core held in reset, the USB 2 PHY off, the
		PHY powered down, the PIPE interface on the dummy PHY.
	*/
			status_t			Reset();

	/*!	Powers the PHY (the USB 2 PHY too) and sets up its lanes for
		\a mode and the plug's orientation, or powers it down for
		ATCPHY_MODE_OFF. Refused while the PIPE interface is on the PHY.
	*/
			status_t			Configure(atcphy_mode mode, bool flipped);

	/*!	Powers the USB 2 PHY alone (Configure() of USB 3 does it too):
		with the PHY off and the PIPE interface on the dummy PHY, the port
		is a USB 2 port, as the boot loaders leave it.
	*/
			void				PowerUSB2();

	//!	The USB 2 PHY's role. Set before the core's reset is released.
			void				SetUSB2Host(bool host);

	/*!	The DWC3 core's reset line. Asserting it also takes the PIPE
		interface back to the dummy PHY and powers the USB 2 PHY off.
	*/
			void				ControllerReset(bool assert);

	/*!	The DWC3 core's PIPE interface to the USB 3 lane (\a usb3) or back
		to the dummy PHY. Only in ATCPHY_MODE_USB3, only with the core out
		of its reset and both of its PHY suspend bits set.
	*/
			status_t			SetPipe(bool usb3);

			atcphy_mode			Mode() const { return fMode; }
			bool				PipeUp() const { return fPipeUp; }
			bool				Flipped() const { return fFlipped; }

private:
			uint32				_Read(atcphy_block block, uint32 offset);
			void				_Write(atcphy_block block, uint32 offset,
									uint32 value);
			void				_Mask(atcphy_block block, uint32 offset,
									uint32 clear, uint32 set);
			void				_Set(atcphy_block block, uint32 offset,
									uint32 bits)
									{ _Mask(block, offset, 0, bits); }
			void				_Clear(atcphy_block block, uint32 offset,
									uint32 bits)
									{ _Mask(block, offset, bits, 0); }
			bool				_Wait(atcphy_block block, uint32 offset,
									uint32 mask, uint32 value,
									uint32 interval, uint32 timeout,
									const char* what);

			void				_ApplyTunable(int list);
			void				_USB2PowerOn();
			void				_USB2PowerOff();
			status_t			_PowerOn();
			status_t			_PowerOff();
			void				_ConfigureLanes(atcphy_mode mode);
			void				_EnableDPAux();
			void				_DisableDPAux();
			bool				_PipeLock();
			bool				_PipeUnlock();
			bool				_PipeCheck();
			void				_PipeMux(uint32 data, uint32 clock);
			status_t			_PipeToUSB3();
			status_t			_PipeToDummy();

			AtcPhyIO&			fIO;
			const char*			fName;
			atcphy_tunable		fTunables[ATCPHY_TUNABLE_COUNT];
			bool				fHasTunables;
			atcphy_mode			fMode;
			bool				fFlipped;
			bool				fPipeUp;
};


#endif	// APPLE_ATCPHY_H
