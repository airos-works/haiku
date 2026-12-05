/*
 * Copyright 2013 Stephan Aßmus <superstippi@gmx.de>
 * Copyright 2010-2011 Enrique Medina Gremaldos <quiqueiii@gmail.com>
 * Copyright 2008-2011 Michael Lotz <mmlr@mlotz.ch>
 * Distributed under the terms of the MIT license.
 */


//!	Driver for USB Human Interface Devices.


#include "Driver.h"
#include "TabletProtocolHandler.h"

#include "HIDCollection.h"
#include "HIDDevice.h"
#include "HIDReport.h"
#include "HIDReportItem.h"

#include <new>
#include <kernel.h>
#include <string.h>
#include <usb/USB_hid.h>

#include <keyboard_mouse_driver.h>


TabletProtocolHandler::TabletProtocolHandler(HIDReport &report,
	HIDReportItem &xAxis, HIDReportItem &yAxis, bool displayDigitizer,
	HIDCollection& collection)
	:
	ProtocolHandler(report.Device(), "input/tablet/" DEVICE_PATH_SUFFIX "/",
		0),
	fReport(report),

	fXAxis(xAxis),
	fYAxis(yAxis),
	fWheel(NULL),

	fPressure(NULL),
	fInRange(NULL),
	fXTilt(NULL),
	fYTilt(NULL),

	fLastButtons(0),
	fLastSwitches(0),
	fClickCount(0),
	fLastClickTime(0),
	fClickSpeed(250000),
	fDisplayDigitizer(displayDigitizer)
{
	if (collection.UsagePage() == B_HID_USAGE_PAGE_DIGITIZER
		&& collection.UsageID() == B_HID_UID_DIG_TOUCH_SCREEN) {
		fFingerSlots = FindHIDFingers(collection, report, fFingers, kMaxTouchscreenContacts);
		// A pen or a single-touch digitizer keeps its original report path.
		if (fFingerSlots > 0 && fFingers[0].id == NULL && fFingerSlots == 1)
			fFingerSlots = 0;
		fContactCount = report.FindItem(B_HID_USAGE_PAGE_DIGITIZER,
			B_HID_UID_DIG_CONTACT_COUNT);
	}
	memset(fButtons, 0, sizeof(fButtons));
	memset(fSwitches, 0, sizeof(fSwitches));
	uint32 buttonCount = 0;
	uint32 switchCount = 0;

	for (uint32 i = 0; i < report.CountItems(); i++) {
		HIDReportItem *item = report.ItemAt(i);
		if (!item->HasData())
			continue;

		if (item->UsagePage() == B_HID_USAGE_PAGE_BUTTON
			&& item->UsageID() - 1 < B_MAX_MOUSE_BUTTONS && buttonCount < B_MAX_MOUSE_BUTTONS) {
			fButtons[buttonCount++] = item;
		}

		if (item->UsagePage() == B_HID_USAGE_PAGE_DIGITIZER
			&& item->UsageID() >= B_HID_UID_DIG_TIP_SWITCH
			&& item->UsageID() <= B_HID_UID_DIG_TABLET_PICK && switchCount < B_MAX_DIGITIZER_SWITCHES) {
			fSwitches[switchCount++] = item;
		}
	}


	fWheel = report.FindItem(B_HID_USAGE_PAGE_GENERIC_DESKTOP,
		B_HID_UID_GD_WHEEL);

	fPressure = report.FindItem(B_HID_USAGE_PAGE_DIGITIZER,
		B_HID_UID_DIG_TIP_PRESSURE);

	fInRange = report.FindItem(B_HID_USAGE_PAGE_DIGITIZER,
		B_HID_UID_DIG_IN_RANGE);

	fXTilt = report.FindItem(B_HID_USAGE_PAGE_DIGITIZER,
		B_HID_UID_DIG_X_TILT);

	fYTilt = report.FindItem(B_HID_USAGE_PAGE_DIGITIZER,
		B_HID_UID_DIG_Y_TILT);

	TRACE("tablet device with %" B_PRIu32 " buttons, %" B_PRIu32 " switches,"
		"%spressure, and %stilt\n",
		buttonCount,
		switchCount,
		fPressure == NULL ? "no " : "",
		fXTilt == NULL && fYTilt == NULL ? "no " : "");

	TRACE("report id: %u\n", report.ID());
}


