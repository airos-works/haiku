/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The test of the M1's video decoder (apple_avd): decodes an H.264 Annex B
 * file and prints FFmpeg's framemd5 of the pictures (NV12, as
 * "ffmpeg -i f.264 -pix_fmt nv12 -f framemd5" does), or compares them with
 * such a file. Without the device (-f) it prints the instruction words of
 * every picture instead. With -m it decodes the first video track of any
 * file through the Media Kit instead (BMediaFile, as MediaPlayer does) and
 * says which decoder did it, how fast and at what processor cost
 * (APPLE_AVD_SOFTWARE=1 in the environment: the FFmpeg add-on's).
 *
 *	avd_decode [-c ref.framemd5] [-o out.nv12] [-n pictures] [-q] [-f] file
 *	avd_decode -m 422|rgb32|nv12|i420 [-n pictures] file
 */


#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

#include <Entry.h>
#include <MediaFile.h>
#include <MediaTrack.h>

#include "AvdDecoder.h"
#include "bits.h"
#include "md5.h"


static std::vector<std::string> sReference;
static FILE* sOutput = NULL;
static uint32 sPictures = 0;
static uint32 sMismatches = 0;
static bool sQuiet = false;
static bool sFake = false;
static std::vector<uint8> sBuffer;


static void
read_reference(const char* path)
{
	FILE* file = fopen(path, "r");
	if (file == NULL) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		exit(1);
	}
	char line[512];
	while (fgets(line, sizeof(line), file) != NULL) {
		if (line[0] == '#')
			continue;
		char* hash = strrchr(line, ',');
		if (hash == NULL)
			continue;
		hash++;
		while (*hash == ' ')
			hash++;
		hash[32] = '\0';
		sReference.push_back(hash);
	}
	fclose(file);
}


static void
take_pictures(AvdDecoder& decoder)
{
	AvdDecoder::Picture picture;
	while (decoder.NextPicture(picture)) {
		size_t size = (size_t)picture.width * picture.height
			+ (size_t)picture.width * ((picture.height + 1) / 2);
		sBuffer.resize(size);
		decoder.CopyPlanes(picture, sBuffer.data(), picture.width, true);
		decoder.ReleasePicture(picture);

		Md5 md5;
		char hex[33];
		md5_init(&md5);
		md5_update(&md5, sBuffer.data(), size);
		md5_final(&md5, hex);
		if (sFake)
			continue;
		if (sOutput != NULL)
			fwrite(sBuffer.data(), 1, size, sOutput);

		bool match = true;
		if (!sReference.empty()) {
			match = sPictures < sReference.size()
				&& sReference[sPictures] == hex;
			if (!match)
				sMismatches++;
		}
		if (!sQuiet || !match) {
			printf("0, %10u, %10u, 1, %8zu, %s%s%s\n", (unsigned)sPictures,
				(unsigned)sPictures, size, hex,
				picture.corrupt ? " corrupt" : "",
				sReference.empty() ? "" : match ? "" : " MISMATCH");
		}
		sPictures++;
	}
}


static bigtime_t
team_cpu_time()
{
	team_usage_info usage;
	if (get_team_usage_info(B_CURRENT_TEAM, B_TEAM_USAGE_SELF, &usage)
			!= B_OK) {
		return 0;
	}
	return usage.user_time + usage.kernel_time;
}


//!	The first video track through the Media Kit (sunxi_cedar's media_probe).
static int
media_kit_decode(const char* path, const char* spaceName, int64 wanted)
{
	color_space space = B_YCbCr422;
	if (strcmp(spaceName, "rgb32") == 0)
		space = B_RGB32;
	else if (strcmp(spaceName, "nv12") == 0)
		space = (color_space)0x4e563132;
	else if (strcmp(spaceName, "i420") == 0)
		space = (color_space)0x49343230;

	entry_ref ref;
	if (get_ref_for_path(path, &ref) != B_OK) {
		fprintf(stderr, "%s: not found\n", path);
		return 1;
	}
	BMediaFile file(&ref);
	if (file.InitCheck() != B_OK) {
		fprintf(stderr, "%s: %s\n", path, strerror(file.InitCheck()));
		return 1;
	}
	for (int32 i = 0; i < file.CountTracks(); i++) {
		BMediaTrack* track = file.TrackAt(i);
		media_format encoded;
		if (track == NULL || track->EncodedFormat(&encoded) != B_OK
			|| encoded.type != B_MEDIA_ENCODED_VIDEO) {
			if (track != NULL)
				file.ReleaseTrack(track);
			continue;
		}
		uint32 width = encoded.u.encoded_video.output.display.line_width;
		uint32 height = encoded.u.encoded_video.output.display.line_count;
		media_format decoded;
		decoded.type = B_MEDIA_RAW_VIDEO;
		decoded.u.raw_video = media_raw_video_format::wildcard;
		decoded.u.raw_video.display.format = space;
		decoded.u.raw_video.display.line_width = width;
		decoded.u.raw_video.display.line_count = height;
		status_t status = track->DecodedFormat(&decoded);
		media_codec_info info;
		memset(&info, 0, sizeof(info));
		track->GetCodecInfo(&info);
		printf("track %d: %ux%u, decoder \"%s\" (%s), output %#x, %u bytes "
			"a row: %s\n", (int)i, (unsigned)width, (unsigned)height,
			info.pretty_name, info.short_name,
			(unsigned)decoded.u.raw_video.display.format,
			(unsigned)decoded.u.raw_video.display.bytes_per_row,
			strerror(status));
		if (status != B_OK)
			return 1;

		size_t size = (size_t)decoded.u.raw_video.display.bytes_per_row
			* height * 2;
		uint8* buffer = (uint8*)malloc(size);
		bigtime_t start = system_time();
		bigtime_t cpuStart = team_cpu_time();
		int64 pictures = 0;
		while (wanted == 0 || pictures < wanted) {
			int64 count = 0;
			media_header header;
			status = track->ReadFrames(buffer, &count, &header);
			if (status != B_OK)
				break;
			pictures += count;
		}
		bigtime_t elapsed = system_time() - start;
		bigtime_t cpu = team_cpu_time() - cpuStart;
		printf("%d pictures in %.3f s: %.1f pictures/s, processor %.3f s "
			"(%.0f %% of one core)%s%s\n", (int)pictures, elapsed / 1000000.0,
			pictures * 1000000.0 / (elapsed > 0 ? elapsed : 1),
			cpu / 1000000.0, 100.0 * cpu / (elapsed > 0 ? elapsed : 1),
			status != B_OK ? ", ended: " : "",
			status != B_OK ? strerror(status) : "");
		free(buffer);
		file.ReleaseTrack(track);
		return 0;
	}
	fprintf(stderr, "%s: no video track\n", path);
	return 1;
}


