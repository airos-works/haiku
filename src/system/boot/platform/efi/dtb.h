/*
 * Copyright 2019-2020, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef DTB_H
#define DTB_H

#ifndef _ASSEMBLER

#include "efi_platform.h"

#include <util/FixedWidthPointer.h>


// The boot archive the firmware handed over in /chosen (linux,initrd-start
// and -end), or an empty range.
extern addr_range gBootArchive;

extern void dtb_init();
extern void dtb_set_kernel_args();
// Called right after ExitBootServices, before the native UART is used.
extern void dtb_exit_boot_services();

bool dtb_get_reg(const void* fdt, int node, size_t idx, addr_range& range);
uint32 dtb_get_interrupt(const void* fdt, int node);
bool dtb_has_fdt_string(const char* prop, int size, const char* pattern);
// Beacon: call back for each /memreserve/ entry and /reserved-memory region.
void dtb_get_reserved_memory(void (*callback)(uint64 start, uint64 size));
void dtb_get_apple_reserved_memory(void (*callback)(uint64 start,
	uint64 size));
// False on a machine the kernel cannot run on at all, after telling the
// person in front of it why (an Apple Silicon Mac whose interrupt controller
// has no driver); true everywhere else.
bool dtb_platform_supported();


#endif /* !_ASSEMBLER */

#endif /* DTB_H */
