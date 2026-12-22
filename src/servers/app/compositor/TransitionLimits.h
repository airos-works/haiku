/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef TRANSITION_LIMITS_H
#define TRANSITION_LIMITS_H


// Bound the temporary allocation to one 4K image, even on a wall of displays.
static const unsigned kMaxTransitionPixels = 8 * 1024 * 1024;


#endif
