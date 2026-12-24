/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_X86_TIMER
#define _KERNEL_ARCH_X86_TIMER


#include <boot/kernel_args.h>
#include <SupportDefs.h>


extern uint32 gSystemTimeConversionFactor;
extern int64 gCPUClockSpeed;
extern uint64 gKernelEntryTSC;


void x86_init_tsc(kernel_args* args);

void x86_tsc_preboot_init_percpu(int32 cpu, uint64 start);
void x86_adjust_tsc(int64 ticks);
bool x86_tsc_sync(int32 cpu);
void x86_tsc_sync_target(int32 cpu, bool wait);
void x86_tsc_sync_report(int32 cpu);


#endif

