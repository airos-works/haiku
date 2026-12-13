/* SPDX-License-Identifier: MIT */
#ifndef PVR_TIME_H
#define PVR_TIME_H

#include <stdint.h>
#include <time.h>

/* Elapsed time for the Haiku binaries and the host drm-shim builds. */
static inline int64_t
pvr_time_us(void)
{
   struct timespec now;
   clock_gettime(CLOCK_MONOTONIC, &now);
   return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

#endif
