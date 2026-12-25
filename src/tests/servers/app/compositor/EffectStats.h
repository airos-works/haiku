/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef COMPOSITOR_TEST_EFFECT_STATS_H
#define COMPOSITOR_TEST_EFFECT_STATS_H

#include <AppServerLink.h>
#include <CompositorStats.h>
#include <ServerProtocol.h>


static inline bool
read_effect_stats(CompositorEffectStats& stats)
{
	BPrivate::AppServerLink link;
	link.StartMessage(AS_IS_VULKAN_COMPOSITOR_ACTIVE);
	int32 status;
	bool gpu, direct, gles;
	CompositorStats basic;
	return link.FlushWithReply(status) == B_OK && status == B_OK
		&& link.Read<bool>(&gpu) == B_OK && link.Read<bool>(&direct) == B_OK
		&& link.Read<bool>(&gles) == B_OK && link.Read<CompositorStats>(&basic) == B_OK
		&& link.Read<CompositorEffectStats>(&stats) == B_OK && stats.version == 1;
}


#endif
