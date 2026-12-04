/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef ATCPHY_TEST_SUPPORT_DEFS_H
#define ATCPHY_TEST_SUPPORT_DEFS_H


/*	What apple_atcphy.cpp and apple_adt.cpp take from Haiku's SupportDefs.h,
	for the build host (atcphy_test, adt_test). The values only have to
	differ from each other. */


#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t uint8;
typedef int32_t int32;
typedef uint32_t uint32;
typedef uint64_t uint64;
typedef int32_t status_t;

#define B_OK				0
#define B_NOT_SUPPORTED		(-1)
#define B_BUSY				(-2)
#define B_TIMED_OUT			(-3)
#define B_NOT_ALLOWED		(-4)
#define B_ERROR				(-5)

#define B_PRIu32	PRIu32
#define B_PRIx32	PRIx32


#endif	// ATCPHY_TEST_SUPPORT_DEFS_H
