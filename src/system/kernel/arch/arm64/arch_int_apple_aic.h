/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef ARCH_ARM64_APPLE_AIC_H
#define ARCH_ARM64_APPLE_AIC_H


#include <SupportDefs.h>

#include "soc.h"


/*!	The Apple Interrupt Controller of the M1 family (AIC, version 1), which
	these chips have in place of a GIC.

	The AIC only collects the device interrupts and raises IRQ. Everything
	that is per CPU - the timers and the inter-processor interrupts - does
	not pass through it: those are FIQs, and the handler finds out which one
	fired by looking at each source. See HandleFiq().

	Vector numbers follow the device tree decoder of the FDT bus manager, so
	that drivers get what they ask for: AIC input n is vector 32 + n, and
	vectors 0 to 31 are the local ones, where the timer keeps the number it
	has on GIC machines.
*/
class AppleAICInterruptController : public InterruptController {
public:
								AppleAICInterruptController(
									phys_addr_t registers, size_t size);

			void				EnableInterrupt(int32 irq);
			void				DisableInterrupt(int32 irq);
			void				HandleInterrupt();
			bool				HandleFiq();

			void				SendMulticastIci(CPUSet& cpuSet);
			void				SendBroadcastIci();
			void				SendUnicastIci(int32 targetCPU);

			status_t			PerCpuInit();
			int32				AssignToCpu(int32 irq, int32 cpu);
			void				DumpRouting();

private:
			uint32				_Read(uint32 offset) const
									{ return fRegisters[offset / 4]; }
			void				_Write(uint32 offset, uint32 value)
									{ fRegisters[offset / 4] = value; }
			bool				_IsEnabled(uint32 input) const;

private:
	static	const uint32		kMaxInputs = 1024;

			volatile uint32*	fRegisters;
			uint32				fInputCount;
				// what the driver enabled: taking an event masks its input,
				// and only these get unmasked again afterwards
			uint32				fEnabled[kMaxInputs / 32];
				// the AIC's number of each CPU, and whether it is known yet
			uint8				fAicCpu[SMP_MAX_CPUS];
			bool				fCpuKnown[SMP_MAX_CPUS];
			int64				fSpuriousFiqs;
			spinlock			fLock;
};


#endif	// ARCH_ARM64_APPLE_AIC_H
