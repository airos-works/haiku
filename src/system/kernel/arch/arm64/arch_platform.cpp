/*
 * Copyright 2019-2022 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#include <KernelExport.h>
#include <arch/platform.h>
#include <boot/kernel_args.h>
#include <boot_item.h>
#include <frame_buffer_console.h>
#include <safemode.h>
#include <timer.h>
#include <vm/vm.h>
#include <arch/vm.h>

extern "C" {
#include <libfdt.h>
}


void *gFDT = NULL;

static void init_lab_watchdog(bool startTimer);
static void init_posted_device_memory();
static void init_frame_buffer_panel();
phys_addr_t sACPIRootPointer = 0;


status_t
arch_platform_init(struct kernel_args *kernelArgs)
{
	gFDT = kernelArgs->arch_args.fdt;
	return B_OK;
}


// Like Linux, use the device tree when the firmware offers both a complete
// one and ACPI tables: the Qualcomm UEFI of the Radxa Dragon Q8B has ACPI
// tables for Windows whose devices need vendor drivers, and probing their
// PCI segments without the platform's power management stops the machine.
// The "prefer_acpi" safe mode setting keeps ACPI.
static bool
use_acpi(struct kernel_args *kernelArgs)
{
	if (!kernelArgs->arch_args.acpi_root)
		return false;
	if (gFDT == NULL || get_safemode_boolean_early(kernelArgs, "prefer_acpi", false))
		return true;
	return fdt_path_offset(gFDT, "/cpus") < 0
		|| fdt_getprop(gFDT, 0, "compatible", NULL) == NULL;
}


status_t
arch_platform_init_post_vm(struct kernel_args *kernelArgs)
{
	if (use_acpi(kernelArgs)) {
		sACPIRootPointer = kernelArgs->arch_args.acpi_root.Get();
		add_boot_item("ACPI_ROOT_POINTER", &sACPIRootPointer, sizeof(sACPIRootPointer));
	}

	// the loader's lab watchdog: the time until the timer runs is long
	init_lab_watchdog(false);
	init_posted_device_memory();
	init_frame_buffer_panel();
	return B_OK;
}


/*!	A frame buffer the firmware set up has no EDID to tell how large its
	pixels are. A device tree can: the "simple-framebuffer" node names its
	panel, whose node has the size ("width-mm", "height-mm"). The frame
	buffer driver passes it on as the monitor's size, from which the
	app_server picks a scale to start with (a panel of over 200 dots per
	inch, as an iMac's, is drawn at 200 %).
*/
static void
init_frame_buffer_panel()
{
	static frame_buffer_panel_boot_info sPanel;

	if (gFDT == NULL || fdt_check_header(gFDT) != 0)
		return;

	int node = -1;
	while ((node = fdt_node_offset_by_compatible(gFDT, node,
			"simple-framebuffer")) >= 0) {
		int length;
		const fdt32_t* phandle = (const fdt32_t*)fdt_getprop(gFDT, node,
			"panel", &length);
		if (phandle == NULL || length != 4)
			continue;
		int panel = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(*phandle));
		if (panel < 0)
			continue;
		const fdt32_t* width = (const fdt32_t*)fdt_getprop(gFDT, panel,
			"width-mm", &length);
		if (width == NULL || length != 4)
			continue;
		const fdt32_t* height = (const fdt32_t*)fdt_getprop(gFDT, panel,
			"height-mm", &length);
		if (height == NULL || length != 4)
			continue;

		sPanel.width_mm = fdt32_to_cpu(*width);
		sPanel.height_mm = fdt32_to_cpu(*height);
		if (sPanel.width_mm == 0 || sPanel.height_mm == 0)
			continue;
		dprintf("frame buffer: the panel is %" B_PRIu32 " x %" B_PRIu32
			" mm\n", sPanel.width_mm, sPanel.height_mm);
		add_boot_item(FRAME_BUFFER_PANEL_BOOT_INFO, &sPanel, sizeof(sPanel));
		return;
	}
}


