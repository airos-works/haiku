/*
 * Copyright 2026, Kevin Adams, kevinadams05@gmail.com.
 * Distributed under the terms of the MIT License.
 * SPDX-License-Identifier: MIT
 */

#include <sys/haiku-module.h>


HAIKU_FBSD_WLAN_DRIVER_GLUE(mediatekwifi, mwx, pci)
NO_HAIKU_FBSD_MII_DRIVER();
NO_HAIKU_REENABLE_INTERRUPTS();
HAIKU_DRIVER_REQUIREMENTS(OBSD_WLAN);
HAIKU_FIRMWARE_VERSION(0);
// The firmware comes as linux-firmware names (air/OS's
// mediatek_wifi_firmwares package, data/firmware/mediatekwifi), not
// as OpenBSD's mwx-firmware archive renames them.
HAIKU_FIRMWARE_NAME_MAP({
	{"mwx-mt7961_patch_mcu_1a_2_hdr", "WIFI_MT7961_patch_mcu_1a_2_hdr.bin"},
	{"mwx-mt7961_ram_code_1a", "WIFI_RAM_CODE_MT7961_1a.bin"},
	{"mwx-mt7961_patch_mcu_1_2_hdr", "WIFI_MT7961_patch_mcu_1_2_hdr.bin"},
	{"mwx-mt7961_ram_code_1", "WIFI_RAM_CODE_MT7961_1.bin"},
	{"mwx-mt7922_patch_mcu_1_1_hdr", "WIFI_MT7922_patch_mcu_1_1_hdr.bin"},
	{"mwx-mt7922_ram_code_1", "WIFI_RAM_CODE_MT7922_1.bin"},
	{"mwx-mt7925_patch_mcu_1_1_hdr", "WIFI_MT7925_PATCH_MCU_1_1_hdr.bin"},
	{"mwx-mt7925_ram_code_1_1", "WIFI_RAM_CODE_MT7925_1_1.bin"}
});


int
HAIKU_CHECK_DISABLE_INTERRUPTS(device_t dev)
{
	// Only MSI and MSI-X are used for now (see mwx_attach), so every
	// interrupt on our vector is ours. mwx_intr() masks and unmasks the
	// device itself.
	return 1;
}
