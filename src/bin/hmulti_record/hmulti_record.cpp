/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * hmulti_record: records from a multi_audio (hmulti) driver's input straight
 * into a WAV file, without the media server, and says what came: frames,
 * the rate by the driver's clock and by the wall clock, and each channel's
 * level.
 *
 *   hmulti_record [-d device] [-t seconds] [-g gain dB] [-s] [file.wav]
 *
 * -s: statistics only, no file. Only one program can stream from a device:
 * stop the media server first if it uses the input.
 */


#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <OS.h>

#include <hmulti_audio.h>


static const char* kDefaultDevice = "/dev/audio/hmulti/apple_aop/0";
#define MAX_CHANNELS 16
#define MAX_BUFFERS 8


static void
usage()
{
	fprintf(stderr, "usage: hmulti_record [-d device] [-t seconds] "
		"[-g gain dB] [-s] [file.wav]\n"
		"default: -d %s -t 5\n", kDefaultDevice);
	exit(1);
}


static void
put32(uint8* p, uint32 v)
{
	p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}


static void
put16(uint8* p, uint16 v)
{
	p[0] = v; p[1] = v >> 8;
}


static void
write_wav_header(FILE* file, uint32 channels, uint32 rate, uint32 bits,
	uint32 dataBytes)
{
	uint8 header[44];
	memcpy(header, "RIFF", 4);
	put32(header + 4, 36 + dataBytes);
	memcpy(header + 8, "WAVEfmt ", 8);
	put32(header + 16, 16);
	put16(header + 20, 1);
	put16(header + 22, channels);
	put32(header + 24, rate);
	put32(header + 28, rate * channels * bits / 8);
	put16(header + 32, channels * bits / 8);
	put16(header + 34, bits);
	memcpy(header + 36, "data", 4);
	put32(header + 40, dataBytes);
	fseek(file, 0, SEEK_SET);
	fwrite(header, 1, sizeof(header), file);
}