/*!	Apple Silicon: the registers of the SoC take non-posted writes only
	(their bus is marked "nonposted-mmio"), the device memory behind the PCIe
	host bridge posted writes only. The bridge's "ranges" name that memory.
*/
static void
init_posted_device_memory()
{
	if (gFDT == NULL || fdt_check_header(gFDT) != 0
		|| fdt_node_check_compatible(gFDT, 0, "apple,arm-platform") != 0) {
		return;
	}

	int node = -1;
	while ((node = fdt_node_offset_by_compatible(gFDT, node, "apple,pcie"))
			>= 0) {
		int parent = fdt_parent_offset(gFDT, node);
		int length;
		const fdt32_t* cells = parent < 0 ? NULL
			: (const fdt32_t*)fdt_getprop(gFDT, parent, "#address-cells",
				&length);
		int parentCells = cells != NULL && length == 4
			? fdt32_to_cpu(*cells) : 2;
		const fdt32_t* ranges = (const fdt32_t*)fdt_getprop(gFDT, node,
			"ranges", &length);
		// <flags, PCI address (2 cells), CPU address, size (2 cells)>
		int entryCells = 3 + parentCells + 2;
		if (ranges == NULL || parentCells < 1 || parentCells > 2)
			continue;
		for (int i = 0; i + entryCells <= length / 4; i += entryCells) {
			uint64 base = 0;
			for (int j = 0; j < parentCells; j++)
				base = base << 32 | fdt32_to_cpu(ranges[i + 3 + j]);
			uint64 size = (uint64)fdt32_to_cpu(ranges[i + 3 + parentCells])
				<< 32 | fdt32_to_cpu(ranges[i + 4 + parentCells]);
			arm64_add_posted_mmio_range(base, size);
		}
	}
}


// The Raspberry Pi loader's lab watchdog ("airos.watchdog" in cmdline.txt):
// the BCM2835-style power manager restarts the board unless its counter is
// reloaded within 15 s. A timer interrupt does that for as long as the
// kernel runs; a kernel that stops taking interrupts gets restarted.
#define PM_PASSWORD		0x5a000000
#define PM_WDOG			0x24
#define PM_WDOG_TIMEOUT	(15 << 16)

static volatile uint32* sWatchdog;
static timer sWatchdogTimer;


static int32
pet_watchdog(timer*)
{
	sWatchdog[PM_WDOG / 4] = PM_PASSWORD | PM_WDOG_TIMEOUT;
	return B_HANDLED_INTERRUPT;
}


static void
init_lab_watchdog(bool startTimer)
{
	if (sWatchdog != NULL) {
		pet_watchdog(NULL);
		if (startTimer)
			add_timer(&sWatchdogTimer, &pet_watchdog, 1000000, B_PERIODIC_TIMER);
		return;
	}

	int chosen = gFDT != NULL ? fdt_path_offset(gFDT, "/chosen") : -1;
	int length;
	const void* property = chosen >= 0
		? fdt_getprop(gFDT, chosen, "airos,watchdog", &length) : NULL;
	if (property == NULL || length != 8)
		return;

	phys_addr_t base = fdt64_to_cpu(*(const fdt64_t*)property);
	void* address;
	area_id area = map_physical_memory("lab watchdog", base, B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&address);
	if (area < 0)
		return;

	sWatchdog = (volatile uint32*)address;
	pet_watchdog(NULL);
	if (startTimer)
		add_timer(&sWatchdogTimer, &pet_watchdog, 1000000, B_PERIODIC_TIMER);
	dprintf("lab watchdog at %#" B_PRIxPHYSADDR ": the board restarts if "
		"the kernel stops for 15 s\n", base);
}


status_t
arch_platform_init_post_thread(struct kernel_args *kernelArgs)
{
	init_lab_watchdog(true);
	return B_OK;
}
