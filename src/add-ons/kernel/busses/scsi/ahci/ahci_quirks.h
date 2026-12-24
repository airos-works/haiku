/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _AHCI_QUIRKS_H
#define _AHCI_QUIRKS_H


#include <SupportDefs.h>


enum {
	AHCI_QUIRK_NO_NCQ			= 0x01,
	AHCI_QUIRK_NO_NCQ_ON_ATI	= 0x02,
	AHCI_QUIRK_NO_TRIM			= 0x04,
	AHCI_QUIRK_NO_LPM			= 0x08,
	AHCI_QUIRK_MAX_TRIM_128M	= 0x10,
};


uint32 ahci_drive_quirks(const char* model, const char* firmware);
bool ahci_controller_can_queue(uint16 vendorID, uint16 deviceID,
	uint32 driveQuirks);


#endif	// _AHCI_QUIRKS_H
