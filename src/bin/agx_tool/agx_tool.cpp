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
 *   agx_tool replay <capture> [<runs>] [fault] [dry] [dump <file>]
 *                               [ppm <file>]
 *                               one render of a capture made on Linux
 *                               (tools/apple-silicon/agx-capture), run
 *                               in a VM of its own; what the GPU wrote
 *                               compared with what it wrote there
 */


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <OS.h>

#include <apple_agx/agx_capture.h>
#include <apple_agx/apple_agx.h>
#include <apple_agx/asahi_drm.h>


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


// asahi_drm.h (MIT): the parts of the records this tool reads
struct capture_vm {
	uint64	kernel_start;
	uint64	kernel_end;
	uint32	vm_id;
	uint32	pad;
};

struct capture_queue {
	uint32	flags;
	uint32	vm_id;
	uint32	priority;
	uint32	queue_id;
	uint64	usc_exec_base;
};

struct capture_bo {
	uint32			handle;
	uint32			flags;
	uint64			size;
	const uint8*	before;
	const uint8*	after;
	uint8*			result;
};


static uint32
fnv1a(const uint8* data, size_t size, uint32 hash = 0x811c9dc5)
{
	for (size_t i = 0; i < size; i++) {
		hash ^= data[i];
		hash *= 0x01000193;
	}
	return hash;
}


//!	Mesa's "twiddled" layout of a 4 byte per pixel image: 64x64 tiles, in
//!	each the bits of x and y interleaved, x first
static size_t
twiddled_offset(uint32 x, uint32 y, uint32 width)
{
	uint32 tilesX = (width + 63) / 64;
	uint32 tile = (y / 64) * tilesX + x / 64;
	uint32 inner = 0;
	for (int b = 0; b < 6; b++) {
		inner |= ((x >> b) & 1) << (2 * b);
		inner |= ((y >> b) & 1) << (2 * b + 1);
	}
	return ((size_t)tile * 64 * 64 + inner) * 4;
}