int
main(int argc, char** argv)
{
	const char* path = kDefaultDevice;
	double seconds = 5;
	double gain = NAN;
	bool statisticsOnly = false;

	int opt;
	while ((opt = getopt(argc, argv, "d:t:g:sh")) != -1) {
		switch (opt) {
			case 'd': path = optarg; break;
			case 't': seconds = atof(optarg); break;
			case 'g': gain = atof(optarg); break;
			case 's': statisticsOnly = true; break;
			default: usage();
		}
	}
	const char* output = optind < argc ? argv[optind] : NULL;
	if (output == NULL && !statisticsOnly)
		usage();

	int fd = open(path, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "hmulti_record: cannot open %s: %s\n", path,
			strerror(errno));
		return 1;
	}

	multi_description description;
	multi_channel_info channelInfo[MAX_CHANNELS];
	memset(&description, 0, sizeof(description));
	description.info_size = sizeof(description);
	description.request_channel_count = MAX_CHANNELS;
	description.channels = channelInfo;
	if (ioctl(fd, B_MULTI_GET_DESCRIPTION, &description, sizeof(description))
			!= 0) {
		fprintf(stderr, "hmulti_record: GET_DESCRIPTION: %s\n",
			strerror(errno));
		return 1;
	}
	uint32 channels = description.input_channel_count;
	printf("device: %s (%s), %" B_PRIu32 " input channels, rates %#" B_PRIx32
		", formats %#" B_PRIx32 "\n", description.friendly_name,
		description.vendor_info, channels, description.input_rates,
		description.input_formats);
	if (channels == 0 || channels > MAX_CHANNELS
		|| (description.input_formats & (B_FMT_32BIT | B_FMT_24BIT
			| B_FMT_16BIT)) == 0) {
		fprintf(stderr, "hmulti_record: needs an input of 16 or 32 bit "
			"integers\n");
		return 1;
	}
	uint32 rate = (description.input_rates & B_SR_48000) != 0 ? 48000
		: (description.input_rates & B_SR_44100) != 0 ? 44100 : 0;
	uint32 sampleBytes = (description.input_formats
		& (B_FMT_32BIT | B_FMT_24BIT)) != 0 ? 4 : 2;

	// the gain, if the device has one and one was asked for
	if (!isnan(gain)) {
		multi_mix_control controls[32];
		multi_mix_control_info controlInfo;
		memset(&controlInfo, 0, sizeof(controlInfo));
		controlInfo.info_size = sizeof(controlInfo);
		controlInfo.control_count = 32;
		controlInfo.controls = controls;
		if (ioctl(fd, B_MULTI_LIST_MIX_CONTROLS, &controlInfo,
				sizeof(controlInfo)) == 0) {
			for (int32 i = 0; i < controlInfo.control_count; i++) {
				if ((controls[i].flags & B_MULTI_MIX_GAIN) == 0)
					continue;
				multi_mix_value value;
				memset(&value, 0, sizeof(value));
				value.id = controls[i].id;
				value.gain = gain;
				multi_mix_value_info values;
				memset(&values, 0, sizeof(values));
				values.info_size = sizeof(values);
				values.item_count = 1;
				values.values = &value;
				ioctl(fd, B_MULTI_SET_MIX, &values, sizeof(values));
			}
		}
	}
	{
		// what the gain is now
		multi_mix_control controls[32];
		multi_mix_control_info controlInfo;
		memset(&controlInfo, 0, sizeof(controlInfo));
		controlInfo.info_size = sizeof(controlInfo);
		controlInfo.control_count = 32;
		controlInfo.controls = controls;
		if (ioctl(fd, B_MULTI_LIST_MIX_CONTROLS, &controlInfo,
				sizeof(controlInfo)) == 0) {
			for (int32 i = 0; i < controlInfo.control_count; i++) {
				if ((controls[i].flags & B_MULTI_MIX_GAIN) == 0)
					continue;
				multi_mix_value value;
				memset(&value, 0, sizeof(value));
				value.id = controls[i].id;
				multi_mix_value_info values;
				memset(&values, 0, sizeof(values));
				values.info_size = sizeof(values);
				values.item_count = 1;
				values.values = &value;
				if (ioctl(fd, B_MULTI_GET_MIX, &values, sizeof(values)) == 0)
					printf("gain: %.0f dB\n", value.gain);
			}
		}
	}

	buffer_desc storage[MAX_BUFFERS][MAX_CHANNELS];
	buffer_desc* buffers[MAX_BUFFERS];
	buffer_desc playStorage[MAX_BUFFERS][MAX_CHANNELS];
	buffer_desc* playBuffers[MAX_BUFFERS];
	for (int i = 0; i < MAX_BUFFERS; i++) {
		buffers[i] = storage[i];
		playBuffers[i] = playStorage[i];
	}
	multi_buffer_list list;
	memset(&list, 0, sizeof(list));
	list.info_size = sizeof(list);
	list.request_playback_buffers = MAX_BUFFERS;
	list.request_playback_channels = description.output_channel_count;
	list.playback_buffers = playBuffers;
	list.request_record_buffers = MAX_BUFFERS;
	list.request_record_channels = channels;
	list.request_record_buffer_size = 0;
	list.record_buffers = buffers;
	if (ioctl(fd, B_MULTI_GET_BUFFERS, &list, sizeof(list)) != 0) {
		fprintf(stderr, "hmulti_record: GET_BUFFERS: %s\n", strerror(errno));
		return 1;
	}
	int32 bufferCount = list.return_record_buffers;
	uint32 frames = list.return_record_buffer_size;
	if (bufferCount <= 0 || bufferCount > MAX_BUFFERS || frames == 0
		|| list.return_record_channels != (int32)channels) {
		fprintf(stderr, "hmulti_record: the driver gave %" B_PRId32
			" record buffers of %" B_PRIu32 " frames, %" B_PRId32
			" channels\n", bufferCount, frames, list.return_record_channels);
		return 1;
	}
	printf("buffers: %" B_PRId32 " x %" B_PRIu32 " frames, stride %ld\n",
		bufferCount, frames, (long)buffers[0][0].stride);

	FILE* file = NULL;
	if (output != NULL && !statisticsOnly) {
		file = fopen(output, "wb");
		if (file == NULL) {
			fprintf(stderr, "hmulti_record: %s: %s\n", output,
				strerror(errno));
			return 1;
		}
		write_wav_header(file, channels, rate, sampleBytes * 8, 0);
	}

	double sum[MAX_CHANNELS] = {};
	double sumSquares[MAX_CHANNELS] = {};
	double peak[MAX_CHANNELS] = {};
	int64 zeros[MAX_CHANNELS] = {};
	int64 total = 0;
	int64 wanted = (int64)(seconds * rate);
	uint8* frame = (uint8*)malloc(frames * channels * sampleBytes);

	multi_buffer_info info;
	int64 exchanges = 0;
	int64 missed = 0;
	bigtime_t firstTime = 0;
	int64 firstFrames = 0;
	int64 lastFrames = 0;
	bigtime_t start = system_time();
	bigtime_t firstWall = 0;
	while (total < wanted) {
		memset(&info, 0, sizeof(info));
		info.info_size = sizeof(info);
		if (ioctl(fd, B_MULTI_BUFFER_EXCHANGE, &info, sizeof(info)) != 0) {
			fprintf(stderr, "hmulti_record: BUFFER_EXCHANGE: %s\n",
				strerror(errno));
			break;
		}
		if ((info.flags & B_MULTI_BUFFER_RECORD) == 0
			|| info.record_buffer_cycle < 0
			|| info.record_buffer_cycle >= bufferCount) {
			continue;
		}
		if (exchanges++ == 0) {
			firstTime = info.recorded_real_time;
			firstFrames = info.recorded_frames_count;
			firstWall = system_time();
		} else if (info.recorded_frames_count - lastFrames > frames)
			missed += (info.recorded_frames_count - lastFrames - frames)
				/ frames;
		lastFrames = info.recorded_frames_count;

		buffer_desc* desc = buffers[info.record_buffer_cycle];
		for (uint32 f = 0; f < frames; f++) {
			for (uint32 c = 0; c < channels; c++) {
				const char* sample = desc[c].base + f * desc[c].stride;
				double value;
				if (sampleBytes == 4) {
					int32 v = *(const int32*)sample;
					value = v / 2147483648.0;
					memcpy(frame + (f * channels + c) * 4, &v, 4);
				} else {
					int16 v = *(const int16*)sample;
					value = v / 32768.0;
					memcpy(frame + (f * channels + c) * 2, &v, 2);
				}
				sum[c] += value;
				sumSquares[c] += value * value;
				if (fabs(value) > peak[c])
					peak[c] = fabs(value);
				if (value == 0)
					zeros[c]++;
			}
		}
		if (file != NULL)
			fwrite(frame, sampleBytes * channels, frames, file);
		total += frames;
	}
	bigtime_t wall = system_time() - firstWall;
	ioctl(fd, B_MULTI_BUFFER_FORCE_STOP, NULL, 0);
	close(fd);
	free(frame);

	if (file != NULL) {
		write_wav_header(file, channels, rate, sampleBytes * 8,
			total * channels * sampleBytes);
		fclose(file);
	}

	bigtime_t elapsed = info.recorded_real_time - firstTime;
	int64 recorded = info.recorded_frames_count - firstFrames;
	printf("%" B_PRId64 " frames in %" B_PRId64 " exchanges (%" B_PRId64
		" buffers missed), %.3f s from the first exchange on (%.2f s in "
		"all)\n", total, exchanges, missed, wall / 1e6,
		(system_time() - start) / 1e6);
	printf("rate: driver clock %.1f Hz (%" B_PRId64 " frames in %" B_PRId64
		" us), wall clock %.1f Hz\n",
		elapsed > 0 ? recorded * 1e6 / elapsed : 0.0, recorded, elapsed,
		wall > 0 ? (total - frames) * 1e6 / wall : 0.0);
	for (uint32 c = 0; c < channels && total > 0; c++) {
		double mean = sum[c] / total;
		double variance = sumSquares[c] / total - mean * mean;
		double rms = variance > 0 ? sqrt(variance) : 0;
		printf("channel %" B_PRIu32 ": RMS %.2f dBFS, peak %.2f dBFS, DC %+.2e,"
			" zero samples %.3f\n", c,
			rms > 0 ? 20 * log10(rms) : -999.0,
			peak[c] > 0 ? 20 * log10(peak[c]) : -999.0, mean,
			(double)zeros[c] / total);
	}
	return 0;
}