/*!	Whether the device has a touch screen or the pen of a display among its
	application collections.
*/
static bool
has_display_digitizer(HIDDevice &device)
{
	HIDCollection *root = device.Parser().RootCollection();
	if (root == NULL)
		return false;
	uint32 count = root->CountChildrenFlat(COLLECTION_APPLICATION);
	for (uint32 i = 0; i < count; i++) {
		HIDCollection *collection = root->ChildAtFlat(COLLECTION_APPLICATION,
			i);
		if (collection != NULL
			&& collection->UsagePage() == B_HID_USAGE_PAGE_DIGITIZER
			&& (collection->UsageID() == B_HID_UID_DIG_TOUCH_SCREEN
				|| collection->UsageID() == B_HID_UID_DIG_PEN)) {
			return true;
		}
	}
	return false;
}


void
TabletProtocolHandler::AddHandlers(HIDDevice &device, HIDCollection &collection,
	ProtocolHandler *&handlerList)
{
	bool supported = false;
	// A touch screen and a pen are digitizers built into a display (the
	// "Pen" of the usage tables is one "integrated with a display"); what
	// they report are places on that display. A "Digitizer" is a tablet on
	// the desk.
	bool displayDigitizer = false;
	switch (collection.UsagePage()) {
		case B_HID_USAGE_PAGE_GENERIC_DESKTOP:
		{
			switch (collection.UsageID()) {
				case B_HID_UID_GD_MOUSE:
				case B_HID_UID_GD_POINTER:
					// NOTE: Maybe it is supported if X-axis and Y-axis are
					// absolute. This is determined below by scanning the
					// report items for absolute X and Y axis.
					supported = true;
					// A touch screen's own absolute "mouse" (what Windows'
					// touch screens report in until they are switched to
					// their multi-touch mode) is on the display too.
					displayDigitizer = has_display_digitizer(device);
					break;
			}

			break;
		}

		case B_HID_USAGE_PAGE_DIGITIZER:
		{
			switch (collection.UsageID()) {
				case B_HID_UID_DIG_PEN:
				case B_HID_UID_DIG_TOUCH_SCREEN:
					displayDigitizer = true;
					// fall through
				case B_HID_UID_DIG_DIGITIZER:
				case B_HID_UID_DIG_LIGHT_PEN:
				case B_HID_UID_DIG_TOUCH_PAD:
				case B_HID_UID_DIG_WHITE_BOARD:
					TRACE("found tablet/digitizer\n");
					supported = true;
					break;
			}

			break;
		}
	}

	if (!supported) {
		TRACE("collection not a tablet/digitizer\n");
		return;
	}

	HIDParser &parser = device.Parser();
	uint32 maxReportCount = parser.CountReports(HID_REPORT_TYPE_INPUT);
	if (maxReportCount == 0)
		return;

	uint32 inputReportCount = 0;
	HIDReport *inputReports[maxReportCount];
	collection.BuildReportList(HID_REPORT_TYPE_INPUT, inputReports,
		inputReportCount);

	for (uint32 i = 0; i < inputReportCount; i++) {
		HIDReport *inputReport = inputReports[i];

		// try to find at least an absolute x and y axis
		HIDReportItem *xAxis = inputReport->FindItem(
			B_HID_USAGE_PAGE_GENERIC_DESKTOP, B_HID_UID_GD_X);
		if (xAxis == NULL || xAxis->Relative())
			continue;

		HIDReportItem *yAxis = inputReport->FindItem(
			B_HID_USAGE_PAGE_GENERIC_DESKTOP, B_HID_UID_GD_Y);
		if (yAxis == NULL || yAxis->Relative())
			continue;

		ProtocolHandler *newHandler = new(std::nothrow) TabletProtocolHandler(
			*inputReport, *xAxis, *yAxis, displayDigitizer, collection);
		if (newHandler == NULL) {
			TRACE("failed to allocated tablet protocol handler\n");
			continue;
		}

		newHandler->SetNextHandler(handlerList);
		handlerList = newHandler;
	}
}


