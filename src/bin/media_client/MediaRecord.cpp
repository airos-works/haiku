/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "MediaRecord.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <MediaRecorder.h>
#include <MediaRoster.h>


struct RecordStatistics {
	media_raw_audio_format	format;
	uint64					bytes;
	uint32					buffers;
	float					peak[8];
	double					sum[8];
	double					squares[8];
	uint64					samples[8];
	bigtime_t				first_time;
	bigtime_t				last_time;
	uint64					last_bytes;
	FILE*					file;
};


/*!	Each buffer from the audio input: its size, and the peak and the RMS of
	each channel, as a fraction of full scale; with a file, the samples. */
static void
record_hook(void* cookie, bigtime_t timestamp, void* data, size_t size,
	const media_format& format)
{
	RecordStatistics& statistics = *(RecordStatistics*)cookie;
	const media_raw_audio_format& raw = format.u.raw_audio;
	statistics.format = raw;
	if (statistics.buffers == 0)
		statistics.first_time = timestamp;
	statistics.last_time = timestamp;
	statistics.last_bytes = size;
	statistics.bytes += size;
	statistics.buffers++;
	if (statistics.file != NULL)
		fwrite(data, 1, size, statistics.file);
	uint32 channels = raw.channel_count;
	if (channels == 0 || channels > 8)
		return;
	size_t count = 0;
	uint32 sampleSize = raw.format & media_raw_audio_format::B_AUDIO_SIZE_MASK;
	if (sampleSize != 0)
		count = size / sampleSize;
	for (size_t i = 0; i < count; i++) {
		float value;
		if (raw.format == media_raw_audio_format::B_AUDIO_SHORT)
			value = ((const int16*)data)[i] / 32768.0f;
		else if (raw.format == media_raw_audio_format::B_AUDIO_INT)
			value = ((const int32*)data)[i] / 2147483648.0f;
		else if (raw.format == media_raw_audio_format::B_AUDIO_FLOAT)
			value = ((const float*)data)[i];
		else
			return;
		uint32 channel = i % channels;
		if (fabsf(value) > statistics.peak[channel])
			statistics.peak[channel] = fabsf(value);
		statistics.sum[channel] += value;
		statistics.squares[channel] += (double)value * value;
		statistics.samples[channel]++;
	}
}


static void
put32(uint8* p, uint32 value)
{
	for (int i = 0; i < 4; i++)
		p[i] = value >> (8 * i);
}


/*!	A WAV header for what was recorded: integers as PCM, floats as IEEE
	floats. */
static void
write_wav_header(FILE* file, const media_raw_audio_format& raw, uint64 bytes)
{
	uint32 sampleSize = raw.format & media_raw_audio_format::B_AUDIO_SIZE_MASK;
	uint8 header[44];
	memcpy(header, "RIFF", 4);
	put32(header + 4, 36 + bytes);
	memcpy(header + 8, "WAVEfmt ", 8);
	put32(header + 16, 16);
	uint16 tag = raw.format == media_raw_audio_format::B_AUDIO_FLOAT ? 3 : 1;
	header[20] = tag;
	header[21] = 0;
	header[22] = raw.channel_count;
	header[23] = 0;
	put32(header + 24, (uint32)raw.frame_rate);
	put32(header + 28, (uint32)raw.frame_rate * raw.channel_count * sampleSize);
	header[32] = raw.channel_count * sampleSize;
	header[33] = 0;
	header[34] = sampleSize * 8;
	header[35] = 0;
	memcpy(header + 36, "data", 4);
	put32(header + 40, bytes);
	fseek(file, 0, SEEK_SET);
	fwrite(header, 1, sizeof(header), file);
}


/*!	Records \a duration from the system's audio input, as Sound Recorder
	connects to it, and says what came: the format, how many frames, each
	channel's peak. */
