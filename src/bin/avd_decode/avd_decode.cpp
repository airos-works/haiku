/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The test of the M1's video decoder (apple_avd): decodes an H.264 Annex B
 * file and prints FFmpeg's framemd5 of the pictures (NV12, as
 * "ffmpeg -i f.264 -pix_fmt nv12 -f framemd5" does), or compares them with
 * such a file. Without the device (-f) it prints the instruction words of
 * every picture instead.
 *
 *	avd_decode [-c ref.framemd5] [-o out.nv12] [-n pictures] [-q] [-f] file
 */


#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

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


int
main(int argc, char** argv)
{
	const char* reference = NULL;
	const char* output = NULL;
	uint32 limit = 0;
	bool fake = false;
	int option;
	while ((option = getopt(argc, argv, "c:o:n:qf")) != -1) {
		switch (option) {
			case 'c': reference = optarg; break;
			case 'o': output = optarg; break;
			case 'n': limit = strtoul(optarg, NULL, 10); break;
			case 'q': sQuiet = true; break;
			case 'f': fake = sFake = true; break;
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
