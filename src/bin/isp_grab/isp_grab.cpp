/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * isp_grab: the test of the Apple Silicon camera driver (apple_isp). Shows
 * what the driver found, streams a number of frames and prints the frame
 * rate, the delay from a finished frame to its reader, and statistics of
 * each plane (mean, variance, a checksum). The picture itself is kept only
 * if asked for (-o), and then downscaled.
 *
 *	isp_grab [-p preset] [-n frames] [-o file.ppm] [-s scale] [-q]
 */


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <OS.h>

#include <apple_isp.h>


static uint32
fnv1a(const uint8* data, size_t size, uint32 hash)
{
	for (size_t i = 0; i < size; i++)
		hash = (hash ^ data[i]) * 16777619u;
	return hash;
}


static void
plane_stats(const uint8* data, uint32 width, uint32 height, uint32 stride,
	uint32 step, uint32 first, double* _mean, double* _variance)
{
	double sum = 0, sumSquares = 0;
	uint64 count = 0;
	for (uint32 y = 0; y < height; y++) {
		const uint8* line = data + (size_t)y * stride;
		for (uint32 x = first; x < width; x += step) {
			sum += line[x];
			sumSquares += (double)line[x] * line[x];
			count++;
		}
	}
	*_mean = sum / count;
	*_variance = sumSquares / count - *_mean * *_mean;
}


static void
write_ppm(const char* path, const uint8* frame, const apple_isp_start& start,
	uint32 scale)
{
	uint32 width = start.width / scale, height = start.height / scale;
	FILE* file = fopen(path, "wb");
	if (file == NULL) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return;
	}
	fprintf(file, "P6\n%u %u\n255\n", width, height);
	const uint8* chroma = frame + (size_t)start.stride * start.height;
	for (uint32 y = 0; y < height; y++) {
		for (uint32 x = 0; x < width; x++) {
			uint32 sx = x * scale, sy = y * scale;
			// Rec. 709, limited range
			double luma = 1.164 * (frame[(size_t)sy * start.stride + sx] - 16);
			const uint8* pair = chroma + (size_t)(sy / 2) * start.stride
				+ (sx & ~1u);
			double cb = pair[0] - 128.0, cr = pair[1] - 128.0;
			double rgb[3] = { luma + 1.793 * cr,
				luma - 0.213 * cb - 0.533 * cr, luma + 2.112 * cb };
			uint8 out[3];
			for (int i = 0; i < 3; i++)
				out[i] = rgb[i] < 0 ? 0 : rgb[i] > 255 ? 255 : (uint8)rgb[i];
			fwrite(out, 1, 3, file);
		}
	}
	fclose(file);
	printf("wrote %s (%ux%u)\n", path, width, height);
}


