#pragma once

#include <PCI.h>


inline bool
IsSupportedGPU(const pci_info& info)
{
	// RM 570 takes Maxwell and newer. Leave older GPUs to nouveau_drm.
	return info.vendor_id == 0x10de && info.device_id >= 0x1340
		&& info.class_base == PCI_display
		&& (info.class_sub == PCI_vga || info.class_sub == PCI_3d);
}
