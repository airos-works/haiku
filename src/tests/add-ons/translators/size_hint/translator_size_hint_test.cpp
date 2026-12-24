/*
 * Copyright 2026 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Reads generated pictures with the translators, at full size and with
	B_TRANSLATOR_EXT_SIZE_HINT, and compares: the small one has to be the same
	picture, the same way up, and at least as large as asked for. Also reads
	damaged files, and looks for memory that is not freed.
*/


#include <math.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <initializer_list>
#include <string>
#include <vector>

#include <Application.h>
#include <Bitmap.h>
#include <BitmapStream.h>
#include <DataIO.h>
#include <OS.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>

#include <TranslatorSizeHint.h>

#ifdef WITH_LIBAVIF
#	include <avif/avif.h>
#endif


#ifndef B_AVIF_FORMAT
#	define B_AVIF_FORMAT 'AVIF'
#endif

typedef std::vector<uint8> Data;

static int32 sChecks = 0;
static int32 sFailures = 0;


static bool
check(bool ok, const char* format, ...)
{
	sChecks++;
	if (ok)
		return true;

	sFailures++;
	printf("FAILED: ");
	va_list args;
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
	return false;
}


struct Picture {
	int32	width;
	int32	height;
	int32	fullWidth;
	int32	fullHeight;
	std::vector<float> pixels;
		// blue, green, red

	const float* At(int32 x, int32 y) const
	{
		return &pixels[(size_t)(y * width + x) * 3];
	}
};


static status_t
watchdog(void*)
{
	snooze(1800000000);
	printf("FAILED: timed out\n");
	fflush(stdout);
	_exit(1);
	return B_OK;
}


/*!	Different in each corner, with an edge, and smooth otherwise. */
static BBitmap*
create_picture(int32 width, int32 height, bool gray)
{
	BBitmap* bitmap = new BBitmap(BRect(0, 0, width - 1, height - 1),
		gray ? B_GRAY8 : B_RGB32);
	for (int32 y = 0; y < height; y++) {
		uint8* row = (uint8*)bitmap->Bits() + y * bitmap->BytesPerRow();
		for (int32 x = 0; x < width; x++) {
			float u = (float)x / width;
			float v = (float)y / height;
			float red = 230 * u;
			float green = 230 * v;
			float blue = 120 + 80 * sinf(u * 9) * cosf(v * 7);
			if (u < 0.3 && v < 0.2)
				red = green = blue = 240;
			if (gray)
				row[x] = (uint8)((red + green + blue) / 3);
			else {
				row[x * 4] = (uint8)blue;
				row[x * 4 + 1] = (uint8)green;
				row[x * 4 + 2] = (uint8)red;
				row[x * 4 + 3] = 255;
			}
		}
	}
	return bitmap;
}


static status_t
encode(int32 width, int32 height, bool gray, uint32 type, Data& data)
{
	BBitmapStream stream(create_picture(width, height, gray));
	BMallocIO output;
	status_t status = BTranslatorRoster::Default()->Translate(&stream, NULL,
		NULL, &output, type);
	if (status != B_OK)
		return status;
	const uint8* buffer = (const uint8*)output.Buffer();
	data.assign(buffer, buffer + output.BufferLength());
	return B_OK;
}


static status_t
decode(const Data& data, int32 hint, Picture* picture)
{
	BMemoryIO input(data.data(), data.size());
	BMessage options;
	if (hint > 0)
		options.AddInt32(B_TRANSLATOR_EXT_SIZE_HINT, hint);

	BBitmapStream stream;
	status_t status = BTranslatorRoster::Default()->Translate(&input, NULL,
		hint > 0 ? &options : NULL, &stream, B_TRANSLATOR_BITMAP);
	if (status != B_OK)
		return status;
	BBitmap* bitmap = NULL;
	status = stream.DetachBitmap(&bitmap);
	if (status != B_OK)
		return status;

	if (picture != NULL) {
		picture->width = bitmap->Bounds().IntegerWidth() + 1;
		picture->height = bitmap->Bounds().IntegerHeight() + 1;
		picture->fullWidth = options.GetInt32(B_TRANSLATOR_EXT_FULL_WIDTH,
			picture->width);
		picture->fullHeight = options.GetInt32(B_TRANSLATOR_EXT_FULL_HEIGHT,
			picture->height);
		picture->pixels.resize((size_t)picture->width * picture->height * 3);

		int32 pixelSize = 4;
		if (bitmap->ColorSpace() == B_RGB24)
			pixelSize = 3;
		else if (bitmap->ColorSpace() == B_GRAY8)
			pixelSize = 1;
		float* to = picture->pixels.data();
		for (int32 y = 0; y < picture->height; y++) {
			const uint8* from = (const uint8*)bitmap->Bits()
				+ y * bitmap->BytesPerRow();
			for (int32 x = 0; x < picture->width; x++) {
				for (int32 i = 0; i < 3; i++)
					*to++ = from[pixelSize == 1 ? 0 : i];
				from += pixelSize;
			}
		}
	}
	delete bitmap;
	return B_OK;
}


