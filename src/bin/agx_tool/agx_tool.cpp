/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The lab's tool for the GPU driver of Apple's M1 (apple_agx):
 *
 *   agx_tool                    the driver's report
 *   agx_tool blobs <directory>  m1n1's and the driver's init data blobs,
 *                               as files for the host test (test/run.sh)
 *   agx_tool kick [<count> [<ms>]]   rings the firmware's kick doorbell
 *   agx_tool dc flush|idle_ts   one device control command, timed
 *   agx_tool alloc <MiB> <seconds>   the memory scheme's stress test
 */


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <OS.h>

#include <apple_agx/apple_agx.h>


static const char* kDevice = "/dev/graphics/apple_agx/0";


static int
report(int fd)
{
	char buffer[4096];
	ssize_t bytes;
	while ((bytes = read(fd, buffer, sizeof(buffer))) > 0)
		fwrite(buffer, 1, bytes, stdout);
	return bytes < 0 ? 1 : 0;
}


static int
save_blobs(int fd, const char* directory)
{
	static const char* kNames[APPLE_AGX_BLOB_COUNT] = {
		"m1n1-hwdata_a.bin", "m1n1-hwdata_b.bin", "m1n1-globals.bin",
		"hwdata_a.bin", "hwdata_b.bin", "globals.bin" };
	int failures = 0;
	for (uint32 i = 0; i < APPLE_AGX_BLOB_COUNT; i++) {
		apple_agx_blob blob;
		blob.which = i;
		blob.size = 128 * 1024;
		blob.buffer = malloc(blob.size);
		if (ioctl(fd, APPLE_AGX_GET_BLOB, &blob, sizeof(blob)) != 0) {
			fprintf(stderr, "%s: %s\n", kNames[i], strerror(errno));
			failures++;
			free(blob.buffer);
			continue;
		}
		char path[1024];
		snprintf(path, sizeof(path), "%s/%s", directory, kNames[i]);
		FILE* file = fopen(path, "wb");
		if (file == NULL || fwrite(blob.buffer, 1, blob.size, file)
				!= blob.size) {
			fprintf(stderr, "%s: %s\n", path, strerror(errno));
			failures++;
		} else
			printf("%s: %u bytes\n", path, (unsigned)blob.size);
		if (file != NULL)
			fclose(file);
		free(blob.buffer);
	}
	return failures ? 1 : 0;
}


int
main(int argc, char** argv)
{
	int fd = open(kDevice, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "%s: %s\n", kDevice, strerror(errno));
		return 1;
	}
	if (argc < 2)
		return report(fd);
	if (strcmp(argv[1], "blobs") == 0 && argc == 3)
		return save_blobs(fd, argv[2]);
	if (strcmp(argv[1], "kick") == 0) {
		int count = argc > 2 ? atoi(argv[2]) : 1;
		int interval = argc > 3 ? atoi(argv[3]) : 0;
		for (int i = 0; i < count; i++) {
			if (ioctl(fd, APPLE_AGX_KICK, NULL, 0) != 0) {
				fprintf(stderr, "kick: %s\n", strerror(errno));
				return 1;
			}
			if (interval > 0)
				snooze(interval * 1000LL);
		}
		printf("%d kicks\n", count);
		return 0;
	}
	if (strcmp(argv[1], "dc") == 0 && argc == 3) {
		apple_agx_device_control request;
		if (strcmp(argv[2], "flush") == 0)
			request.type = 0x18;
		else if (strcmp(argv[2], "idle_ts") == 0)
			request.type = 0x23;
		else {
			fprintf(stderr, "dc: flush or idle_ts\n");
			return 2;
		}
		request.result = 0;
		if (ioctl(fd, APPLE_AGX_DEVICE_CONTROL, &request, sizeof(request))
				!= 0) {
			fprintf(stderr, "dc %s: %s\n", argv[2], strerror(errno));
			return 1;
		}
		printf("dc %s: taken after %u us\n", argv[2],
			(unsigned)request.result);
		return 0;
	}
	if (strcmp(argv[1], "alloc") == 0 && argc == 4) {
		apple_agx_allocation_test test = {};
		test.live_bytes = (uint64)atoll(argv[2]) << 20;
		test.seconds = atoi(argv[3]);
		test.seed = (uint32)system_time();
		if (ioctl(fd, APPLE_AGX_ALLOCATION_TEST, &test, sizeof(test)) != 0) {
			fprintf(stderr, "alloc: %s\n", strerror(errno));
			return 1;
		}
		printf("%llu allocations (%llu MiB in all, up to %u KiB each), %llu "
			"frees, %llu failed, %llu not aligned or contiguous; peak %llu "
			"MiB; %u us mean, %u us at most, %u of 1 ms or more\n",
			(unsigned long long)test.allocations,
			(unsigned long long)(test.bytes >> 20), (unsigned)(test.largest
				>> 10), (unsigned long long)test.frees,
			(unsigned long long)test.failures,
			(unsigned long long)test.misaligned,
			(unsigned long long)(test.peak_bytes >> 20), (unsigned)test.mean_us,
			(unsigned)test.max_us, (unsigned)test.over_1ms);
		return test.failures != 0 || test.misaligned != 0 ? 1 : 0;
	}
	fprintf(stderr, "usage: agx_tool [blobs <directory> | kick [<count> "
		"[<ms>]] | dc flush|idle_ts | alloc <MiB> <seconds>]\n");
	return 2;
}