int
main(int argc, char** argv)
{
	uint32 preset = 0, frames = 150, scale = 8;
	const char* output = NULL;
	bool quiet = false;
	int option;
	while ((option = getopt(argc, argv, "p:n:o:s:q")) != -1) {
		switch (option) {
			case 'p': preset = strtoul(optarg, NULL, 0); break;
			case 'n': frames = strtoul(optarg, NULL, 0); break;
			case 'o': output = optarg; break;
			case 's': scale = strtoul(optarg, NULL, 0); break;
			case 'q': quiet = true; break;
			default:
				fprintf(stderr, "usage: %s [-p preset] [-n frames] "
					"[-o file.ppm] [-s scale] [-q]\n", argv[0]);
				return 1;
		}
	}
	if (scale < 1)
		scale = 1;

	int fd = open(APPLE_ISP_DEVICE, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "%s: %s\n", APPLE_ISP_DEVICE, strerror(errno));
		return 1;
	}

	bigtime_t t0 = system_time();
	apple_isp_info info;
	if (ioctl(fd, APPLE_ISP_GET_INFO, &info, sizeof(info)) != 0) {
		fprintf(stderr, "info: %s\n", strerror(errno));
		return 1;
	}
	printf("sensor %x, module %s, firmware %x.%x.%x, %.2f fps, %s\n",
		info.sensor, info.module, info.firmware >> 16,
		(info.firmware >> 8) & 0xff, info.firmware & 0xff,
		info.frame_rate / 256.0, info.calibrated ? "calibrated"
			: "calibration not known yet");
	for (uint32 i = 0; i < info.preset_count; i++) {
		const apple_isp_preset& p = info.presets[i];
		printf("  preset %u: %ux%u from %ux%u at %u,%u\n", i, p.width,
			p.height, p.crop_width, p.crop_height, p.crop_left, p.crop_top);
	}
	printf("info in %.0f ms\n", (system_time() - t0) / 1000.0);
	if (frames == 0)
		return 0;

	apple_isp_start start = {};
	start.preset = preset;
	t0 = system_time();
	if (ioctl(fd, APPLE_ISP_START, &start, sizeof(start)) != 0) {
		fprintf(stderr, "start: %s\n", strerror(errno));
		return 1;
	}
	bigtime_t started = system_time();
	printf("streaming %ux%u, stride %u, %u bytes a frame; start took %.0f "
		"ms\n", start.width, start.height, start.stride, start.frame_size,
		(started - t0) / 1000.0);

	uint8* buffer = (uint8*)malloc(start.frame_size);
	bigtime_t first = 0, last = 0, delaySum = 0, delayMax = 0;
	uint32 got = 0, dropped = 0;
	for (uint32 i = 0; i < frames; i++) {
		apple_isp_frame frame = {};
		frame.buffer = buffer;
		frame.buffer_size = start.frame_size;
		frame.timeout = 2000000;
		if (ioctl(fd, APPLE_ISP_READ_FRAME, &frame, sizeof(frame)) != 0) {
			fprintf(stderr, "frame %u: %s\n", i, strerror(errno));
			break;
		}
		bigtime_t now = system_time();
		if (got == 0) {
			first = frame.timestamp;
			printf("first frame %.0f ms after the start returned\n",
				(frame.timestamp - started) / 1000.0);
		}
		last = frame.timestamp;
		bigtime_t delay = now - frame.timestamp;
		delaySum += delay;
		if (delay > delayMax)
			delayMax = delay;
		dropped += frame.dropped;
		got++;

		if (!quiet && (i == 0 || i == frames / 2 || i == frames - 1)) {
			double meanY, varY, meanU, varU, meanV, varV;
			const uint8* chroma = buffer + (size_t)start.stride * start.height;
			plane_stats(buffer, start.width, start.height, start.stride, 1, 0,
				&meanY, &varY);
			plane_stats(chroma, start.width, start.height / 2, start.stride, 2,
				0, &meanU, &varU);
			plane_stats(chroma, start.width, start.height / 2, start.stride, 2,
				1, &meanV, &varV);
			printf("frame %u (#%u): Y mean %.1f var %.0f, U mean %.1f var %.0f,"
				" V mean %.1f var %.0f, fnv1a %08x\n", i, frame.sequence,
				meanY, varY, meanU, varU, meanV, varV,
				fnv1a(buffer, start.frame_size, 2166136261u));
			if (output != NULL && i == frames - 1)
				write_ppm(output, buffer, start, scale);
		}
	}
	apple_isp_stats stats;
	ioctl(fd, APPLE_ISP_GET_STATS, &stats, sizeof(stats));
	ioctl(fd, APPLE_ISP_STOP, NULL, 0);
	close(fd);

	if (got > 1) {
		printf("%u frames read, %.3f fps by their time stamps, %u dropped "
			"between reads; delay to the reader %.2f ms mean, %.2f ms max\n",
			got, (got - 1) * 1000000.0 / (last - first), dropped,
			delaySum / 1000.0 / got, delayMax / 1000.0);
	}
	printf("driver: %u frames made, %u read, %u dropped, %u errors, %u "
		"interrupts, firmware memory %u KiB; first frame %.0f ms after "
		"START was called\n", stats.frames, stats.read, stats.dropped,
		stats.errors, stats.interrupts, stats.firmware_memory,
		stats.first_frame != 0 ? (stats.first_frame - stats.started) / 1000.0
			: -1.0);
	free(buffer);
	return got == frames ? 0 : 1;
}