/*!	The mean of the picture's pixels in the given part (0 to 1) of it. */
static void
average(const Picture& picture, float left, float top, float right,
	float bottom, float* color)
{
	int32 x0 = (int32)(left * picture.width);
	int32 y0 = (int32)(top * picture.height);
	int32 x1 = max_c(x0 + 1, (int32)(right * picture.width));
	int32 y1 = max_c(y0 + 1, (int32)(bottom * picture.height));
	color[0] = color[1] = color[2] = 0;
	for (int32 y = y0; y < y1; y++) {
		for (int32 x = x0; x < x1; x++) {
			for (int32 i = 0; i < 3; i++)
				color[i] += picture.At(x, y)[i];
		}
	}
	for (int32 i = 0; i < 3; i++)
		color[i] /= (x1 - x0) * (y1 - y0);
}


static void
compare(const Picture& full, const Picture& small, const char* name)
{
	// 32 fields along either side
	const int32 kFields = 32;
	double sum = 0;
	double worst = 0;
	for (int32 y = 0; y < kFields; y++) {
		for (int32 x = 0; x < kFields; x++) {
			float a[3];
			float b[3];
			average(full, (float)x / kFields, (float)y / kFields,
				(float)(x + 1) / kFields, (float)(y + 1) / kFields, a);
			average(small, (float)x / kFields, (float)y / kFields,
				(float)(x + 1) / kFields, (float)(y + 1) / kFields, b);
			for (int32 i = 0; i < 3; i++) {
				double difference = fabs(a[i] - b[i]);
				sum += difference;
				worst = max_c(worst, difference);
			}
		}
	}
	sum /= kFields * kFields * 3;
	// fields with a part of the edge differ by as much as it is off by a part
	// of a pixel
	check(sum < 2, "%s: mean difference %g of 255", name, sum);
	check(worst < 40, "%s: largest difference %g of 255", name, worst);
}


static void
test_picture(const Data& data, int32 width, int32 height, const char* name,
	bool scales)
{
	Picture full;
	status_t status = decode(data, 0, &full);
	if (!check(status == B_OK, "%s: full size: %s", name, strerror(status)))
		return;
	check(full.width == width && full.height == height,
		"%s: full size is %d x %d", name, (int)full.width, (int)full.height);

	static const int32 kHints[] = { 1, 100, 256, 5000 };
	for (size_t i = 0; i < B_COUNT_OF(kHints); i++) {
		const int32 hint = kHints[i];
		Picture small;
		status = decode(data, hint, &small);
		if (!check(status == B_OK, "%s: hint %d: %s", name, (int)hint,
				strerror(status)))
			continue;

		const int32 longer = max_c(small.width, small.height);
		check(longer >= min_c(hint, max_c(width, height)),
			"%s: hint %d gave %d x %d", name, (int)hint, (int)small.width,
			(int)small.height);
		check(small.fullWidth == width && small.fullHeight == height,
			"%s: hint %d: size of the picture is %d x %d", name, (int)hint,
			(int)small.fullWidth, (int)small.fullHeight);
		// each side is rounded to a pixel
		check(fabs((double)small.width * height / width - small.height) <= 1.01
				|| fabs((double)small.height * width / height - small.width)
					<= 1.01,
			"%s: hint %d gave %d x %d", name, (int)hint, (int)small.width,
			(int)small.height);
		if (scales && hint == 256) {
			check(longer <= 2 * hint + 1, "%s: hint %d gave %d x %d", name,
				(int)hint, (int)small.width, (int)small.height);
		}
		if (longer >= 256) {
			char title[100];
			snprintf(title, sizeof(title), "%s, %d x %d", name,
				(int)small.width, (int)small.height);
			compare(full, small, title);
		}
	}
}