status_t
TabletProtocolHandler::Control(uint32 *cookie, uint32 op, void *buffer,
	size_t length)
{
	switch (op) {

		case B_GET_DEVICE_NAME:
		{
			const char name[] = DEVICE_NAME" Tablet";
			return IOGetDeviceName(name,buffer,length);
		}

		case MS_READ_TOUCHSCREEN:
			if (fFingerSlots == 0)
				return B_NOT_SUPPORTED;
			if (buffer == NULL && length == 0)
				return B_OK;
			// fall through
		case MS_READ:
		{
			size_t size = op == MS_READ ? sizeof(tablet_movement) : sizeof(touchscreen_movement);
			if (length < size)
				return B_BUFFER_OVERFLOW;
			touchscreen_movement frame = {};
			status_t result;
			do {
				result = _ReadReport(frame, cookie);
			} while (result == B_BUSY);
			if (result != B_OK)
				return result;
			if (!IS_USER_ADDRESS(buffer) || user_memcpy(buffer, &frame, size) != B_OK)
				return B_BAD_ADDRESS;
			return B_OK;
		}

		case MS_NUM_EVENTS:
		{
			if (fReport.Device()->IsRemoved())
				return B_DEV_NOT_READY;

			// we are always on demand, so 0 queued events
			return 0;
		}

		case MS_IS_DISPLAY_DIGITIZER:
			return fDisplayDigitizer ? B_OK : B_ENTRY_NOT_FOUND;

		case MS_SET_CLICKSPEED:
				if (!IS_USER_ADDRESS(buffer)
					|| user_memcpy(&fClickSpeed, buffer, sizeof(bigtime_t))
						!= B_OK) {
					return B_BAD_ADDRESS;
				}

				return B_OK;
	}

	return B_ERROR;
}


status_t
TabletProtocolHandler::_ReadReport(touchscreen_movement& frame, uint32 *cookie)
{
	status_t result = fReport.WaitForReport(B_INFINITE_TIMEOUT);
	if (result != B_OK) {
		if (fReport.Device()->IsRemoved()) {
			TRACE("device has been removed\n");
			return B_DEV_NOT_READY;
		}

		if (result == B_INTERRUPTED)
			return result;
		if ((*cookie & PROTOCOL_HANDLER_COOKIE_FLAG_CLOSED) != 0)
			return B_FILE_ERROR;

		if (result != B_BUSY) {
			// "busy" happens when other reports come in on the same input as ours
			TRACE_ALWAYS("error waiting for report: %s\n", strerror(result));
		}

		// signal that we simply want to try again
		return B_BUSY;
	}

	float axisAbsoluteData[2];
	axisAbsoluteData[0] = 0.0f;
	axisAbsoluteData[1] = 0.0f;

	if (fXAxis.Extract() == B_OK && fXAxis.Valid())
		axisAbsoluteData[0] = fXAxis.ScaledFloatData();

	if (fYAxis.Extract() == B_OK && fYAxis.Valid())
		axisAbsoluteData[1] = fYAxis.ScaledFloatData();

	uint32 wheelData = 0;
	if (fWheel != NULL && fWheel->Extract() == B_OK && fWheel->Valid())
		wheelData = fWheel->Data();

	uint32 buttons = 0;
	for (uint32 i = 0; i < B_MAX_MOUSE_BUTTONS; i++) {
		HIDReportItem *button = fButtons[i];
		if (button == NULL)
			break;

		if (button->Extract() == B_OK && button->Valid())
			buttons |= (button->Data() & 1) << (button->UsageID() - 1);
	}

	uint32 switches = 0;
	for (uint32 i = 0; i < B_MAX_DIGITIZER_SWITCHES; i++) {
		HIDReportItem *dswitch = fSwitches[i];
		if (dswitch == NULL)
			break;

		if (dswitch->Extract() == B_OK && dswitch->Valid())
			switches |= (dswitch->Data() & 1) << (dswitch->UsageID()
				- B_HID_UID_DIG_TIP_SWITCH);
	}

	float pressure = 1.0f;
	if (fPressure != NULL && fPressure->Extract() == B_OK
		&& fPressure->Valid()) {
		pressure = fPressure->ScaledFloatData();
	}

	float xTilt = 0.0f;
	if (fXTilt != NULL && fXTilt->Extract() == B_OK && fXTilt->Valid())
		xTilt = fXTilt->ScaledFloatData();

	float yTilt = 0.0f;
	if (fYTilt != NULL && fYTilt->Extract() == B_OK && fYTilt->Valid())
		yTilt = fYTilt->ScaledFloatData();

	bool inRange = true;
	if (fInRange != NULL && fInRange->Extract() == B_OK && fInRange->Valid())
		inRange = ((fInRange->Data() & 1) != 0);

	if (fFingerSlots > 0) {
		if (!_ReadContacts(frame)) {
			fReport.DoneProcessing();
			return B_BUSY;
		}
		if (frame.count > 0) {
			uint32 index = 0;
			while (index < frame.count && frame.contacts[index].id != fPrimary.id)
				index++;
			fPrimary = frame.contacts[index < frame.count ? index : 0];
		}
		axisAbsoluteData[0] = fPrimary.x;
		axisAbsoluteData[1] = fPrimary.y;
		inRange = true;
		switches = frame.count > 0 ? B_TIP_SWITCH : 0;
	}
	fReport.DoneProcessing();
	TRACE("got tablet report\n");

	int32 clicks = 0;
	bigtime_t timestamp = system_time();
	if (buttons != 0) {
		if (fLastButtons == 0) {
			if (fLastClickTime + fClickSpeed > timestamp)
				fClickCount++;
			else
				fClickCount = 1;
		}

		fLastClickTime = timestamp;
		clicks = fClickCount;
	}

	fLastButtons = buttons;

	if (switches != 0) {
		// The tip touching down is a click too (a finger's tap on a touch
		// screen, which has no buttons): counted, so that a double tap
		// opens what a double click does.
		if (fLastSwitches == 0 && buttons == 0) {
			if (fLastClickTime + fClickSpeed > timestamp)
				fClickCount++;
			else
				fClickCount = 1;
		}
		if (buttons == 0) {
			fLastClickTime = timestamp;
			clicks = fClickCount;
		}
	}

	fLastSwitches = switches;

	tablet_movement* info = &frame.pointer;
	memset(info, 0, sizeof(tablet_movement));

	info->xpos = axisAbsoluteData[0];
	info->ypos = axisAbsoluteData[1];
	info->has_contact = inRange;
	info->pressure = pressure;
	info->tilt_x = xTilt;
	info->tilt_y = yTilt;

	info->switches = switches;
	info->buttons = buttons;
	info->clicks = clicks;
	info->timestamp = timestamp;
	info->wheel_ydelta = -wheelData;

	return B_OK;
}

