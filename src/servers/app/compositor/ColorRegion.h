/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef COMPOSITOR_COLOR_REGION_H
#define COMPOSITOR_COLOR_REGION_H

#include <Region.h>

#include "ColorTransform.h"


struct ColorRegion {
	BRegion region;
	ColorTransform color;
};

#endif
