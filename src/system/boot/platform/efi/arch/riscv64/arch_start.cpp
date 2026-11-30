/*
 * Copyright 2019-2022 Haiku, Inc. All rights reserved.
 * Released under the terms of the MIT License.
 */


// From Beacon-OS: restore the StarFive JH7110 display after ExitBootServices
// (only runs when the loader found a JH7110, see arch_dtb.cpp). Beacon-OS
// then replays the DC8200 programming sequence of the vendor U-Boot
// (GPL-2.0+) as well; that block is left out here, the boot loader is MIT.
#define BEACON_JH7110_DISPLAY_RESTORE 1
#include <boot/platform.h>
#include <boot/stage2.h>
#include <boot/stdio.h>
#include <boot/platform/generic/video.h>
#include <string.h>

#include <arch_cpu_defs.h>

#include "arch_traps.h"
#include "efi_platform.h"

extern "C" void beacon_flush_display_range(addr_t start, size_t size);
#include "generic_mmu.h"
#include "mmu.h"
#include "serial.h"
#include "smp.h"


// From entry.S
extern "C" void arch_enter_kernel(uint64 satp, addr_t kernelArgs,
	addr_t kernelEntry, addr_t kernelStackTop);

// From arch_mmu.cpp
extern void arch_mmu_post_efi_setup(size_t memoryMapSize,
	efi_memory_descriptor *memoryMap, size_t descriptorSize,
	uint32_t descriptorVersion);

extern uint64_t arch_mmu_generate_post_efi_page_tables(size_t memoryMapSize,
	efi_memory_descriptor *memoryMap, size_t descriptorSize,
	uint32_t descriptorVersion);


#include <arch/riscv64/arch_uart_sifive.h>


void
arch_convert_kernel_args(void)
{
	fix_address(gKernelArgs.arch_args.fdt);
}


#ifdef BEACON_JH7110_DISPLAY_RESTORE
// Beacon experiment (MIT, own code): StarFive vendor U-Boot powers off the
// VOUT domain and resets the display/HDMI when ExitBootServices removes its
// devices. Snapshot the display-related register blocks while U-Boot still
// drives the screen, then power VOUT back on and write back only the
// registers whose value changed. Stopgap until a real DC8200/HDMI driver.
struct beacon_reg_block {
	const char*	name;
	uint64		base;
	uint32		words;
	uint32		saved[2560];
};

static beacon_reg_block sBeaconBlocks[] = {
	{"syscrg", 0x13020000, 0x320 / 4, {}},
	{"voutcrg", 0x295c0000, 0x100 / 4, {}},
	{"dc8200", 0x29400000, 0x2800 / 4, {}},
	{"hdmi", 0x29590000, 0x800 / 4, {}},
};
static const uint64 kPmu = 0x17030000;
static const uint32 kPdVout = 1u << 4;
static uint32 sBeaconPowerMode = 0;


static void
beacon_display_snapshot()
{
	sBeaconPowerMode = *(volatile uint32*)(kPmu + 0x80);
	for (auto& b : sBeaconBlocks) {
		for (uint32 i = 0; i < b.words; i++)
			b.saved[i] = ((volatile uint32*)b.base)[i];
	}
}