// A hybrid report starts a frame with a nonzero total and sends any
// remaining slots in reports with a zero count. Tip-up slots count towards
// that total, but do not belong in the snapshot of active contacts.
bool
TabletProtocolHandler::_ReadContacts(touchscreen_movement& frame)
{
	uint32 count = 0;
	if (fContactCount != NULL && fContactCount->Extract() == B_OK && fContactCount->Valid())
		count = fContactCount->Data();
	if (count != 0 || fRemaining == 0) {
		fContactTotal = 0;
		fRemaining = fContactCount == NULL ? fFingerSlots : count;
	}
	uint32 slots = min_c(fRemaining, fFingerSlots);
	for (uint32 i = 0; i < slots && fContactTotal < kMaxTouchscreenContacts; i++) {
		HIDFinger& finger = fFingers[i];
		if (finger.tip->Extract() != B_OK || !finger.tip->Valid() || !finger.tip->Data()
			|| finger.x->Extract() != B_OK || !finger.x->Valid()
			|| finger.y->Extract() != B_OK || !finger.y->Valid())
			continue;
		if (finger.confidence != NULL && finger.confidence->Extract() == B_OK
			&& finger.confidence->Valid() && !finger.confidence->Data())
			continue;
		uint32 id = i;
		if (finger.id != NULL) {
			if (finger.id->Extract() != B_OK || !finger.id->Valid())
				continue;
			id = finger.id->Data();
		}
		bool duplicate = false;
		for (uint32 j = 0; j < fContactTotal; j++)
			duplicate |= fContacts[j].id == id;
		if (!duplicate) {
			fContacts[fContactTotal++] = { id, finger.x->ScaledFloatData(),
				finger.y->ScaledFloatData() };
		}
	}
	fRemaining -= slots;
	if (fRemaining != 0)
		return false;
	frame.count = fContactTotal;
	memcpy(frame.contacts, fContacts, frame.count * sizeof(touchscreen_contact));
	return true;
}
