/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef AGX_TEST_SUPPORT_DEFS_H
#define AGX_TEST_SUPPORT_DEFS_H


/*	What the driver's host-testable parts take from Haiku's SupportDefs.h. */


#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>

typedef int8_t int8;
typedef int16_t int16;
typedef int32_t int32;
typedef int64_t int64;
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;
typedef int32_t status_t;
typedef uint64_t phys_addr_t;
typedef uintptr_t addr_t;

#define B_OK				0
#define B_ERROR				(-1)
#define B_NO_MEMORY			(-2)
#define B_BAD_VALUE			(-3)
#define B_BAD_DATA			(-4)
#define B_NOT_SUPPORTED		(-5)
#define B_BUSY				(-6)
#define B_TIMED_OUT			(-7)
#define B_NOT_ALLOWED		(-8)
#define B_ENTRY_NOT_FOUND	(-9)
#define B_NAME_NOT_FOUND	(-10)
#define B_DEVICE_NOT_FOUND	(-11)
#define B_UNSUPPORTED		B_NOT_SUPPORTED

#define B_PRIu32	PRIu32
#define B_PRIx32	PRIx32
#define B_PRIu64	PRIu64
#define B_PRIx64	PRIx64
#define B_PRIuSIZE	"zu"

#define B_COUNT_OF(a)	(sizeof(a) / sizeof(a[0]))


#endif	// AGX_TEST_SUPPORT_DEFS_H