static void
beacon_display_restore()
{
	uint32 mode = *(volatile uint32*)(kPmu + 0x80);
	dprintf("BEACON-DISP: PMU power mode before %#x, now %#x\n",
		(unsigned)sBeaconPowerMode, (unsigned)mode);
	if ((sBeaconPowerMode & kPdVout) != 0 && (mode & kPdVout) == 0) {
		*(volatile uint32*)(kPmu + 0x0c) = kPdVout;
		*(volatile uint32*)(kPmu + 0x44) = 0xff;
		*(volatile uint32*)(kPmu + 0x44) = 0x05;
		*(volatile uint32*)(kPmu + 0x44) = 0x50;
		for (int i = 0; i < 1000000; i++) {
			if ((*(volatile uint32*)(kPmu + 0x80) & kPdVout) != 0)
				break;
		}
		dprintf("BEACON-DISP: VOUT power on -> mode %#x\n",
			(unsigned)*(volatile uint32*)(kPmu + 0x80));
	}
	for (auto& b : sBeaconBlocks) {
		// two passes: the DC/HDMI latch some settings only once others are set
		for (int pass = 0; pass < 2; pass++) {
			uint32 changed = 0;
			for (uint32 i = 0; i < b.words; i++) {
				volatile uint32* r = (volatile uint32*)b.base + i;
				uint32 now = *r;
				if (now != b.saved[i]) {
					if (pass == 0 && changed < 12) {
						dprintf("BEACON-DISP: %s +%#x: %#x -> %#x\n", b.name,
							(unsigned)(i * 4), (unsigned)now,
							(unsigned)b.saved[i]);
					}
					*r = b.saved[i];
					changed++;
				}
			}
			dprintf("BEACON-DISP: %s pass %d: %u registers rewritten\n",
				b.name, pass, (unsigned)changed);
		}
	}
}
#endif


