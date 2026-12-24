/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The alpha blending of whole rows in app_server gives the same pixels as the
	plain loops, for all combinations of source, destination and alpha, for all
	short lengths and alignments, and does not touch what is around the row.

	With -t it also says how long both take.
*/


#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include <OS.h>

#include "BlendRows.h"


static const int32 kGuard = 4;
static int32 sFailures = 0;
static uint32 sSeed = 1;


static uint8
random_byte()
{
	sSeed = sSeed * 1103515245 + 12345;
	return sSeed >> 16;
}


enum {
	BITMAP,
	COLOR,
	CONSTANT,
	PIXELS,
	FUNCTIONS
};

static const char* const kNames[] = { "bitmap with alpha", "one color",
	"window with one alpha", "window with alpha" };


static void
blend(int32 function, bool plain, uint8* dst, const uint8* src, uint8 alpha,
	int32 count)
{
	const uint8 color[4] = { (uint8)((src[0] * alpha) >> 8),
		(uint8)((src[1] * alpha) >> 8), (uint8)((src[2] * alpha) >> 8), 0 };
	switch (function) {
		case BITMAP:
			if (plain)
				BlendRows::Plain::BlendBitmap(dst, src, count);
			else
				BlendRows::BlendBitmap(dst, src, count);
			break;
		case COLOR:
			if (plain)
				BlendRows::Plain::BlendColor(dst, color, 255 - alpha, count);
			else
				BlendRows::BlendColor(dst, color, 255 - alpha, count);
			break;
		case CONSTANT:
			if (plain)
				BlendRows::Plain::BlendConstant(dst, src, alpha, count);
			else
				BlendRows::BlendConstant(dst, src, alpha, count);
			break;
		case PIXELS:
			if (plain)
				BlendRows::Plain::BlendPixels(dst, src, alpha, count);
			else
				BlendRows::BlendPixels(dst, src, alpha, count);
			break;
	}
}


static bool
compare(int32 function, const std::vector<uint8>& dst,
	const std::vector<uint8>& src, int32 offset, uint8 alpha, int32 count)
{
	std::vector<uint8> expected(dst);
	std::vector<uint8> result(dst);
	blend(function, true, &expected[offset], &src[offset], alpha, count);
	blend(function, false, &result[offset], &src[offset], alpha, count);
	if (expected == result)
		return true;

	for (size_t i = 0; i < result.size(); i++) {
		if (expected[i] == result[i])
			continue;
		printf("FAIL: %s, alpha %d, %d pixels: byte %d is %d, not %d\n",
			kNames[function], alpha, (int)count, (int)i - (int)offset,
			result[i], expected[i]);
		sFailures++;
		break;
	}
	return false;
}


static void
test_values(int32 function)
{
	// a row of all values of a channel, each with all of the destination's
	const int32 count = 256 * 256;
	std::vector<uint8> dst(count * 4), src(count * 4);
	for (int32 i = 0; i < count; i++) {
		src[i * 4] = i & 0xff;
		src[i * 4 + 1] = 255 - (i & 0xff);
		src[i * 4 + 2] = (i & 0xff) ^ 0x55;
		dst[i * 4] = i >> 8;
		dst[i * 4 + 1] = i >> 8;
		dst[i * 4 + 2] = i >> 8;
		dst[i * 4 + 3] = i;
	}
	bool ok = true;
	for (int32 alpha = 0; alpha < 256 && ok; alpha++) {
		for (int32 i = 0; i < count; i++)
			src[i * 4 + 3] = alpha;
		if (function == COLOR) {
			for (int32 color = 0; color < 256 && ok; color += 51) {
				src[0] = src[1] = src[2] = color;
				ok = compare(function, dst, src, 0, alpha, count);
			}
		} else {
			ok = compare(function, dst, src, 0,
				function == PIXELS ? 255 : alpha, count);
		}
	}
	printf("%s: %s, all values\n", ok ? "ok  " : "FAIL", kNames[function]);
}


static void
test_rows(int32 function)
{
	bool ok = true;
	for (int32 round = 0; round < 20000 && ok; round++) {
		const int32 count = round % 37 + 1;
		// pixels are aligned to four bytes, and rows to nothing more
		const int32 offset = (kGuard + round % 5) * 4;
		std::vector<uint8> dst(offset + (count + kGuard) * 4);
		std::vector<uint8> src(dst.size());
		for (size_t i = 0; i < dst.size(); i++) {
			dst[i] = random_byte();
			src[i] = random_byte();
		}
		// runs of opaque and of clear pixels, as bitmaps have them
		const int32 kind = random_byte() % 4;
		for (size_t i = 3; i < src.size(); i += 4) {
			if (kind == 0 || (kind == 1 && random_byte() < 200))
				src[i] = 255;
			else if (kind == 2 && random_byte() < 200)
				src[i] = 0;
		}
		ok = compare(function, dst, src, offset, random_byte(), count);
	}
	printf("%s: %s, short rows\n", ok ? "ok  " : "FAIL", kNames[function]);
}


static void
measure(int32 function)
{
	const int32 count = 1024;
	const int32 rounds = 20000;
	std::vector<uint8> dst(count * 4), src(count * 4);
	for (size_t i = 0; i < dst.size(); i++) {
		dst[i] = random_byte();
		src[i] = random_byte();
	}
	bigtime_t times[2];
	for (int32 plain = 0; plain < 2; plain++) {
		bigtime_t time = system_time();
		for (int32 i = 0; i < rounds; i++)
			blend(function, plain != 0, &dst[0], &src[0], 100, count);
		times[plain] = system_time() - time;
	}
	printf("      %s: %.2f ns per pixel, plain %.2f ns\n", kNames[function],
		times[0] * 1000.0 / rounds / count, times[1] * 1000.0 / rounds / count);
}


int
main(int argc, char** argv)
{
	alarm(120);
	for (int32 function = 0; function < FUNCTIONS; function++) {
		test_values(function);
		test_rows(function);
		if (argc > 1 && strcmp(argv[1], "-t") == 0)
			measure(function);
	}
	printf("%s\n", sFailures == 0 ? "all tests passed" : "some tests failed");
	return sFailures == 0 ? 0 : 1;
}