/*!	Puts an EXIF segment with nothing but the orientation behind the first two
	bytes of the JPEG file.
*/
static Data
with_orientation(const Data& data, uint8 orientation)
{
	const uint8 segment[] = { 0xff, 0xe1, 0, 34, 'E', 'x', 'i', 'f', 0, 0,
		'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 0x01, 3, 0, 1, 0, 0, 0,
		orientation, 0, 0, 0, 0, 0, 0, 0 };
	Data result(data.begin(), data.begin() + 2);
	result.insert(result.end(), segment, segment + sizeof(segment));
	result.insert(result.end(), data.begin() + 2, data.end());
	return result;
}


static void
test_turned(const Data& turned, const Picture& upright, int32 orientation,
	const char* title, int32 maxDifferent = 0)
{
	const int32 width = orientation > 4 ? upright.height : upright.width;
	const int32 height = orientation > 4 ? upright.width : upright.height;

	Picture picture;
	if (!check(decode(turned, 0, &picture) == B_OK, "%s: not read", title))
		return;
	if (!check(picture.width == width && picture.height == height,
			"%s: %d x %d", title, (int)picture.width, (int)picture.height))
		return;

	// The full size has to have the very same pixels.
	int32 different = 0;
	for (int32 y = 0; y < height; y++) {
		for (int32 x = 0; x < width; x++) {
			// EXIF 2.3, 4.6.4: where row 0 and column 0 are
			int32 fromX = x;
			int32 fromY = y;
			switch (orientation) {
				case 2: fromX = width - 1 - x; break;
				case 3: fromX = width - 1 - x; fromY = height - 1 - y;
					break;
				case 4: fromY = height - 1 - y; break;
				case 5: fromX = y; fromY = x; break;
				case 6: fromX = y; fromY = width - 1 - x; break;
				case 7: fromX = height - 1 - y; fromY = width - 1 - x;
					break;
				case 8: fromX = height - 1 - y; fromY = x; break;
			}
			if (memcmp(picture.At(x, y), upright.At(fromX, fromY),
					3 * sizeof(float)) != 0)
				different++;
		}
	}
	check(different <= maxDifferent, "%s: %d pixels are wrong", title,
		(int)different);

	test_picture(turned, width, height, title, true);
}


static void
test_orientation(const Data& data, const char* name,
	Data (*with)(const Data&, uint8) = &with_orientation)
{
	Picture upright;
	if (!check(decode(data, 0, &upright) == B_OK, "%s: not read", name))
		return;

	for (int32 orientation = 0; orientation <= 9; orientation++) {
		char title[100];
		snprintf(title, sizeof(title), "%s, orientation %d", name,
			(int)orientation);
		test_turned(with(data, orientation), upright,
			orientation < 1 || orientation > 8 ? 1 : orientation, title);
	}
}


/*!	Turns the WebP file with nothing but a picture into the extended format,
	with an EXIF chunk that comes last.
*/
static Data
webp_with_orientation(const Data& data, uint8 orientation)
{
	Data result;
	Picture picture;
	if (decode(data, 0, &picture) != B_OK)
		return result;

	const uint32 width = picture.width - 1;
	const uint32 height = picture.height - 1;
	const uint8 features[] = { 'V', 'P', '8', 'X', 10, 0, 0, 0, 0x08, 0, 0, 0,
		(uint8)width, (uint8)(width >> 8), (uint8)(width >> 16),
		(uint8)height, (uint8)(height >> 8), (uint8)(height >> 16) };
	const uint8 exif[] = { 'E', 'X', 'I', 'F', 26, 0, 0, 0,
		'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 0x01, 0x12, 0, 3, 0, 0, 0, 1,
		0, orientation, 0, 0, 0, 0, 0, 0 };

	result.assign(data.begin(), data.begin() + 12);
	result.insert(result.end(), features, features + sizeof(features));
	result.insert(result.end(), data.begin() + 12, data.end());
	if (result.size() % 2 != 0)
		result.push_back(0);
	result.insert(result.end(), exif, exif + sizeof(exif));
	const uint32 size = result.size() - 8;
	for (int32 i = 0; i < 4; i++)
		result[4 + i] = size >> (8 * i);
	return result;
}