int
media_record(bigtime_t duration, const char* path)
{
	BMediaRoster* roster = BMediaRoster::Roster();
	media_node input;
	status_t status = roster->GetAudioInput(&input);
	if (status != B_OK) {
		printf("No audio input: %s\n", strerror(status));
		return 2;
	}
	media_output output;
	int32 count = 0;
	status = roster->GetFreeOutputsFor(input, &output, 1, &count,
		B_MEDIA_RAW_AUDIO);
	if (status != B_OK || count < 1) {
		printf("The audio input has no free output: %s\n",
			strerror(status != B_OK ? status : B_BUSY));
		roster->ReleaseNode(input);
		return 2;
	}

	BMediaRecorder recorder("media_client", B_MEDIA_RAW_AUDIO);
	if (recorder.InitCheck() != B_OK) {
		printf("No recorder: %s\n", strerror(recorder.InitCheck()));
		roster->ReleaseNode(input);
		return 2;
	}
	RecordStatistics statistics;
	memset(&statistics, 0, sizeof(statistics));
	if (path != NULL) {
		statistics.file = fopen(path, "wb");
		if (statistics.file == NULL) {
			printf("%s: %s\n", path, strerror(errno));
			roster->ReleaseNode(input);
			return 2;
		}
		// the header, once it is known what came
		uint8 header[44] = {};
		fwrite(header, 1, sizeof(header), statistics.file);
	}
	media_format format;
	format.type = B_MEDIA_RAW_AUDIO;
	format.u.raw_audio = output.format.u.raw_audio;
	recorder.SetHooks(record_hook, NULL, &statistics);
	status = recorder.Connect(input, &output, &format);
	if (status == B_OK)
		status = recorder.Start();
	if (status != B_OK) {
		printf("Recording does not start: %s\n", strerror(status));
		recorder.SetHooks(NULL, NULL, NULL);
		roster->ReleaseNode(input);
		return 2;
	}
	printf("Recording from \"%s\" for %g s...\n", input.node != 0
		? output.name : "?", duration / 1000000.0);
	snooze(duration);
	recorder.Stop();
	recorder.Disconnect();
	recorder.SetHooks(NULL, NULL, NULL);
	roster->ReleaseNode(input);

	const media_raw_audio_format& raw = statistics.format;
	uint32 frameSize = raw.channel_count
		* (raw.format & media_raw_audio_format::B_AUDIO_SIZE_MASK);
	printf("%" B_PRIu32 " buffers, %" B_PRIu64 " frames at %g Hz, %" B_PRIu32
		" channels, format %#" B_PRIx32 "; peaks:", statistics.buffers,
		frameSize != 0 ? statistics.bytes / frameSize : 0, raw.frame_rate,
		raw.channel_count, raw.format);
	for (uint32 channel = 0; channel < raw.channel_count && channel < 8;
			channel++)
		printf(" %.4f", statistics.peak[channel]);
	printf("\n");
	if (statistics.buffers > 1 && frameSize != 0
		&& statistics.last_time > statistics.first_time) {
		// by the buffers' time stamps: all but the last one's frames
		// between the first and the last
		uint64 frames = (statistics.bytes - statistics.last_bytes) / frameSize;
		printf("rate by the time stamps: %.1f Hz\n", frames * 1000000.0
			/ (statistics.last_time - statistics.first_time));
	}
	for (uint32 channel = 0; channel < raw.channel_count && channel < 8;
			channel++) {
		uint64 count = statistics.samples[channel];
		if (count == 0)
			continue;
		double mean = statistics.sum[channel] / count;
		double variance = statistics.squares[channel] / count - mean * mean;
		double rms = variance > 0 ? sqrt(variance) : 0;
		printf("channel %" B_PRIu32 ": RMS %.2f dBFS, peak %.2f dBFS\n",
			channel, rms > 0 ? 20 * log10(rms) : -999.0,
			statistics.peak[channel] > 0
				? 20 * log10(statistics.peak[channel]) : -999.0);
	}
	if (statistics.file != NULL) {
		write_wav_header(statistics.file, raw, statistics.bytes);
		fclose(statistics.file);
		printf("written to %s\n", path);
	}
	return statistics.buffers > 0 ? 0 : 1;
}
