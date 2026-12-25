/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <AppServerLink.h>
#include <CompositorStats.h>
#include <ServerProtocol.h>


int
main(int argc, char** argv)
{
	bool report = argc == 2 && !strcmp(argv[1], "--stats");
	if (argc != 2 || (!report && strcmp(argv[1], "vulkan") && strcmp(argv[1], "pi")
		&& strcmp(argv[1], "gles"))) {
		fprintf(stderr, "Usage: %s vulkan|pi|gles|--stats\n", argv[0]);
		return 2;
	}
	BApplication app("application/x-vnd.airOS-compositor-backend-test");
	BPrivate::AppServerLink link;
	link.StartMessage(AS_IS_VULKAN_COMPOSITOR_ACTIVE);
	int32 status;
	bool gpu, direct, gles;
	if (link.FlushWithReply(status) != B_OK || status != B_OK
		|| link.Read<bool>(&gpu) != B_OK || link.Read<bool>(&direct) != B_OK
		|| link.Read<bool>(&gles) != B_OK) {
		fprintf(stderr, "Cannot query the compositor\n");
		return 1;
	}
	bool ok = report || (gpu && gles == (strcmp(argv[1], "vulkan") != 0));
	printf("%s active backend %s, last presentation %s\n", ok ? "PASS" : "FAIL",
		!gpu ? "CPU" : gles ? "GLES" : "Vulkan", direct ? "direct" : "buffered");
	if (report) {
		CompositorStats stats;
		if (link.Read<CompositorStats>(&stats) != B_OK || stats.version != 1) {
			fprintf(stderr, "Compositor statistics unavailable on this server\n");
			return 77;
		}
		uint64 frames = stats.gpuFrames + stats.cpuFrames;
		printf("GPU %" B_PRIu64 ", CPU %" B_PRIu64 ", GPU slide frames %" B_PRIu64
			", discarded presentations %" B_PRIu64 "\n", stats.gpuFrames, stats.cpuFrames,
			stats.gpuSlides, stats.discarded);
		printf("Compose ms last %.2f, mean %.2f, peak %.2f, over 16.67 ms %" B_PRIu64
			"\n", stats.lastMicros / 1000., frames ? stats.totalMicros / (1000. * frames) : 0.,
			stats.maxMicros / 1000., stats.overBudget);
		printf("Owned buffers %" B_PRIu64 " bytes, uploaded %" B_PRIu64
			", mirror comparisons %" B_PRIu64 "\n", stats.resident, stats.uploaded,
			stats.compared);
		const char* names[] = {"unavailable", "synchronous", "effects", "display",
			"size", "direct client", "busy", "render", "present"};
		for (int i = 0; i < CompositorStats::kReasonCount; i++)
			printf("CPU %s %" B_PRIu64 "\n", names[i], stats.fallback[i]);
		CompositorEffectStats effects;
		if (link.Read<CompositorEffectStats>(&effects) == B_OK && effects.version == 1) {
			auto print = [](const char* name, const CompositorEffectStats::Frames& frames) {
				printf("%s frames GPU %" B_PRIu64 ", CPU %" B_PRIu64 "\n",
					name, frames.gpu, frames.cpu);
			};
			print("Slide", effects.slide);
			print("Scale", effects.scale);
			print("Overview", effects.overview);
			print("Blur", effects.blur);
			printf("GLES late completions %" B_PRIu64 ", recovered contexts %" B_PRIu64
				"\n", effects.lateGLES, effects.recoveredGLES);
		}
	}
	return ok ? 0 : 1;
}
