/*
 * Copyright 2026, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef HOST_TEST_OS_H
#define HOST_TEST_OS_H

// What load_tracking.h needs of the real one, to compile it on the host.

#include <assert.h>
#include <stdint.h>

typedef int32_t int32;
typedef int64_t bigtime_t;

#define ASSERT(x)	assert(x)
#define min_c(a, b)	((a) > (b) ? (b) : (a))
#define max_c(a, b)	((a) > (b) ? (a) : (b))

#endif	// HOST_TEST_OS_H