static void
test_damaged_exif(const Data& data, const char* name)
{
	// The picture has to be shown the way it is stored. An EXIF chunk that
	// does not end, or whose values are elsewhere, must not do any harm.
	Picture plain;
	decode(data, 0, &plain);
	const Data good = webp_with_orientation(data, 6);
	const size_t chunk = good.size() - 34;
	static const struct {
		uint8	offset;
		uint8	value;
	} kDamage[] = { { 8, 'X' }, { 11, 43 }, { 12, 0x7f }, { 15, 200 },
		{ 16, 0x7f }, { 22, 0x40 }, { 25, 90 }, { 21, 77 }, { 4, 200 },
		{ 7, 0xff } };
	for (size_t i = 0; i < B_COUNT_OF(kDamage); i++) {
		Data damaged(good);
		damaged[chunk + kDamage[i].offset] = kDamage[i].value;
		Picture picture;
		status_t status = decode(damaged, 0, &picture);
		check(status != B_OK || picture.width == plain.width
				|| picture.width == plain.height,
			"%s: damaged EXIF %d: %d x %d", name, (int)i, (int)picture.width,
			(int)picture.height);
	}
	Data cut(good.begin(), good.end() - 20);
	decode(cut, 0, NULL);
	check(true, "%s", name);
}


#ifdef WITH_LIBAVIF


/*!	Rotates by \a angle * 90 degrees to the left, then mirrors: \a axis 0
	exchanges the top and the bottom, 1 left and right, and -1 nothing.
*/
static status_t
encode_avif(int32 width, int32 height, avifPixelFormat format, int32 angle,
	int32 axis, const avifCropRect* crop, Data& data)
{
	BBitmap* bitmap = create_picture(width, height, false);
	avifImage* image = avifImageCreate(width, height, 8, format);
	avifRGBImage rgb;
	avifRGBImageSetDefaults(&rgb, image);
	rgb.format = AVIF_RGB_FORMAT_BGRA;
	rgb.ignoreAlpha = AVIF_TRUE;
	rgb.pixels = (uint8*)bitmap->Bits();
	rgb.rowBytes = bitmap->BytesPerRow();
	avifResult result = avifImageRGBToYUV(image, &rgb);
	delete bitmap;

	if (angle != 0) {
		image->transformFlags |= AVIF_TRANSFORM_IROT;
		image->irot.angle = angle;
	}
	if (axis >= 0) {
		image->transformFlags |= AVIF_TRANSFORM_IMIR;
		image->imir.axis = axis;
	}
	avifDiagnostics diagnostics;
	if (crop != NULL && avifCleanApertureBoxFromCropRect(&image->clap, crop,
			width, height, &diagnostics))
		image->transformFlags |= AVIF_TRANSFORM_CLAP;

	avifRWData output = AVIF_DATA_EMPTY;
	avifEncoder* encoder = avifEncoderCreate();
	encoder->speed = 10;
	encoder->quality = 90;
	encoder->maxThreads = 4;
	if (result == AVIF_RESULT_OK)
		result = avifEncoderWrite(encoder, image, &output);
	avifEncoderDestroy(encoder);
	avifImageDestroy(image);
	if (result == AVIF_RESULT_OK)
		data.assign(output.data, output.data + output.size);
	else
		printf("libavif: %s\n", avifResultToString(result));
	avifRWDataFree(&output);
	return result == AVIF_RESULT_OK ? B_OK : B_ERROR;
}


