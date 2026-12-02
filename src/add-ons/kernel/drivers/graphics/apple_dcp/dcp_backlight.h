/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef DCP_BACKLIGHT_H
#define DCP_BACKLIGHT_H


#include <SupportDefs.h>


// What the slider's 0 is: dim, but readable. Linux allows 2 nits; its
// tables end at 510, and the firmware logs "iDAC out of range" past them.
#define DCP_MINIMUM_NITS	4
#define DCP_MAXIMUM_NITS	509


uint32	dcp_nits_to_dac(uint32 nits);
uint32	dcp_level_to_nits(float level, uint32 maximum);
float	dcp_nits_to_level(uint32 nits, uint32 maximum);


#endif	// DCP_BACKLIGHT_H
