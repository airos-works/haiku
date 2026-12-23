/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _HAIKU_I915_AUDIO_H
#define _HAIKU_I915_AUDIO_H

// Private kernel ioctl between i915_drm and hda. Keep both copies in sync.
// A power reference belongs to the open file. A zero rate just queries ELD.
#define I915_AUDIO_V1 0x69415531
enum {
	I915_AUDIO_ACQUIRE,
	I915_AUDIO_SINK,
	I915_AUDIO_RELEASE
};

struct i915_audio_request {
	unsigned int operation;
	unsigned int rate;
	unsigned int port;
	unsigned int eld_size;
	unsigned char eld[128];
};

#endif
