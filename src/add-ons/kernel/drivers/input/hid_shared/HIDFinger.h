/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef HID_FINGER_H
#define HID_FINGER_H

#include "HIDCollection.h"
#include "HIDReportItem.h"
#include <usb/USB_hid.h>

struct HIDFinger {
	HIDReportItem* tip;
	HIDReportItem* confidence;
	HIDReportItem* id;
	HIDReportItem* x;
	HIDReportItem* y;
};


inline uint32
FindHIDFingers(HIDCollection& collection, HIDReport& report, HIDFinger* fingers,
	uint32 capacity)
{
	uint32 count = 0;
	for (uint32 i = 0; i < collection.CountChildren()
			&& count < capacity; i++) {
		HIDCollection* child = collection.ChildAt(i);
		if (child == NULL || child->UsagePage() != B_HID_USAGE_PAGE_DIGITIZER
			|| child->UsageID() != B_HID_UID_DIG_FINGER) {
			continue;
		}

		HIDFinger contact = {};
		for (uint32 j = 0; j < child->CountItems(); j++) {
			HIDReportItem* item = child->ItemAt(j);
			if (item == NULL || !item->HasData() || item->Report() != &report)
				continue;

			uint16 page = item->UsagePage();
			uint16 id = item->UsageID();
			if (page == B_HID_USAGE_PAGE_DIGITIZER
				&& id == B_HID_UID_DIG_TIP_SWITCH) {
				contact.tip = item;
			} else if (page == B_HID_USAGE_PAGE_DIGITIZER
				&& id == B_HID_UID_DIG_TOUCH_VALID) {
				contact.confidence = item;
			} else if (page == B_HID_USAGE_PAGE_DIGITIZER
				&& id == B_HID_UID_DIG_CONTACT_IDENTIFIER) {
				contact.id = item;
			} else if (page == B_HID_USAGE_PAGE_GENERIC_DESKTOP
				&& id == B_HID_UID_GD_X) {
				contact.x = item;
			} else if (page == B_HID_USAGE_PAGE_GENERIC_DESKTOP
				&& id == B_HID_UID_GD_Y) {
				contact.y = item;
			}
		}

		if (contact.tip == NULL || contact.x == NULL || contact.y == NULL)
			continue;

		fingers[count++] = contact;
	}
	return count;
}

#endif