static void
test_avif_orientation()
{
	static const avifPixelFormat kFormats[] = { AVIF_PIXEL_FORMAT_YUV444,
		AVIF_PIXEL_FORMAT_YUV420, AVIF_PIXEL_FORMAT_YUV400 };
	static const char* const kNames[] = { "AVIF 4:4:4", "AVIF 4:2:0",
		"gray AVIF" };
	// what the two properties amount to, as an EXIF orientation
	static const int32 kOrientations[4][3] = { { 1, 4, 2 }, { 8, 5, 7 },
		{ 3, 2, 4 }, { 6, 7, 5 } };

	for (int32 i = 0; i < 3; i++) {
		Data data;
		if (encode_avif(701, 523, kFormats[i], 0, -1, NULL, data) != B_OK) {
			printf("%s: skipped, can't write it\n", kNames[i]);
			continue;
		}
		Picture upright;
		if (!check(decode(data, 0, &upright) == B_OK, "%s: not read",
				kNames[i]))
			continue;
		for (int32 angle = 0; angle < 4; angle++) {
			for (int32 axis = -1; axis < 2; axis++) {
				char title[100];
				snprintf(title, sizeof(title), "%s, angle %d, axis %d",
					kNames[i], (int)angle, (int)axis);
				if (encode_avif(701, 523, kFormats[i], angle, axis, NULL, data)
						== B_OK) {
					test_turned(data, upright, kOrientations[angle][axis + 1],
						title);
				}
			}
		}

		// only a part of the picture, turned to the right
		const avifCropRect crop = { 100, 60, 480, 320 };
		if (encode_avif(701, 523, kFormats[i], 0, -1, NULL, data) != B_OK
			|| encode_avif(701, 523, kFormats[i], 3, -1, &crop, data) != B_OK)
			continue;
		Picture part;
		part.width = crop.width;
		part.height = crop.height;
		for (uint32 y = 0; y < crop.height; y++) {
			const float* row = upright.At(crop.x, crop.y + y);
			part.pixels.insert(part.pixels.end(), row, row + crop.width * 3);
		}
		char title[100];
		snprintf(title, sizeof(title), "%s, cropped and turned", kNames[i]);
		// With less color than brightness, the color of the pixels at the edges
		// also comes from their neighbors, that are not there any more.
		test_turned(data, part, 6, title,
			kFormats[i] == AVIF_PIXEL_FORMAT_YUV420
				? 2 * (crop.width + crop.height) : 0);
	}
}


#endif	// WITH_LIBAVIF


static void
test_damaged(const Data& data, const char* name)
{
	// The result does not matter, only that there is one.
	int32 readable = 0;
	int32 count = 0;
	for (int32 i = 0; i < 24; i++) {
		Data damaged(data);
		if (i < 12)
			damaged.resize(data.size() * i / 12);
		else {
			srand(i);
			for (int32 j = 0; j < 20; j++)
				damaged[rand() % damaged.size()] = rand();
		}
		for (int32 hint = 0; hint <= 256; hint += 256) {
			count++;
			if (decode(damaged, hint, NULL) == B_OK)
				readable++;
		}
	}
	sChecks++;
	printf("%s: %d damaged files, %d read in part\n", name, (int)count,
		(int)readable);
}


/*!	A valid JPEG file with two components, whose meaning nobody knows. There are
	fewer bytes in it for each pixel than in a bitmap.
*/
static void
test_two_components()
{
	const int32 size = 512;
	Data data;
	auto add = [&](std::initializer_list<int> bytes) {
		for (int byte : bytes)
			data.push_back(byte);
	};
	add({ 0xff, 0xd8, 0xff, 0xdb, 0, 67, 0 });
	data.insert(data.end(), 64, 1);
	add({ 0xff, 0xc0, 0, 14, 8, size >> 8, size & 0xff, size >> 8, size & 0xff,
		2, 1, 0x11, 0, 2, 0x11, 0 });
	// one code of one bit each: no difference to the last block, end of block
	for (int table = 0; table <= 0x10; table += 0x10) {
		add({ 0xff, 0xc4, 0, 20, table, 1 });
		data.insert(data.end(), 15, 0);
		add({ 0 });
	}
	add({ 0xff, 0xda, 0, 10, 2, 1, 0, 2, 0, 0, 63, 0 });
	data.insert(data.end(), size / 8 * size / 8 * 4 / 8, 0);
	add({ 0xff, 0xd9 });

	for (int32 hint = 0; hint <= 256; hint += 256) {
		check(decode(data, hint, NULL) != B_OK,
			"JPEG with two components, hint %d: was read", (int)hint);
	}
}


static int64
team_memory()
{
	int64 size = 0;
	ssize_t cookie = 0;
	area_info info;
	while (get_next_area_info(B_CURRENT_TEAM, &cookie, &info) == B_OK)
		size += info.ram_size;
	return size;
}