static int
replay(int fd, int argc, char** argv)
{
	const char* path = argv[2];
	uint32 runs = 1;
	bool fault = false;
	bool dry = false;
	const char* dumpPath = NULL;
	const char* ppmPath = NULL;
	for (int i = 3; i < argc; i++) {
		if (strcmp(argv[i], "fault") == 0)
			fault = true;
		else if (strcmp(argv[i], "dry") == 0)
			dry = true;
		else if (strcmp(argv[i], "dump") == 0 && i + 1 < argc)
			dumpPath = argv[++i];
		else if (strcmp(argv[i], "ppm") == 0 && i + 1 < argc)
			ppmPath = argv[++i];
		else
			runs = atoi(argv[i]);
	}

	FILE* file = fopen(path, "rb");
	if (file == NULL) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return 1;
	}
	fseek(file, 0, SEEK_END);
	long fileSize = ftell(file);
	fseek(file, 0, SEEK_SET);
	uint8* data = (uint8*)malloc(fileSize);
	if (data == NULL || fread(data, 1, fileSize, file) != (size_t)fileSize
		|| fileSize < 8 || memcmp(data, AGXCAP_MAGIC, 8) != 0) {
		fprintf(stderr, "%s: not a capture\n", path);
		return 1;
	}
	fclose(file);

	capture_vm vm = {};
	capture_queue queue = {};
	const uint8* cmdbuf = NULL;
	uint32 cmdbufSize = 0;
	apple_agx_replay_bind binds[96];
	uint32 bindCount = 0;
	capture_bo bos[64];
	uint32 boCount = 0;
	for (long offset = 8; offset + 8 <= fileSize;) {
		uint32 type, length;
		memcpy(&type, data + offset, 4);
		memcpy(&length, data + offset + 4, 4);
		const uint8* payload = data + offset + 8;
		offset += 8 + length;
		if (offset > fileSize)
			break;
		switch (type) {
			case AGXCAP_VM:
				memcpy(&vm, payload, min_c(length, sizeof(vm)));
				break;
			case AGXCAP_QUEUE:
				memcpy(&queue, payload, min_c(length, sizeof(queue)));
				break;
			case AGXCAP_CMDBUF:
				cmdbuf = payload;
				cmdbufSize = length;
				break;
			case AGXCAP_BIND:
			{
				if (bindCount == 96)
					break;
				agxcap_bind bind;
				memcpy(&bind, payload, sizeof(bind));
				binds[bindCount].address = bind.addr;
				binds[bindCount].range = bind.range;
				binds[bindCount].offset = bind.offset;
				binds[bindCount].handle = bind.handle;
				binds[bindCount].flags = bind.flags;
				bindCount++;
				break;
			}
			case AGXCAP_BO_BEFORE:
			case AGXCAP_BO_AFTER:
			{
				agxcap_bo_data header;
				memcpy(&header, payload, sizeof(header));
				uint32 i = 0;
				while (i < boCount && bos[i].handle != header.handle)
					i++;
				if (i == boCount) {
					if (boCount == 64)
						break;
					memset(&bos[i], 0, sizeof(bos[i]));
					bos[i].handle = header.handle;
					bos[i].flags = header.flags;
					bos[i].size = header.size;
					boCount++;
				}
				if (type == AGXCAP_BO_BEFORE)
					bos[i].before = payload + sizeof(header);
				else
					bos[i].after = payload + sizeof(header);
				break;
			}
		}
	}
	if (cmdbuf == NULL || boCount == 0) {
		fprintf(stderr, "%s: no command buffer or no buffers\n", path);
		return 1;
	}

	// the render command's size, for the check buffer's picture
	drm_asahi_cmd_render render = {};
	for (uint32 offset = 0; offset + 8 <= cmdbufSize;) {
		drm_asahi_cmd_header header;
		memcpy(&header, cmdbuf + offset, sizeof(header));
		if (header.cmd_type == DRM_ASAHI_CMD_RENDER) {
			memcpy(&render, cmdbuf + offset + 8, min_c((size_t)header.size,
				sizeof(render)));
			break;
		}
		offset += 8 + header.size;
	}

	// the buffer the GPU wrote on Linux is the one checked
	uint32 check = 0;
	apple_agx_replay_bo replayBos[64];
	uint32 written = 0;
	for (uint32 i = 0; i < boCount; i++) {
		replayBos[i].handle = bos[i].handle;
		replayBos[i].flags = bos[i].flags;
		replayBos[i].size = bos[i].size;
		replayBos[i].data = bos[i].before;
		replayBos[i].result = NULL;
		if (bos[i].after != NULL && bos[i].before != NULL
			&& memcmp(bos[i].after, bos[i].before, bos[i].size) != 0) {
			bos[i].result = (uint8*)malloc(bos[i].size);
			replayBos[i].result = bos[i].result;
			if (written++ == 0)
				check = bos[i].handle;
		}
	}
	printf("capture: %" B_PRIu32 " buffers, %" B_PRIu32 " binds, %" B_PRIu32
		" bytes of commands; %" B_PRIu32 " buffer(s) written by the GPU on "
		"Linux, checked: %" B_PRIu32 "; %ux%u\n", boCount, bindCount,
		cmdbufSize, written, check, render.width_px, render.height_px);

	apple_agx_replay request = {};
	request.kernel_start = vm.kernel_start;
	request.kernel_end = vm.kernel_end;
	request.usc_exec_base = queue.usc_exec_base;
	request.bo_count = boCount;
	request.bind_count = bindCount;
	request.bos = replayBos;
	request.binds = binds;
	request.cmdbuf = cmdbuf;
	request.cmdbuf_size = cmdbufSize;
	request.iterations = runs;
	request.flags = (fault ? APPLE_AGX_REPLAY_FAULT : 0)
		| (dry ? APPLE_AGX_REPLAY_DRY : 0)
		| (dumpPath != NULL ? APPLE_AGX_REPLAY_DUMP : 0);
	request.check_handle = check;
	uint8* dump = NULL;
	if (dumpPath != NULL) {
		request.dump_size = 64 * 1024;
		dump = (uint8*)malloc(request.dump_size);
		request.dump = dump;
	}
	bigtime_t start = system_time();
	int result = ioctl(fd, APPLE_AGX_REPLAY, &request, sizeof(request));
	bigtime_t took = system_time() - start;
	if (result != 0) {
		fprintf(stderr, "replay: %s%s%s\n", strerror(errno),
			request.error[0] != '\0' ? ": " : "", request.error);
	}
	printf("runs: %" B_PRIu32 " of %" B_PRIu32 " done, %" B_PRIu32 " failed, "
		"%" B_PRIu32 " with another hash than the first (%08" B_PRIx32 "); "
		"%" B_PRIu32 " to %" B_PRIu32 " us, %" B_PRIu64 " us mean; %.1f s in "
		"all\n", request.completed, runs, request.failed, request.hash_changes,
		request.first_hash, request.completed ? request.min_us : 0,
		request.max_us, request.completed
			? request.total_us / request.completed : 0, took / 1e6);
	printf("VM slot %" B_PRIu32 "; event slots %" B_PRIu32 "/%" B_PRIu32 ": "
		"stamps %#" B_PRIx32 " -> %#" B_PRIx32 ", %#" B_PRIx32 " -> %#" B_PRIx32
		"; faults %" B_PRIu32 " (last %#" B_PRIx64 "); objects %" B_PRIu32
		" -> %" B_PRIu32 ", table pages %" B_PRIu32 " -> %" B_PRIu32 "%s%s\n",
		request.vm_slot, request.event_slots[0], request.event_slots[1],
		request.stamps_before[0], request.stamps_after[0],
		request.stamps_before[1], request.stamps_after[1], request.fault_count,
		request.fault_info, request.objects_before, request.objects_after,
		request.tables_before, request.tables_after,
		request.error[0] != '\0' ? "; " : "", request.error);

	int failures = result != 0 ? 1 : 0;
	for (uint32 i = 0; i < boCount; i++) {
		if (bos[i].result == NULL)
			continue;
		size_t differ = 0;
		for (uint64 b = 0; b < bos[i].size; b++)
			differ += bos[i].result[b] != bos[i].after[b];
		printf("buffer %" B_PRIu32 " (%" B_PRIu64 " bytes): %s (%zu bytes "
			"differ), FNV-1a %08" B_PRIx32 ", Linux' %08" B_PRIx32 "\n",
			bos[i].handle, bos[i].size, differ == 0 ? "equal to Linux'"
				: "DIFFERENT", differ, fnv1a(bos[i].result, bos[i].size),
			fnv1a(bos[i].after, bos[i].size));
		if (differ != 0)
			failures++;
		if (bos[i].handle != check || render.width_px == 0)
			continue;
		// as glReadPixels() gives them: rows from the bottom, RGBA
		uint32 width = render.width_px, height = render.height_px;
		uint32 hash = 0x811c9dc5, covered = 0;
		uint8* pixels = (uint8*)malloc((size_t)width * height * 4);
		for (uint32 y = 0; y < height; y++) {
			for (uint32 x = 0; x < width; x++) {
				size_t offset = twiddled_offset(x, y, width);
				uint8* pixel = pixels + ((size_t)y * width + x) * 4;
				if (offset + 4 <= bos[i].size)
					memcpy(pixel, bos[i].result + offset, 4);
				else
					memset(pixel, 0, 4);
			}
		}
		hash = fnv1a(pixels, (size_t)width * height * 4, hash);
		uint32 clear = 0;
		memcpy(&clear, pixels, 4);
		for (uint32 p = 0; p < width * height; p++)
			covered += memcmp(pixels + p * 4, &clear, 4) != 0;
		size_t centre = ((size_t)(height / 2) * width + width / 2) * 4;
		printf("pixels: %ux%u, FNV-1a %08" B_PRIx32 " in glReadPixels() "
			"order, %" B_PRIu32 " of %u not the corner's colour; centre "
			"%02x%02x%02x%02x\n", width, height, hash, covered, width * height,
			pixels[centre], pixels[centre + 1], pixels[centre + 2],
			pixels[centre + 3]);
		if (ppmPath != NULL) {
			FILE* ppm = fopen(ppmPath, "wb");
			if (ppm != NULL) {
				fprintf(ppm, "P6\n%u %u\n255\n", width, height);
				for (int32 y = height - 1; y >= 0; y--) {
					for (uint32 x = 0; x < width; x++)
						fwrite(pixels + ((size_t)y * width + x) * 4, 1, 3, ppm);
				}
				fclose(ppm);
			}
		}
		free(pixels);
	}
	if (dump != NULL) {
		FILE* out = fopen(dumpPath, "wb");
		if (out != NULL) {
			fwrite(dump, 1, request.dump_size, out);
			fclose(out);
			printf("%s: %" B_PRIu32 " bytes of firmware structures\n",
				dumpPath, request.dump_size);
		}
	}
	if (dry)
		return result != 0 ? 1 : 0;
	return failures != 0 || request.failed != 0 ? 1 : 0;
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
	if (strcmp(argv[1], "fragment") == 0 && argc == 3) {
		// "fragment <MiB>": free memory cut into runs of 16 KiB at most;
		// "fragment 0": given back
		apple_agx_fragment request = {};
		request.bytes = (uint64)atoll(argv[2]) << 20;
		if (ioctl(fd, APPLE_AGX_FRAGMENT, &request, sizeof(request)) != 0) {
			fprintf(stderr, "fragment: %s\n", strerror(errno));
			return 1;
		}
		printf("fragment: %llu KiB of pages held\n",
			(unsigned long long)(request.held >> 10));
		return 0;
	}
	if (strcmp(argv[1], "alloc") == 0 && (argc == 4 || argc == 5)) {
		apple_agx_allocation_test test = {};
		test.live_bytes = (uint64)atoll(argv[2]) << 20;
		test.seconds = atoi(argv[3]);
		if (argc == 5 && strcmp(argv[4], "runs") == 0)
			test.mode = APPLE_AGX_ALLOCATION_RUNS;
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
		if (test.mode == APPLE_AGX_ALLOCATION_RUNS) {
			printf("in %llu runs (%.2f per allocation)\n",
				(unsigned long long)test.pieces, test.allocations > 0
					? (double)test.pieces / test.allocations : 0.0);
		}
		return test.failures != 0 || test.misaligned != 0 ? 1 : 0;
	}
	if (strcmp(argv[1], "replay") == 0 && argc >= 3)
		return replay(fd, argc, argv);
	if (strcmp(argv[1], "inject") == 0 && argc >= 3) {
		// a deliberate failure in a coming submission ("lab_faults true"
		// in the driver's settings)
		apple_agx_inject request = {};
		if (strcmp(argv[2], "timeout") == 0)
			request.kind = APPLE_AGX_INJECT_TIMEOUT;
		else if (strcmp(argv[2], "crash") == 0)
			request.kind = APPLE_AGX_INJECT_CRASH;
		else if (strcmp(argv[2], "none") == 0)
			request.kind = APPLE_AGX_INJECT_NONE;
		else {
			fprintf(stderr, "inject: timeout, crash or none\n");
			return 2;
		}
		request.team = argc > 3 ? atoi(argv[3]) : -1;
		request.delay_jobs = argc > 4 ? atoi(argv[4]) : 0;
		if (ioctl(fd, APPLE_AGX_INJECT, &request, sizeof(request)) != 0) {
			fprintf(stderr, "inject %s: %s\n", argv[2], strerror(errno));
			return 1;
		}
		printf("inject %s: armed for team %d after %u submissions (%u "
			"injected so far)\n", argv[2], (int)request.team,
			(unsigned)request.delay_jobs, (unsigned)request.injected);
		return 0;
	}
	fprintf(stderr, "usage: agx_tool [blobs <directory> | kick [<count> "
		"[<ms>]] | dc flush|idle_ts | alloc <MiB> <seconds> [runs] | "
		"fragment <MiB> | replay "
		"<capture> [<runs>] [fault] [dry] [dump <file>] [ppm <file>] | "
		"inject timeout|crash|none [<team> [<after jobs>]]]\n");
	return 2;
}
