/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_ATCPHY_FDT_H
#define APPLE_ATCPHY_FDT_H


#include "apple_atcphy.h"


struct apple_atcphy;


/*!	The Type-C PHY of the DWC3 core at \a usbNode (its offset in gFDT): the
	node "phys" and "resets" name, "apple,t8103-atcphy" only, the four
	register blocks USB needs mapped (not the DisplayPort AUX channel's),
	its calibration lists read. Nothing is written.
	NULL (logged) if there is none or it cannot be used. \a trace logs
	every register the PHY writes.
*/
apple_atcphy* apple_atcphy_create(int usbNode, const char* name, bool trace);
void apple_atcphy_delete(apple_atcphy* atcphy);
AppleAtcPhy* apple_atcphy_get(apple_atcphy* atcphy);


#endif	// APPLE_ATCPHY_FDT_H