static void
test_leak(const Data& data, int32 width, int32 height, const char* name)
{
	for (int32 hint = 0; hint <= 256; hint += 256) {
		for (int32 i = 0; i < 5; i++)
			decode(data, hint, NULL);
		int64 before = team_memory();
		const int32 kRounds = 20;
		for (int32 i = 0; i < kRounds; i++)
			decode(data, hint, NULL);
		int64 perRound = (team_memory() - before) / kRounds;
		printf("%s, hint %d: %" B_PRId64 " bytes more for each time it is read"
			"\n", name, (int)hint, perRound);
		check(perRound < width * height / 4, "%s: hint %d leaks", name,
			(int)hint);
	}
}


/*!	A bitmap as a PNG file, that may be interlaced. */
static bool
encode_png(const BBitmap& picture, bool interlaced, Data& data)
{
	BBitmap* bitmap = new BBitmap(picture);
	BBitmapStream stream(bitmap);
	BMessage options;
	options.AddInt32("png /interlace", interlaced ? 1 : 0);
	BMallocIO output;
	status_t status = BTranslatorRoster::Default()->Translate(&stream, NULL,
		&options, &output, B_PNG_FORMAT);
	const uint8* buffer = (const uint8*)output.Buffer();
	data.assign(buffer, buffer + output.BufferLength());
	return check(status == B_OK && data.size() > 28
			&& data[28] == (interlaced ? 1 : 0),
		"PNG: can't write it, interlaced %d", interlaced);
}


static void
test_png()
{
	// The passes of an interlaced file add up to the same picture.
	static const int32 kSizes[][2] = { { 1200, 800 }, { 1, 1 }, { 2, 700 },
		{ 701, 3 }, { 523, 1021 }, { 5, 5 }, { 40000, 5 }, { 3, 40000 } };
	static const int32 kHints[] = { 1, 2, 3, 100, 256 };
	for (size_t i = 0; i < B_COUNT_OF(kSizes); i++) {
		const int32 width = kSizes[i][0];
		const int32 height = kSizes[i][1];
		BBitmap* bitmap = create_picture(width, height, false);
		Data plain;
		Data interlaced;
		if (encode_png(*bitmap, false, plain)
			&& encode_png(*bitmap, true, interlaced)) {
			for (size_t j = 0; j < B_COUNT_OF(kHints); j++) {
				Picture a;
				Picture b;
				const int32 hint = kHints[j];
				check(decode(plain, hint, &a) == B_OK
						&& decode(interlaced, hint, &b) == B_OK
						&& a.width == b.width && a.height == b.height
						&& a.pixels == b.pixels,
					"PNG, %d x %d, hint %d: another picture if interlaced",
					(int)width, (int)height, (int)hint);
				check(max_c(a.width, a.height)
						>= min_c(hint, max_c(width, height)),
					"PNG, %d x %d, hint %d: %d x %d", (int)width, (int)height,
					(int)hint, (int)a.width, (int)a.height);
			}

			interlaced.resize(interlaced.size() * 2 / 3);
			plain.resize(plain.size() * 2 / 3);
			if (plain.size() > 200) {
				check(decode(plain, 0, NULL) != B_OK
						&& decode(plain, 1, NULL) != B_OK
						&& decode(interlaced, 0, NULL) != B_OK
						&& decode(interlaced, 1, NULL) != B_OK,
					"PNG, %d x %d: a file that is cut off was read",
					(int)width, (int)height);
			}
		}
		delete bitmap;
	}

	// Where a picture is transparent, it has a color that must not be seen. In
	// every fourth row it is not, and one column of four is half transparent.
	BBitmap bitmap(BRect(0, 0, 799, 599), B_RGBA32);
	for (int32 y = 0; y < 600; y++) {
		uint32* row = (uint32*)((uint8*)bitmap.Bits()
			+ y * bitmap.BytesPerRow());
		for (int32 x = 0; x < 800; x++) {
			row[x] = y % 4 != 0 ? 0x00ff00ff
				: x % 4 == 0 ? 0x80204060 : 0xff204060;
		}
	}
	for (int32 interlaced = 0; interlaced < 2; interlaced++) {
		Data data;
		if (!encode_png(bitmap, interlaced != 0, data))
			continue;
		BMemoryIO input(data.data(), data.size());
		BMessage options;
		options.AddInt32(B_TRANSLATOR_EXT_SIZE_HINT, 200);
		BBitmapStream stream;
		BBitmap* small = NULL;
		if (!check(BTranslatorRoster::Default()->Translate(&input, NULL,
					&options, &stream, B_TRANSLATOR_BITMAP) == B_OK
				&& stream.DetachBitmap(&small) == B_OK,
				"PNG with alpha: not read"))
			continue;
		check(small->Bounds() == BRect(0, 0, 199, 149)
			&& small->ColorSpace() == B_RGBA32, "PNG with alpha: wrong bitmap");
		// (128 + 3 * 255) / 16
		int32 wrong = 0;
		for (size_t i = 0; i < small->BitsLength() / 4; i++) {
			if (((uint32*)small->Bits())[i] != 0x38204060)
				wrong++;
		}
		check(wrong == 0, "PNG with alpha: %d wrong pixels, %#x", (int)wrong,
			(unsigned)*(uint32*)small->Bits());
		delete small;
	}
}