void
arch_start_kernel(addr_t kernelEntry)
{
	// Allocate virtual memory for kernel args
	struct kernel_args *kernelArgs = NULL;
	if (platform_allocate_region((void **)&kernelArgs,
			sizeof(struct kernel_args), 0) != B_OK)
		panic("Failed to allocate kernel args.");

	addr_t virtKernelArgs;
	platform_bootloader_address_to_kernel_address((void*)kernelArgs,
		&virtKernelArgs);

	// EFI assumed to be SBI booted
	gKernelArgs.arch_args.machine_platform = kPlatformSbi;

	// Prepare to exit EFI boot services.
	// Read the memory map.
	// First call is to determine the buffer size.
	size_t memoryMapSize = 0;
	efi_memory_descriptor dummy;
	size_t mapKey;
	size_t descriptorSize;
	uint32_t descriptorVersion;
	if (kBootServices->GetMemoryMap(&memoryMapSize, &dummy, &mapKey,
			&descriptorSize, &descriptorVersion) != EFI_BUFFER_TOO_SMALL) {
		panic("Unable to determine size of system memory map");
	}

	// Allocate a buffer twice as large as needed just in case it gets bigger
	// between calls to ExitBootServices.
	size_t actualMemoryMapSize = memoryMapSize * 2;
	efi_memory_descriptor *memoryMap
		= (efi_memory_descriptor *)kernel_args_malloc(actualMemoryMapSize, 8);

	if (memoryMap == NULL)
		panic("Unable to allocate memory map.");

	// Read (and print) the memory map.
	memoryMapSize = actualMemoryMapSize;
	if (kBootServices->GetMemoryMap(&memoryMapSize, memoryMap, &mapKey,
			&descriptorSize, &descriptorVersion) != EFI_SUCCESS) {
		panic("Unable to fetch system memory map.");
	}

	addr_t addr = (addr_t)memoryMap;
	dprintf("System provided memory map:\n");
	for (size_t i = 0; i < memoryMapSize / descriptorSize; ++i) {
		efi_memory_descriptor *entry
			= (efi_memory_descriptor *)(addr + i * descriptorSize);
		dprintf("  phys: 0x%08" PRIx64 "-0x%08" PRIx64
			", virt: 0x%08" PRIx64 "-0x%08" PRIx64
			", type: %s (%#x), attr: %#" PRIx64 "\n",
			entry->PhysicalStart,
			entry->PhysicalStart + entry->NumberOfPages * B_PAGE_SIZE,
			entry->VirtualStart,
			entry->VirtualStart + entry->NumberOfPages * B_PAGE_SIZE,
			memory_region_type_str(entry->Type), entry->Type,
			entry->Attribute);
	}

	// Generate page tables for use after ExitBootServices.
	uint64_t satp = arch_mmu_generate_post_efi_page_tables(
		memoryMapSize, memoryMap, descriptorSize, descriptorVersion);
	dprintf("SATP: 0x%016" B_PRIx64 "\n", satp);

	// Attempt to fetch the memory map and exit boot services.
	// This needs to be done in a loop, as ExitBootServices can change the
	// memory map.
	// Even better: Only GetMemoryMap and ExitBootServices can be called after
	// the first call to ExitBootServices, as the firmware is permitted to
	// partially exit. This is why twice as much space was allocated for the
	// memory map, as it's impossible to allocate more now.
	// A changing memory map shouldn't affect the generated page tables, as
	// they only needed to know about the maximum address, not any specific
	// entry.

#ifdef BEACON_JH7110_DISPLAY_RESTORE
	if (gKernelArgs.arch_args.ccache.size != 0)
		beacon_display_snapshot();
#endif
	// Beacon: last chance to push firmware-written (cached) frame buffer
	// lines out of L2 before the kernel draws through the uncached alias.
	if (gKernelArgs.frame_buffer.enabled)
		beacon_flush_display_range(gKernelArgs.frame_buffer.physical_buffer.start,
			gKernelArgs.frame_buffer.physical_buffer.size);
	dprintf("Calling ExitBootServices. So long, EFI!\n");
	serial_disable();

	while (true) {
		if (kBootServices->ExitBootServices(kImage, mapKey) == EFI_SUCCESS) {
			// Disconnect from EFI serial_io / stdio services
			serial_kernel_handoff();
			dprintf("Unhooked from EFI serial services\n");
			break;
		}

		memoryMapSize = actualMemoryMapSize;
		if (kBootServices->GetMemoryMap(&memoryMapSize, memoryMap, &mapKey,
				&descriptorSize, &descriptorVersion) != EFI_SUCCESS) {
			panic("Unable to fetch system memory map.");
		}
	}

	arch_traps_init();

	// Update EFI, generate final kernel physical memory map, etc.
	arch_mmu_post_efi_setup(memoryMapSize, memoryMap,
		descriptorSize, descriptorVersion);

	// Re-init and activate serial in a horrific post-EFI landscape. Clowns roam the land freely.
	serial_init();
	serial_enable();

#ifdef BEACON_JH7110_DISPLAY_RESTORE
	if (gKernelArgs.arch_args.ccache.size != 0)
		beacon_display_restore();
#endif
	// Beacon: the one boot splash, now that the display is back on
	// (video.cpp defers it on riscv64)
	if (gKernelArgs.frame_buffer.enabled) {
		video_draw_deferred_splash(
			gKernelArgs.frame_buffer.physical_buffer.start);
		beacon_flush_display_range(
			gKernelArgs.frame_buffer.physical_buffer.start,
			gKernelArgs.frame_buffer.physical_buffer.size);
	}

	// Copy final kernel args
	// This should be the last step before jumping to the kernel
	// as there are some fixups happening to kernel_args even in the last minute
	memcpy((void *)kernelArgs, &gKernelArgs, sizeof(struct kernel_args));

	smp_boot_other_cpus(satp, kernelEntry, virtKernelArgs);

	// Enter the kernel!
	dprintf("arch_enter_kernel(satp: %#" B_PRIxADDR ", kernelArgs: %#" B_PRIxADDR
		", kernelEntry: %#" B_PRIxADDR ", sp: %#" B_PRIxADDR ")\n",	satp,
		(addr_t)&kernelArgs, (addr_t)kernelEntry, kernelArgs->cpu_kstack[0].start
			+ kernelArgs->cpu_kstack[0].size);

	arch_enter_kernel(satp, virtKernelArgs, kernelEntry,
		kernelArgs->cpu_kstack[0].start + kernelArgs->cpu_kstack[0].size);
}
