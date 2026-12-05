/*
 * Copyright 2013 Stephan Aßmus <superstippi@gmx.de>
 * Copyright 2010-2011 Enrique Medina Gremaldos <quiqueiii@gmail.com>
 * Copyright 2008-2011 Michael Lotz <mmlr@mlotz.ch>
 * Distributed under the terms of the MIT license.
 */
#ifndef USB_TABLET_PROTOCOL_HANDLER_H
#define USB_TABLET_PROTOCOL_HANDLER_H


#include <InterfaceDefs.h>

#include <keyboard_mouse_driver.h>
#include "ProtocolHandler.h"
#include "HIDFinger.h"


class HIDCollection;
class HIDReportItem;


#ifndef B_MAX_MOUSE_BUTTONS
#	define B_MAX_MOUSE_BUTTONS		8
#endif

#ifndef B_MAX_DIGITIZER_SWITCHES
	#define B_MAX_DIGITIZER_SWITCHES	5
#endif

class TabletProtocolHandler : public ProtocolHandler {
public:
								TabletProtocolHandler(HIDReport &report,
									HIDReportItem &xAxis,
									HIDReportItem &yAxis,
									bool displayDigitizer, HIDCollection& collection);

	static	void				AddHandlers(HIDDevice &device,
									HIDCollection &collection,
									ProtocolHandler *&handlerList);

	virtual	status_t			Control(uint32 *cookie, uint32 op, void *buffer,
									size_t length);

private:
			status_t			_ReadReport(touchscreen_movement& frame, uint32 *cookie);
			bool				_ReadContacts(touchscreen_movement& frame);

			HIDReport &			fReport;

			HIDReportItem &		fXAxis;
			HIDReportItem &		fYAxis;
			HIDReportItem *		fWheel;
			HIDReportItem *		fButtons[B_MAX_MOUSE_BUTTONS];
			HIDReportItem *		fSwitches[B_MAX_DIGITIZER_SWITCHES];

			HIDReportItem *		fPressure;
			HIDReportItem *		fInRange;
			HIDReportItem *		fTip;
			HIDReportItem *		fBarrelSwitch;
			HIDReportItem *		fEraser;
			HIDReportItem *		fXTilt;
			HIDReportItem *		fYTilt;

			uint32				fLastButtons;
			uint32				fLastSwitches;
			uint32				fClickCount;
			bigtime_t			fLastClickTime;
			bigtime_t			fClickSpeed;
			bool				fDisplayDigitizer;
			HIDFinger			fFingers[kMaxTouchscreenContacts];
			uint32				fFingerSlots = 0;
			HIDReportItem*		fContactCount = NULL;
			uint32				fRemaining = 0;
			uint32				fContactTotal = 0;
			touchscreen_contact	fContacts[kMaxTouchscreenContacts];
			touchscreen_contact	fPrimary = {};
};

#endif // USB_TABLET_PROTOCOL_HANDLER_H
