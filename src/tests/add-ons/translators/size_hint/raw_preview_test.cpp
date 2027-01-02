/*
 * Copyright 2027, air/OS.
 * Distributed under the terms of the MIT License.
 */

// With arguments: raw_preview_test <new translator dir> <old translator dir> <files...>
// Compare the new thumbnails with the old translator on the same files.

#include <Application.h>
#include <Bitmap.h>
#include <BitmapStream.h>
#include <File.h>
#include <TranslatorRoster.h>
#include <TranslatorSizeHint.h>

#include <stdio.h>
#include <string.h>

#include "RawPreview.h"


static bool
test_preview()
{
	if (preview_orientation(0) != 1 || preview_orientation(5) != 8
		|| preview_orientation(6) != 6 || preview_orientation(3) != 0
		|| preview_orientation(99) != 0)
		return false;

	if (!preview_matches(4288, 2848, 4320, 2868)
		|| !preview_matches(2000, 3008, 2014, 3039)
		|| preview_matches(3008, 2000, 2014, 3039)
		|| preview_matches(640, 480, 3881, 2607)
		|| preview_matches(0, 0, 0, 0))
		return false;

	uint8 pixels[10 * 6 * 4];
	memset(pixels, 200, sizeof(pixels));
	if (preview_has_border(pixels, 10, 6))
		return false;
	memset(pixels, 10, 10 * 4);
	if (!preview_has_border(pixels, 10, 6))
		return false;
	memset(pixels, 200, sizeof(pixels));
	for (int y = 0; y < 6; y++)
		memset(pixels + (y * 10 + 9) * 4, 0, 4);
	return preview_has_border(pixels, 10, 6);
}


static status_t
translate(BTranslatorRoster& roster, const char* path, BMessage& options,
	BBitmapStream& bitmap)
{
	BFile file(path, B_READ_ONLY);
	if (file.InitCheck() != B_OK)
		return file.InitCheck();
	return roster.Translate(&file, NULL, &options, &bitmap, B_TRANSLATOR_BITMAP);
}


static int
brightness(const BBitmap* bitmap, int x, int y)
{
	// Compare a 32 x 32 grid in normalized picture coordinates.
	int width = bitmap->Bounds().IntegerWidth() + 1;
	int height = bitmap->Bounds().IntegerHeight() + 1;
	const uint8* pixel = (const uint8*)bitmap->Bits()
		+ ((2 * y + 1) * height / 64) * bitmap->BytesPerRow()
		+ ((2 * x + 1) * width / 64) * 4;
	return pixel[0] + 2 * pixel[1] + pixel[2];
}


static bool
compare(BTranslatorRoster& roster, BTranslatorRoster& old, const char* path,
	int& decoded)
{
	const int32 hint = 256;
	BMessage options;
	options.AddInt32(B_TRANSLATOR_EXT_SIZE_HINT, hint);
	BBitmapStream small;
	bigtime_t start = system_time();
	status_t status = translate(roster, path, options, small);
	bigtime_t elapsed = system_time() - start;

	BMessage half;
	half.AddInt32(B_TRANSLATOR_EXT_SIZE_HINT, hint);
	BBitmapStream reference;
	start = system_time();
	status_t referenceStatus = translate(old, path, half, reference);
	bigtime_t referenceTime = system_time() - start;
	if (status != B_OK || referenceStatus != B_OK) {
		printf("%s: hint %s, reference %s\n", path, strerror(status),
			strerror(referenceStatus));
		return status == referenceStatus && status != B_ENTRY_NOT_FOUND;
	}

	int32 width = options.GetInt32(B_TRANSLATOR_EXT_FULL_WIDTH, 0);
	int32 height = options.GetInt32(B_TRANSLATOR_EXT_FULL_HEIGHT, 0);
	BBitmap* a = NULL;
	BBitmap* b = NULL;
	small.DetachBitmap(&a);
	reference.DetachBitmap(&b);
	if (a == NULL || b == NULL) {
		delete a;
		delete b;
		return false;
	}

	int32 w = a->Bounds().IntegerWidth() + 1;
	int32 h = a->Bounds().IntegerHeight() + 1;
	int32 rw = b->Bounds().IntegerWidth() + 1;
	int32 rh = b->Bounds().IntegerHeight() + 1;
	decoded++;
	bool ok = max_c(w, h) >= hint && (w > h) == (rw > rh)
		&& width == half.GetInt32(B_TRANSLATOR_EXT_FULL_WIDTH, -1)
		&& height == half.GetInt32(B_TRANSLATOR_EXT_FULL_HEIGHT, -1)
		&& a->ColorSpace() == B_RGB32 && b->ColorSpace() == B_RGB32;
	// A double rotation or the wrong quarter-turn makes the upside-down
	// reference a better match, even with different camera tone curves.
	if (ok) {
		int score = 0;
		for (int y = 0; y < 32; y++) {
			for (int x = 0; x < 32; x++) {
				int value = brightness(a, x, y);
				score += value * (brightness(b, x, y)
					- brightness(b, 31 - x, 31 - y));
			}
		}
		ok = score >= 0;
	}
	printf("%s: %dx%d vs %dx%d, full %dx%d, %lld vs %lld us %s\n",
		path, w, h, rw, rh, width, height, (long long)elapsed,
		(long long)referenceTime, ok ? "ok" : "FAILED");
	delete a;
	delete b;
	return ok;
}


int
main(int argc, char** argv)
{
	if (!test_preview()) {
		fprintf(stderr, "Preview geometry or border check failed\n");
		return 1;
	}
	if (argc == 1)
		return 0;

	BApplication app("application/x-vnd.Haiku-raw_preview_test");
	BTranslatorRoster roster;
	BTranslatorRoster old;
	if (argc < 4 || roster.AddTranslators(argv[1]) != B_OK
		|| old.AddTranslators(argv[2]) != B_OK)
		return 1;
	bool ok = true;
	int decoded = 0;
	for (int i = 3; i < argc; i++) {
		if (!compare(roster, old, argv[i], decoded))
			ok = false;
		fflush(stdout);
	}
	return ok && decoded > 0 ? 0 : 1;
}
