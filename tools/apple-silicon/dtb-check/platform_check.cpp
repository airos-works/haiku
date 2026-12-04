/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	What the EFI loader makes of a Mac's device tree (apple_platform.h):
	which chip, which interrupt controller, and whether it lets the kernel
	start.

	usage: platform_check <expect: yes|no> <device tree blob> ...
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include "apple_platform.h"


int
main(int argc, char** argv)
{
	if (argc < 3 || (strcmp(argv[1], "yes") != 0 && strcmp(argv[1], "no") != 0)) {
		fprintf(stderr, "usage: %s yes|no <dtb> ...\n", argv[0]);
		return 2;
	}
	bool expected = strcmp(argv[1], "yes") == 0;
	int failures = 0;
	for (int i = 2; i < argc; i++) {
		FILE* file = fopen(argv[i], "rb");
		if (file == NULL) {
			perror(argv[i]);
			return 2;
		}
		std::vector<char> blob;
		char buffer[65536];
		size_t got;
		while ((got = fread(buffer, 1, sizeof(buffer), file)) > 0)
			blob.insert(blob.end(), buffer, buffer + got);
		fclose(file);
		if (blob.size() < sizeof(fdt_header) || fdt_check_header(blob.data()) != 0) {
			printf("FAILED: %s is no device tree\n", argv[i]);
			failures++;
			continue;
		}
		apple_platform_info info;
		apple_platform_check(blob.data(), info);
		const char* name = strrchr(argv[i], '/');
		name = name != NULL ? name + 1 : argv[i];
		printf("%-22s %-14s %-9s %-20s %s%s\n", name,
			info.soc != NULL ? info.soc : "?",
			info.chip != NULL ? info.chip : "?",
			info.controller != NULL ? info.controller : "?",
			info.supported ? "boots" : "declined by the loader",
			info.supported == expected ? "" : "   <- FAILED");
		if (!info.apple || info.supported != expected || info.controller == NULL)
			failures++;
	}
	return failures == 0 ? 0 : 1;
}
