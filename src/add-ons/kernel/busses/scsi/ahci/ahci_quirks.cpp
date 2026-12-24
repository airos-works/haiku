/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Drives and controllers that announce something they cannot do. All of them
	are known from other operating systems; none was tested with this driver.
*/


#include "ahci_quirks.h"

#include <string.h>


#define PCI_VENDOR_VIA		0x1106
#define PCI_VENDOR_MARVELL	0x11ab
#define PCI_VENDOR_ATI		0x1002


static const struct drive_quirk {
	const char*	model;
	const char*	firmware;
	uint32		quirks;
} kDriveQuirks[] = {
	// lose commands, or answer them with the wrong data, when they are queued
	{ "WDC WD740ADFD-00", NULL, AHCI_QUIRK_NO_NCQ },
	{ "WDC WD740ADFD-00NLR1", NULL, AHCI_QUIRK_NO_NCQ },
	{ "FUJITSU MHT2060BH", NULL, AHCI_QUIRK_NO_NCQ },
	{ "Maxtor *", "BANC*", AHCI_QUIRK_NO_NCQ },
	{ "Maxtor 7V300F0", "VA111630", AHCI_QUIRK_NO_NCQ },
	{ "ST380817AS", "3.42", AHCI_QUIRK_NO_NCQ },
	{ "ST3160023AS", "3.42", AHCI_QUIRK_NO_NCQ },
	{ "OCZ CORE_SSD", "02.10104", AHCI_QUIRK_NO_NCQ },
	{ "HTS541060G9SA00", "MB3OC60D", AHCI_QUIRK_NO_NCQ },
	{ "HTS541080G9SA00", "MB4OC60D", AHCI_QUIRK_NO_NCQ },
	{ "HTS541010G9SA00", "MBZOC60D", AHCI_QUIRK_NO_NCQ },
	{ "C300-CTFDDAC128MAG", "0001", AHCI_QUIRK_NO_NCQ },

	// time out in FLUSH CACHE after queued commands
	{ "ST31500341AS", "SD1[5-9]", AHCI_QUIRK_NO_NCQ },
	{ "ST31000333AS", "SD1[5-9]", AHCI_QUIRK_NO_NCQ },
	{ "ST3640[36]23AS", "SD1[5-9]", AHCI_QUIRK_NO_NCQ },
	{ "ST3320[68]13AS", "SD1[5-9]", AHCI_QUIRK_NO_NCQ },

	// fail with queued commands behind an ATI/AMD controller only
	{ "Samsung SSD 860*", NULL, AHCI_QUIRK_NO_NCQ_ON_ATI },
	{ "Samsung SSD 870*", NULL, AHCI_QUIRK_NO_NCQ_ON_ATI },
	{ "SAMSUNG*MZ7LH*", NULL, AHCI_QUIRK_NO_NCQ_ON_ATI },

	// lose data that was not trimmed
	{ "SuperSSpeed S238*", NULL, AHCI_QUIRK_NO_TRIM },
	{ "M88V29*", NULL, AHCI_QUIRK_NO_TRIM },

	// lock up when one command trims more than 128 MiB
	{ "SanDisk SD[789]*", NULL, AHCI_QUIRK_MAX_TRIM_128M },

	// do not come back from a link power state, or lose data
	{ "ST1000LM024 HN-M101MBB", NULL, AHCI_QUIRK_NO_LPM },
	{ "CT*0BX*00SSD1", NULL, AHCI_QUIRK_NO_LPM },
	{ "Crucial_CT512MX100*", NULL, AHCI_QUIRK_NO_LPM },
	{ "Crucial_CT480M500*", NULL, AHCI_QUIRK_NO_LPM },
	{ "Crucial_CT960M500*", NULL, AHCI_QUIRK_NO_LPM },
	{ "R3SL240G", NULL, AHCI_QUIRK_NO_LPM },
	{ "Apacer AS340*", NULL, AHCI_QUIRK_NO_LPM },
	{ "SAMSUNG MZMPC128HBFU-000MV", "CXM14M1Q", AHCI_QUIRK_NO_LPM },
	{ "SAMSUNG SSD PM830 mSATA *", "CXM13D1Q", AHCI_QUIRK_NO_LPM },
	{ "SAMSUNG MZ7TD256HAFV-000L9", NULL, AHCI_QUIRK_NO_LPM },
	{ "SAMSUNG MZ7TE512HMHP-000L1", "EXT06L0Q", AHCI_QUIRK_NO_LPM },
};


/*!	Whether \a string matches \a pattern, in which "*" is any number of
	characters, and "[a-c]" or "[abc]" one of those.
*/
static bool
matches(const char* pattern, const char* string)
{
	for (; *pattern != '\0'; pattern++) {
		if (*pattern == '*') {
			do {
				if (matches(pattern + 1, string))
					return true;
			} while (*string++ != '\0');
			return false;
		}

		if (*string == '\0')
			return false;

		if (*pattern == '[') {
			bool found = false;
			for (pattern++; *pattern != ']' && *pattern != '\0'; pattern++) {
				if (pattern[1] == '-') {
					if (*string >= pattern[0] && *string <= pattern[2])
						found = true;
					pattern += 2;
				} else if (*string == *pattern)
					found = true;
			}
			if (!found)
				return false;
		} else if (*pattern != *string)
			return false;

		string++;
	}

	return *string == '\0';
}


/*!	Returns the AHCI_QUIRK_* flags of the drive; the names are those from its
	IDENTIFY DEVICE data, without the padding.
*/
uint32
ahci_drive_quirks(const char* model, const char* firmware)
{
	uint32 quirks = 0;
	for (size_t i = 0; i < B_COUNT_OF(kDriveQuirks); i++) {
		const drive_quirk& quirk = kDriveQuirks[i];
		if (matches(quirk.model, model) && (quirk.firmware == NULL
				|| matches(quirk.firmware, firmware)))
			quirks |= quirk.quirks;
	}
	return quirks;
}


/*!	Whether a controller that announces native command queuing can do it with
	a drive with the given \a driveQuirks.
*/
bool
ahci_controller_can_queue(uint16 vendorID, uint16 deviceID, uint32 driveQuirks)
{
	if ((driveQuirks & AHCI_QUIRK_NO_NCQ) != 0)
		return false;

	switch (vendorID) {
		case PCI_VENDOR_VIA:
			// VT8251
			return deviceID != 0x3349 && deviceID != 0x6287;
		case PCI_VENDOR_MARVELL:
			// 88SE6121, 88SE6145
			return deviceID != 0x6121 && deviceID != 0x6145;
		case PCI_VENDOR_ATI:
			return (driveQuirks & AHCI_QUIRK_NO_NCQ_ON_ATI) == 0;
	}

	return true;
}
