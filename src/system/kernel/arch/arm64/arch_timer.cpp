/*
 * Copyright 2019-2026 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#include <boot/stage2.h>
#include <interrupts.h>

#include <timer.h>
#include <arch/timer.h>

#include "arch_timer.h"
#include "soc.h"


static uint64 sTimerFrequency;
	// in Hz: not always whole MHz, e.g. 19.2 on Qualcomm's chips
static bigtime_t sTimerMaxInterval;
static bool sUsePhysicalTimer;
static uint32 sTimerIRQ;

#define TIMER_DISABLED (0)
#define TIMER_ENABLE (1)
#define TIMER_IMASK (2)
#define TIMER_ISTATUS (4)

// Standard PPIs used by the supported GIC platforms. With VHE, CNTP_EL0
// accesses the EL2 physical timer; CNTV_EL0 would access the EL2 virtual
// timer and no longer signal the EL1 virtual timer's interrupt.
#define VIRTUAL_TIMER_IRQ 27
#define HYP_PHYSICAL_TIMER_IRQ 26


static void
set_timer_control(uint64 control)
{
	if (sUsePhysicalTimer)
		WRITE_SPECIALREG(CNTP_CTL_EL0, control);
	else
		WRITE_SPECIALREG(CNTV_CTL_EL0, control);
	asm volatile("isb" ::: "memory");
}


void
arch_timer_set_hardware_timer(bigtime_t timeout)
{
	if (timeout > sTimerMaxInterval)
		timeout = sTimerMaxInterval;

	// Rounded up: a timer that fires early finds nothing to do, and has to be
	// set again. (The product fits: it is less than 2^31 * 1000000 thanks to
	// sTimerMaxInterval.)
	uint64 ticks = (timeout * sTimerFrequency + 999999) / 1000000;

	if (sUsePhysicalTimer)
		WRITE_SPECIALREG(CNTP_TVAL_EL0, ticks);
	else
		WRITE_SPECIALREG(CNTV_TVAL_EL0, ticks);
	set_timer_control(TIMER_ENABLE);
}


void
arch_timer_clear_hardware_timer()
{
	set_timer_control(TIMER_DISABLED);
}


int32
arch_timer_interrupt(void *data)
{
	set_timer_control(TIMER_DISABLED);
	return timer_interrupt();
}


int32
arm64_timer_irq()
{
	return sTimerIRQ;
}


bool
arm64_timer_interrupt_pending()
{
	uint64 control = sUsePhysicalTimer
		? READ_SPECIALREG(CNTP_CTL_EL0) : READ_SPECIALREG(CNTV_CTL_EL0);
	return (control & (TIMER_ENABLE | TIMER_IMASK | TIMER_ISTATUS))
		== (TIMER_ENABLE | TIMER_ISTATUS);
}


/*!	Microseconds until the armed timer fires: 0 if it is due already,
	B_INFINITE_TIMEOUT if none is armed. For the idle code: how long a core
	may expect to sleep at most.
*/
bigtime_t
arm64_timer_time_left()
{
	uint64 control = sUsePhysicalTimer
		? READ_SPECIALREG(CNTP_CTL_EL0) : READ_SPECIALREG(CNTV_CTL_EL0);
	if ((control & (TIMER_ENABLE | TIMER_IMASK)) != TIMER_ENABLE)
		return B_INFINITE_TIMEOUT;

	// TVAL is CVAL less the counter, as a signed 32 bit value; the timer is
	// never set further ahead than that (sTimerMaxInterval)
	int32 ticks = (int32)(sUsePhysicalTimer
		? READ_SPECIALREG(CNTP_TVAL_EL0) : READ_SPECIALREG(CNTV_TVAL_EL0));
	return ticks <= 0 ? 0 : (uint64)ticks * 1000000 / sTimerFrequency;
}


int
arch_init_timer(kernel_args *args)
{
	sTimerFrequency = READ_SPECIALREG(CNTFRQ_EL0);
	sTimerMaxInterval = (uint64)INT32_MAX * 1000000 / sTimerFrequency;
	sUsePhysicalTimer = (READ_SPECIALREG(CurrentEL) >> 2) == 2;
	sTimerIRQ = sUsePhysicalTimer ? HYP_PHYSICAL_TIMER_IRQ : VIRTUAL_TIMER_IRQ;
	dprintf("ARM64 timer: %s, IRQ %u, %" B_PRIu64 " Hz\n",
		sUsePhysicalTimer ? "EL2 physical" : "EL1 virtual", sTimerIRQ,
		sTimerFrequency);

	set_timer_control(TIMER_DISABLED);
	install_io_interrupt_handler(sTimerIRQ, &arch_timer_interrupt, NULL,
		B_NO_LOCK_VECTOR);

	return B_OK;
}


status_t
arm64_timer_per_cpu_init()
{
	InterruptController* ic = InterruptController::Get();

	if (ic == NULL)
		return B_ERROR;

	set_timer_control(TIMER_DISABLED);
	ic->EnableInterrupt(sTimerIRQ);

	return B_OK;
}