/*!	Saves bits of the color space as AVIF. */
static status_t
save_avif(color_space space, int32 pixelFormat, Data* data)
{
	const int32 width = 639;
	const int32 height = 400;
	const int32 pixelSize = space == B_GRAY8 ? 1 : 4;
	const int32 rowBytes = (width * pixelSize + 3) & ~3;

	TranslatorBitmap header;
	header.magic = B_TRANSLATOR_BITMAP;
	header.bounds.Set(0, 0, width - 1, height - 1);
	header.rowBytes = rowBytes;
	header.colors = space;
	header.dataSize = rowBytes * height;
	swap_data(B_UINT32_TYPE, &header, sizeof(header), B_SWAP_HOST_TO_BENDIAN);

	BMallocIO input;
	input.Write(&header, sizeof(header));
	Data row(rowBytes);
	for (int32 y = 0; y < height; y++) {
		for (int32 x = 0; x < width; x++) {
			uint8* pixel = &row[x * pixelSize];
			// dark to light, and more red further down
			pixel[0] = x * 200 / width;
			if (pixelSize > 1) {
				pixel[1] = pixel[0];
				pixel[2] = pixel[0] + y * 50 / height;
			}
		}
		input.Write(&row[0], rowBytes);
	}
	input.Seek(0, SEEK_SET);

	BMessage options;
	options.AddInt32("speed", 10);
	options.AddInt32("quality", 10);
	options.AddInt32("pixfmt", pixelFormat);
	BMallocIO output;
	status_t status = BTranslatorRoster::Default()->Translate(&input, NULL,
		&options, &output, B_AVIF_FORMAT);
	const uint8* buffer = (const uint8*)output.Buffer();
	if (status == B_OK && data != NULL)
		data->assign(buffer, buffer + output.BufferLength());
	return status;
}


static void
test_avif_saving()
{
	static const struct {
		const char*	name;
		color_space	space;
	} kSpaces[] = { { "RGB", B_RGB32 }, { "gray", B_GRAY8 } };

	Data data;
	if (save_avif(B_RGB32, 1, &data) != B_OK) {
		printf("saving AVIF: skipped\n");
		return;
	}

	for (size_t i = 0; i < B_COUNT_OF(kSpaces); i++) {
		// 4:4:4, 4:2:2, 4:2:0 and gray
		for (int32 format = 1; format <= 4; format++) {
			const char* name = kSpaces[i].name;
			const color_space space = kSpaces[i].space;
			status_t status = save_avif(space, format, &data);
			if (!check(status == B_OK, "saving %s as AVIF, format %d: %s",
					name, (int)format, strerror(status)))
				continue;
			Picture picture;
			if (!check(decode(data, 0, &picture) == B_OK,
					"saving %s as AVIF, format %d: can't be read", name,
					(int)format))
				continue;
			check(picture.width == 639 && picture.height == 400,
				"saving %s as AVIF: %d x %d", name, (int)picture.width,
				(int)picture.height);
			if (picture.width != 639 || picture.height != 400)
				continue;

			double worst = 0;
			for (int32 y = 4; y < 400; y += 97) {
				for (int32 x = 5; x < 639; x += 79) {
					const int32 value = x * 200 / 639;
					const float* color = picture.At(x, y);
					if (space == B_RGB32 && format == 4) {
						// the red is part of the gray
						worst = max_c(worst, fabs(color[0] - color[2]));
						continue;
					}
					const int32 red
						= space == B_RGB32 ? value + y * 50 / 400 : value;
					worst = max_c(worst, fabs(color[0] - value));
					worst = max_c(worst, fabs(color[1] - value));
					worst = max_c(worst, fabs(color[2] - red));
				}
			}
			check(worst < 12, "saving %s as AVIF, format %d: differs by %g",
				name, (int)format, worst);
		}

		// What the heap has for the threads of the encoder goes up and down by
		// megabytes, most of all in the first rounds. But if the pixels are not
		// freed, all rounds of all series need more.
		const int32 kRounds = 30;
		const int64 kLeak = 639 * 400 / 2;
		int64 perRound = kLeak;
		int32 series = 0;
		for (; series < 6 && perRound >= kLeak; series++) {
			const int64 before = team_memory();
			for (int32 j = 0; j < kRounds; j++)
				save_avif(kSpaces[i].space, 1, NULL);
			perRound = (team_memory() - before) / kRounds;
		}
		printf("saving %s as AVIF: %" B_PRId64 " bytes more each time in series "
			"%d\n", kSpaces[i].name, perRound, (int)series);
		check(perRound < kLeak, "saving %s as AVIF leaks", kSpaces[i].name);
	}
}


