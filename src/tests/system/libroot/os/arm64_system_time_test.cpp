/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The conversion of system counter ticks to microseconds on arm64, for the
	counter frequencies there are, at boot and up to 50 years later: it is the
	exact value rounded down, or 1 more, and never goes back. Only arithmetic,
	so this runs on any 64 bit architecture. */


#include <stdio.h>

#include <SupportDefs.h>

#include "../../../../system/libroot/os/arch/arm64/system_time_conversion.h"


int
main()
{
	static const uint64 kFrequencies[] = {1000000, 1920000, 19200000, 24000000,
		24576000, 38400000, 54000000, 62500000, 100000000, 1000000000};
	static const uint64 kSecondsPerYear = 31557600;
	int failures = 0;

	for (size_t f = 0; f < B_COUNT_OF(kFrequencies); f++) {
		const uint64 frequency = kFrequencies[f];
		const uint64 factor = system_time_conversion_factor(frequency);
		uint32 checked = 0;
		uint32 wrong = 0;
		uint32 backwards = 0;

		for (uint64 years = 0; years <= 50; years += years < 2 ? 1 : 8) {
			const uint64 start = years * kSecondsPerYear * frequency;
			bigtime_t last = 0;
			for (uint64 i = 0; i < 200000; i++) {
				// each tick, then in strides up to about a minute
				const uint64 ticks = start
					+ (i < 100000 ? i : (i - 99999) * (frequency / 1999));
				const bigtime_t exact = ticks / frequency * 1000000
					+ ticks % frequency * 1000000 / frequency;
				const bigtime_t time = ticks_to_system_time(ticks, factor);
				if (time != exact && time != exact + 1
					&& (frequency != 1000000 || time != exact - 1)) {
					wrong++;
				}
				if (i != 100000 && time < last)
					backwards++;
				last = time;
				checked++;
			}
		}

		const bool ok = wrong == 0 && backwards == 0;
		printf("%10llu Hz: %u values, %u wrong, %u backwards: %s\n",
			(unsigned long long)frequency, (unsigned)checked, (unsigned)wrong,
			(unsigned)backwards, ok ? "ok" : "FAILED");
		if (!ok)
			failures++;
	}

	printf("%s\n", failures == 0 ? "PASSED" : "FAILED");
	return failures == 0 ? 0 : 1;
}
