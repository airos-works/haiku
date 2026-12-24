/*
 * Copyright 2026 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _SYSTEM_TIME_CONVERSION_H
#define _SYSTEM_TIME_CONVERSION_H


/*	Converts the ticks of the system counter to microseconds with a
	multiplication. (On its own in a header for the test on the build host,
	src/tests/system/libroot/os/arm64_system_time_test.cpp.)
*/


#include <SupportDefs.h>


/*!	2^64 * 1000000 / \a frequency, rounded up.

	The frequency (in Hz) must be above 1 MHz, so that this fits. The
	architecture asks for 1 to 50 MHz, or 1 GHz since Armv8.6; with exactly
	1 MHz the factor does not fit by 1, and the result is 1 us less.
*/
static inline uint64
system_time_conversion_factor(uint64 frequency)
{
	if (frequency <= 1000000)
		return ~(uint64)0;

	// long division, bit by bit: there is no 128 bit division in the kernel
	uint64 quotient = 0;
	uint64 remainder = 1000000;
	for (int i = 0; i < 64; i++) {
		remainder <<= 1;
		quotient <<= 1;
		if (remainder >= frequency) {
			remainder -= frequency;
			quotient |= 1;
		}
	}
	return remainder != 0 ? quotient + 1 : quotient;
}


/*!	The factor is too large by less than 1, so the result by less than
	ticks / 2^64: it is the exact one rounded down, or, rarely, 1 us more. As it
	only depends on the ticks it never goes back, and the error does not add up.
*/
static inline bigtime_t
ticks_to_system_time(uint64 ticks, uint64 factor)
{
	return (bigtime_t)(((unsigned __int128)ticks * factor) >> 64);
}


#endif	// _SYSTEM_TIME_CONVERSION_H