int
main()
{
	disable_debugger(1);
	setvbuf(stdout, NULL, _IOLBF, 0);
	resume_thread(spawn_thread(watchdog, "watchdog", B_NORMAL_PRIORITY, NULL));

	BApplication app("application/x-vnd.Haiku-translator_size_hint_test");

	static const struct {
		const char*	name;
		uint32		type;
		bool		gray;
	} kFormats[] = {
		{ "JPEG", B_JPEG_FORMAT, false },
		{ "gray JPEG", B_JPEG_FORMAT, true },
		{ "WebP", B_WEBP_FORMAT, false },
		{ "AVIF", B_AVIF_FORMAT, false },
		{ "PNG", B_PNG_FORMAT, false }
	};

	for (size_t i = 0; i < B_COUNT_OF(kFormats); i++) {
		const char* name = kFormats[i].name;
		Data data;
		status_t status = encode(1200, 800, kFormats[i].gray, kFormats[i].type,
			data);
		if (status != B_OK) {
			printf("%s: skipped, can't write it: %s\n", name, strerror(status));
			continue;
		}

		test_picture(data, 1200, 800, name, true);
		if (kFormats[i].type == B_JPEG_FORMAT) {
			Data narrow;
			if (encode(701, 523, kFormats[i].gray, B_JPEG_FORMAT, narrow)
					== B_OK)
				test_orientation(narrow, name);
		}
		if (kFormats[i].type == B_WEBP_FORMAT) {
			Data narrow;
			if (encode(701, 523, false, B_WEBP_FORMAT, narrow) == B_OK) {
				test_orientation(narrow, name, &webp_with_orientation);
				test_damaged_exif(narrow, name);
			}
		}
		test_damaged(data, name);
		test_leak(data, 1200, 800, name);

		static const int32 kSizes[][2] = { { 1, 1 }, { 3, 2 }, { 1, 3000 },
			{ 1001, 7 }, { 257, 255 }, { 1003, 1501 } };
		for (size_t j = 0; j < B_COUNT_OF(kSizes); j++) {
			const int32 width = kSizes[j][0];
			const int32 height = kSizes[j][1];
			if (encode(width, height, kFormats[i].gray, kFormats[i].type, data)
					!= B_OK) {
				printf("%s, %d x %d: skipped, can't write it\n", name,
					(int)width, (int)height);
				continue;
			}
			char title[100];
			snprintf(title, sizeof(title), "%s, %d x %d", name, (int)width,
				(int)height);
			Picture picture;
			status = decode(data, 0, &picture);
			check(status == B_OK && picture.width == width
				&& picture.height == height, "%s: %s", title, strerror(status));
			Picture small;
			status = decode(data, 256, &small);
			check(status == B_OK && small.fullWidth == width
				&& small.fullHeight == height
				&& max_c(small.width, small.height)
					>= min_c(256, max_c(width, height)),
				"%s: with a hint: %s, %d x %d", title, strerror(status),
				(int)small.width, (int)small.height);
		}
	}

	test_two_components();
	test_png();
#ifdef WITH_LIBAVIF
	test_avif_orientation();
#endif
	test_avif_saving();

	printf("%d checks, %d failures\n", (int)sChecks, (int)sFailures);
	return sFailures == 0 ? 0 : 1;
}