int
main(int argc, char** argv)
{
	const char* reference = NULL;
	const char* output = NULL;
	uint32 limit = 0;
	bool fake = false;
	const char* mediaKit = NULL;
	int option;
	while ((option = getopt(argc, argv, "c:o:n:qfm:")) != -1) {
		switch (option) {
			case 'c': reference = optarg; break;
			case 'o': output = optarg; break;
			case 'n': limit = strtoul(optarg, NULL, 10); break;
			case 'q': sQuiet = true; break;
			case 'f': fake = sFake = true; break;
			case 'm': mediaKit = optarg; break;
			default:
				fprintf(stderr, "usage: %s [-c ref.framemd5] [-o out.nv12] "
					"[-n pictures] [-q] [-f] file.264\n", argv[0]);
				return 1;
		}
	}
	if (optind >= argc) {
		fprintf(stderr, "usage: %s [-c ref.framemd5] [-o out.nv12] "
			"[-n pictures] [-q] [-f] file.264\n", argv[0]);
		return 1;
	}
	if (mediaKit != NULL)
		return media_kit_decode(argv[optind], mediaKit, limit);
	if (reference != NULL)
		read_reference(reference);
	if (output != NULL) {
		sOutput = fopen(output, "wb");
		if (sOutput == NULL) {
			fprintf(stderr, "%s: %s\n", output, strerror(errno));
			return 1;
		}
	}

	FILE* file = fopen(argv[optind], "rb");
	if (file == NULL) {
		fprintf(stderr, "%s: %s\n", argv[optind], strerror(errno));
		return 1;
	}
	std::vector<uint8> stream;
	uint8 chunk[65536];
	size_t got;
	while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0)
		stream.insert(stream.end(), chunk, chunk + got);
	fclose(file);

	AvdDecoder decoder;
	status_t status = decoder.Open(fake);
	if (status != B_OK) {
		fprintf(stderr, "%s\n", decoder.Error());
		return 1;
	}

	bigtime_t start = system_time();
	size_t position = 0;
	const uint8_t* nal;
	size_t size;
	int64 pts = 0;
	while (annexb_next(stream.data(), stream.size(), &position, &nal, &size)) {
		status = decoder.PutNal(nal, size, pts++);
		if (status != B_OK) {
			fprintf(stderr, "stopped: %s\n", decoder.Error());
			break;
		}
		take_pictures(decoder);
		if (limit != 0 && decoder.PicturesDecoded()
				+ decoder.PicturesFailed() >= limit) {
			break;
		}
	}
	decoder.Drain();
	take_pictures(decoder);
	bigtime_t elapsed = system_time() - start;

	if (fake) {
		const std::vector<std::vector<uint32> >& recorded
			= decoder.Device().Recorded();
		for (size_t i = 0; i < recorded.size(); i++) {
			printf("picture %zu: %zu words\n", i, recorded[i].size());
			for (size_t j = 0; j < recorded[i].size(); j++)
				printf("  %08x\n", (unsigned)recorded[i][j]);
		}
		return 0;
	}

	uint32 decoded = decoder.PicturesDecoded();
	fprintf(stderr, "%u pictures decoded, %u failed, %u out; %.1f ms, "
		"%.1f pictures/s; pipe %.2f ms a picture\n", (unsigned)decoded,
		(unsigned)decoder.PicturesFailed(), (unsigned)sPictures,
		elapsed / 1000.0, decoded * 1000000.0 / (elapsed > 0 ? elapsed : 1),
		decoded > 0 ? decoder.PipeTime() / 1000.0 / decoded : 0.0);
	if (sOutput != NULL)
		fclose(sOutput);
	if (reference != NULL) {
		bool pass = sMismatches == 0 && sPictures == sReference.size()
			&& decoder.PicturesFailed() == 0;
		printf("%s: %u of %zu pictures match\n", pass ? "PASS" : "FAIL",
			(unsigned)(sPictures - sMismatches), sReference.size());
		return pass ? 0 : 2;
	}
	return decoder.PicturesFailed() == 0 ? 0 : 2;
}
