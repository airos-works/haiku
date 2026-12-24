/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <AppServerLink.h>
#include <ServerProtocol.h>


int
main(int argc, char** argv)
{
	if (argc != 2 || (strcmp(argv[1], "vulkan") && strcmp(argv[1], "pi"))) {
		fprintf(stderr, "Usage: %s vulkan|pi\n", argv[0]);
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
	bool ok = gpu && gles == (strcmp(argv[1], "pi") == 0);
	printf("%s active backend %s, last presentation %s\n", ok ? "PASS" : "FAIL",
		!gpu ? "CPU" : gles ? "GLES" : "Vulkan", direct ? "direct" : "buffered");
	return ok ? 0 : 1;
}
