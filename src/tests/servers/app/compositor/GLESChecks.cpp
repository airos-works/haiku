/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#include <algorithm>
#include <stdio.h>
#include <string.h>
#include <vector>

#include "BackdropBlur.h"
#include "GLESChecks.h"
#include "GLESCompositor.h"


#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)


static uint32
blend(uint32 pixel, uint32 under, uint32 alpha, bool round = true)
{
	uint32 result = 0xff000000;
	for (int shift = 0; shift < 24; shift += 8) {
		unsigned a = (pixel >> shift) & 255;
		unsigned b = (under >> shift) & 255;
		result |= ((a * alpha + b * (255 - alpha) + (round ? 127 : 0)) / 255) << shift;
	}
	return result;
}


static int
check(GLESCompositor& gpu, uint32* output, int pitch)
{
	const int width = 320, height = 192;
	uint32 pixels[128 * 84];
	BRect frame(39, 22, 159, 105);
	BRegion layer(frame);
	BRegion all(BRect(0, 0, width - 1, height - 1));
	uint8 profile[31], mask[16];
	memset(profile, 255, sizeof(profile));
	for (unsigned i = 0; i < 16; i++)
		mask[i] = i * 17;
	for (unsigned i = 0; i < 128 * 84; i++)
		pixels[i] = i * 0x31251975u;
	ColorTransform matrix = {{{0, 0, -4096, 255 * 4096}, {0, 2048, 0, 0},
		{8192, 0, 0, 0}}, 1};
	for (int iteration = 0; iteration < 10; iteration++) {
		const ColorTransform* color = iteration >= 5 ? &matrix : NULL;
		int pass = iteration % 5;
		BRect edit(5, 6, 7, 6);
		if (pass == 1)
			pixels[6 * 128 + 5] = 0x9d792566;
		BRegion damage(all);
		if (pass == 1)
			damage.Set(edit.OffsetByCopy(frame.LeftTop()));
		else if (pass == 2)
			damage.Exclude(BRect(85, 24, 95, 55));
		memset(output, 0x5a, pitch * height * 4);
		CHECK(gpu.Begin(width, height, 1));
		CHECK(gpu.Fill(all, {37, 83, 171, 255}));
		CHECK(gpu.Surface(1, frame, pixels, 128 * 4, iteration ? 2 : 1, 1, edit));
		if (pass == 4)
			CHECK(gpu.Window(layer, 255, false, color));
		else
			CHECK(gpu.Window(layer, 193, pass > 1, color));
		BRect shadow(160, 110, 240, 166);
		CHECK(gpu.Shadow(BRegion(shadow), profile, &shadow, 1, 68, {}, false));
		BRect corner(39, 22, 42, 25);
		if (pass < 4)
			CHECK(gpu.Corner(BRegion(corner), 255, corner, pass, mask, color));
		CHECK(gpu.Finish());
		CHECK(!gpu.Present(damage, 2, pitch * 4, output));
		// A direct context may need to publish via the drawing buffer
		// while a screen observer is active. Alternate both paths.
		bool readback = gpu.SupportsReadback() && (pass & 1);
		if (readback) {
			CHECK(!gpu.Present(damage, 1, pitch * 4, NULL, true));
			BRegion invalid(damage);
			invalid.Include(BRect(0, height, 1, height));
			CHECK(!gpu.Present(invalid, 1, pitch * 4, output, true));
		}
		CHECK(gpu.Present(damage, 1, pitch * 4, output, readback));
		CHECK(!gpu.Present(damage, 1, pitch * 4, output, !readback));
		for (int y = 0; y < height; y++) {
			for (int x = 0; x < pitch; x++) {
				uint32 expected = 0x5a5a5a5a;
				if (damage.Contains(x, y)) {
					expected = 0xff2553ab;
					if (frame.Contains(BPoint(x, y))) {
						uint32 p = pixels[(y - 22) * 128 + (x - 39)];
						if (color)
							p = color->Apply(p);
						uint32 alpha = pass > 1 ? 193 * (p >> 24) / 255 : 193;
						expected = pass == 4 ? p : blend(p, expected, alpha);
						if (pass < 4 && corner.Contains(BPoint(x, y))) {
							int u = (pass & 1) ? 42 - x : x - 39;
							int v = (pass & 2) ? 25 - y : y - 22;
							expected = blend(p, expected, mask[v * 4 + u]);
						}
					}
					if (shadow.Contains(BPoint(x, y)))
						expected = blend(0, expected, 68, false);
				}
				if (expected != output[y * pitch + x]) {
					fprintf(stderr, "Pass %d, %d,%d: expected %08x, saw %08x\n",
						pass, x, y, expected, output[y * pitch + x]);
					return 1;
				}
			}
		}
	}
	// Move a same-sized crop across a padded source without changing
	// its key. Revision zero must refresh even the second crop.
	for (int x : {3, 57}) {
		BRect crop(39 + x, 32, 39 + x + 47, 71);
		BRegion region(crop);
		CHECK(gpu.Begin(width, height, 1));
		CHECK(gpu.Surface(1, crop, pixels + 10 * 128 + x, 128 * 4, 0, 0, BRect()));
		CHECK(gpu.Window(region, 255));
		CHECK(gpu.Finish());
		CHECK(gpu.Present(region, 1, pitch * 4, output));
		for (int y = 0; y < 40; y++) {
			CHECK(memcmp(output + (32 + y) * pitch + 39 + x,
				pixels + (10 + y) * 128 + x, 48 * 4) == 0);
		}
	}
	// Keep the same area through a move, a partial reveal, an edit
	// outside the cached crop, a one-pixel update and an origin change.
	const uint32 expectedBytes[] = {48 * 40 * 4, 0, 0, 0, 4, 48 * 40 * 4};
	for (int pass = 0; pass < 6; pass++) {
		BRect crop(3, 10, 50, 49);
		if (pass == 2)
			crop.InsetBy(8, 8);
		if (pass == 5)
			crop.OffsetBy(54, 0);
		BRect view = frame.OffsetByCopy(pass * 7, pass * 2);
		BRect dest = crop.OffsetByCopy(view.LeftTop());
		BRegion region(dest);
		uint64 revision = pass < 3 ? 4 : pass == 3 ? 5 : 6;
		int editX = pass == 3 ? 70 : 30;
		BRect edit(editX, 20, editX, 20);
		if (pass == 3 || pass == 4)
			pixels[20 * 128 + editX] ^= 0x35aa99;
		CHECK(gpu.Begin(width, height, 1));
		CHECK(gpu.Surface(2, view, pixels, 128 * 4, revision, revision - 1, edit, crop));
		CHECK(gpu.Uploaded() == expectedBytes[pass]);
		CHECK(gpu.Window(region, 255));
		CHECK(gpu.Finish());
		CHECK(gpu.Present(region, 1, pitch * 4, output));
		for (int y = 0; y <= crop.IntegerHeight(); y++) {
			CHECK(memcmp(output + (int(dest.top) + y) * pitch + int(dest.left),
				pixels + (int(crop.top) + y) * 128 + int(crop.left),
				(crop.IntegerWidth() + 1) * 4) == 0);
		}
	}
	// Expose a narrow strip on alternating sides. The previous target
	// contents can be discarded, but the hole and row padding in the
	// destination must survive the presentation unchanged.
	for (int pass = 0; pass < 2; pass++) {
		memset(output, 0x5a, pitch * height * 4);
		BRect moved = frame.OffsetByCopy(pass ? -2 : 2, 0);
		BRegion damage(frame);
		damage.Include(moved);
		damage.Exclude(BRect(71, 39, 117, 58));
		BRegion strip(damage);
		strip.Exclude(moved);
		BRegion visible(moved);
		visible.IntersectWith(&damage);
		CHECK(gpu.Begin(width, height, 1, GLESCompositor::kDiscard));
		CHECK(gpu.Fill(strip, {35, 117, 178, 255}));
		CHECK(gpu.Surface(3, moved, pixels, 128 * 4, 1, 0, BRect()));
		CHECK(!pass || gpu.Uploaded() == 0);
		CHECK(gpu.Window(visible, 255));
		CHECK(gpu.Finish());
		CHECK(gpu.Present(damage, 1, pitch * 4, output));
		for (int y = 0; y < height; y++) {
			for (int x = 0; x < pitch; x++) {
				uint32 expected = 0x5a5a5a5a;
				if (visible.Contains(x, y))
					expected = pixels[(y - int(moved.top)) * 128 + x - int(moved.left)];
				else if (strip.Contains(x, y))
					expected = 0xff2375b2;
				CHECK(output[y * pitch + x] == expected);
			}
		}
	}
	gpu.Trim();
	printf("PASS discarded target, exposed strips and untouched pixels at pitch %d\n", pitch * 4);
	printf("PASS resident crop, zero-byte move and four-byte edit at pitch %d\n", pitch * 4);
	printf("PASS pitch %d, layers, cached edits, masks, shadows, clipping and guards\n",
		pitch * 4);
	return 0;
}


// At 200% these are the backing sizes of the wide and tall resize
// cases. Exercise the 4K crops even when no HDMI display is connected.
static int
check_resize(GLESCompositor& gpu, uint32* output)
{
	const int width = 3840, height = 2160;
	BRect screen(0, 0, width - 1, height - 1);
	std::vector<uint32> pixels(6144 * 512);
	for (int pass = 0; pass < 12; pass++) {
		bool tall = pass % 2 != 0;
		int pitch = tall ? 512 : 6144;
		BRect frame(80, 80, 80 + pitch - 1, 80 + (tall ? 6144 : 512) - 1);
		BRect visible = frame & screen;
		BRect crop = visible.OffsetToCopy(0, 0);
		BRegion damage(visible);
		// Alternate a resize and an in-place repaint of the same crop.
		for (int step = 0; step < 2; step++) {
			uint32 color = step == 0 ? 0xffe31f2a : 0xff2a1fe3;
			std::fill(pixels.begin(), pixels.end(), color);
			uint64 revision = 10 + pass * 2 + step;
			CHECK(gpu.Begin(width, height, 2));
			CHECK(gpu.Surface(5, frame, pixels.data(), pitch * 4, revision,
				step ? revision - 1 : 0, frame.OffsetToCopy(0, 0), crop));
			CHECK(gpu.Window(damage, 255));
			CHECK(gpu.Finish());
			CHECK(gpu.Present(damage, 2, width * 4, output));
			for (int y = 80; y <= visible.bottom; y++) {
				CHECK(memcmp(output + y * width + 80, pixels.data(),
					(crop.IntegerWidth() + 1) * 4) == 0);
			}
		}
	}
	puts("PASS 4K wide and tall crops, including in-place repaints");
	return 0;
}


// Sweep every input byte and pixel alpha over the light and dark panel
// colors. Rounding a normalized mix on V3D can miss by one channel level.
static int
check_ramp(GLESCompositor& gpu, uint32* output)
{
	const int size = 256;
	BRect frame(0, 0, size - 1, size - 1);
	BRegion all(frame);
	std::vector<uint32> pixels(size * size);
	for (uint32 a = 0; a < size; a++) {
		for (uint32 x = 0; x < size; x++)
			pixels[a * size + x] = (a << 24) | (x << 16) | ((255 - x) << 8) | (x ^ a);
	}

	for (uint8 gray : {216, 53}) {
		for (uint8 opacity : {255, 193}) {
			CHECK(gpu.Begin(size, size, 1));
			CHECK(gpu.Fill(all, {gray, gray, gray, 255}));
			CHECK(gpu.Surface(2, frame, pixels.data(), size * 4, 1, 0, BRect()));
			CHECK(gpu.Window(all, opacity, true));
			CHECK(gpu.Finish());
			CHECK(gpu.Present(all, 1, size * 4, output));
			for (int i = 0; i < size * size; i++) {
				uint32 alpha = (pixels[i] >> 24) * opacity / 255;
				uint32 expected = blend(pixels[i], gray * 0x010101, alpha);
				if (output[i] != expected) {
					fprintf(stderr, "Panel %u opacity %u pixel %08x: expected %08x, saw %08x\n",
						gray, opacity, pixels[i], expected, output[i]);
					return 1;
				}
			}
		}
	}
	gpu.Trim();
	puts("PASS light and dark panel ramps, 262144 pixels");
	return 0;
}


// Exercise slack, GPU-to-GPU growth, shrink and a discontinuous revision.
static int
check_bands(GLESCompositor& gpu, uint32* output)
{
	const int width = 512, height = 515, pitch = 533;
	BRect frame(0, 0, width - 1, height - 1);
	BRegion all(frame);
	std::vector<uint32> pixels(pitch * height, 0xff2345b7);
	for (int y = 0; y < height; y++)
		pixels[y * pitch + width] = y;
	const int full = width * height;
	const int uploaded[] = {full, 0, 0, 32 * width, 32 * width, 1, full, 3 * width, full};
	for (int pass = 0; pass < int(B_COUNT_OF(uploaded)); pass++) {
		BRect edit = frame;
		if (pass == 3 || pass == 4)
			pixels[511 * pitch + 29] ^= 0x40000000;
		if (pass == 5) {
			edit.Set(80, 103, 80, 103);
			pixels[103 * pitch + 80] ^= 0x020609;
		}
		if (pass == 6)
			pixels[103 * pitch + 80] ^= 0x020609;
		if (pass == 7 || pass == 8)
			pixels[514 * pitch + 12] ^= 0x789abc;
		uint64 revision = pass == 8 ? 0 : pass + 1;
		CHECK(gpu.Begin(width, height, 1, GLESCompositor::kDiscard));
		BRegion repaint(all);
		CHECK(gpu.Surface(7, frame, pixels.data(), pitch * 4, revision, pass, edit,
			BRect(), &frame, &repaint));
		int expected = gpu.Buffered() && pass != 5 ? full : uploaded[pass];
		CHECK(gpu.Uploaded() == uint64(expected) * 4);
		BRect visible = frame;
		if (!gpu.Buffered() && (pass == 3 || pass == 4))
			visible.Set(0, 480, width - 1, 511);
		if (!gpu.Buffered() && pass == 7)
			visible.top = 512;
		CHECK(repaint == BRegion(visible));
		CHECK(gpu.Window(repaint, 255));
		CHECK(gpu.Finish());
		CHECK(gpu.Present(repaint, 1, width * 4, output));
		for (int y = 0; y < height; y++)
			CHECK(memcmp(output + y * width, pixels.data() + y * pitch, width * 4) == 0);
	}
	gpu.Trim();
	puts("PASS solid bands, alpha edit, partial repaint, short last band and untracked writer");
	return 0;
}


static int
check_growth(GLESCompositor& gpu, uint32* output)
{
	const int sizes[][2] = {{90, 70}, {91, 80}, {145, 87}, {88, 60}, {90, 70}, {90, 70}};
	uint32 pixels[160 * 96];
	BRect previous;
	for (int pass = 0; pass < 6; pass++) {
		int w = sizes[pass][0], h = sizes[pass][1];
		BRect frame(0, 0, w - 1, h - 1);
		BRegion region(frame);
		BRect keep = pass == 5 ? BRect() : frame & previous;
		BRect edit(3, 4, 3, 4);
		uint64 bytes = 0;
		for (int y = 0; y < h; y++) {
			for (int x = 0; x < w; x++) {
				if (!keep.Contains(BPoint(x, y)) || (x == 3 && y == 4)) {
					pixels[y * 160 + x] = 0xff234100 + y + x + pass;
					bytes += 4;
				}
			}
		}
		CHECK(gpu.Begin(160, 96, 1));
		CHECK(gpu.Surface(18, frame, pixels, 160 * 4, 2 + pass,
			pass == 5 ? 1 : 1 + pass, edit, BRect(), &previous));
		CHECK(gpu.Uploaded() == bytes);
		CHECK(gpu.Window(region, 255) && gpu.Finish());
		CHECK(gpu.Present(region, 1, 160 * 4, output));
		for (int y = 0; y < h; y++)
			CHECK(memcmp(output + y * 160, pixels + y * 160, w * 4) == 0);
		previous = frame;
	}
	puts("PASS retained resize, exposed strips, one edit and stale revision");
	return 0;
}


// Cross both tile seams, in both directions. The incoming layer is drawn
// in workspace coordinates. The second frame reuses both textures.
static int
check_slide(GLESCompositor& gpu, uint32* output)
{
	const int width = 1217, height = 1039, pitch = 1232;
	BRect frame(0, 0, width - 1, height - 1);
	std::vector<uint32> source(pitch * height);
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++)
			source[y * pitch + x] = 0xff000000 | (y * width + x);
	}
	for (BPoint travel : {BPoint(width, 0), BPoint(-width, 0),
			BPoint(0, height), BPoint(0, -height)}) {
		BPoint origin(travel.x == 0 ? 0 : travel.x > 0 ? -91 : 91,
			travel.y == 0 ? 0 : travel.y > 0 ? -11 : 11);
		BPoint offset = origin + travel;
		bool preload = travel.y != 0;
		if (preload) {
			CHECK(gpu.Begin(width, height, 3));
			CHECK(gpu.Slide(source.data(), pitch * 4, 31, origin, system_time()));
			CHECK(gpu.Uploaded() == 0);
			CHECK(gpu.Slide(source.data(), pitch * 4, 31, origin, B_INFINITE_TIMEOUT));
		}
		for (int pass = 0; pass < 2; pass++) {
			CHECK(gpu.Begin(width, height, 3, GLESCompositor::kClear));
			CHECK(gpu.Slide(source.data(), pitch * 4, 31, origin));
			CHECK(!preload || gpu.Uploaded() == 0);
			if (pass == 0 && travel == BPoint(width, 0))
				CHECK(gpu.Uploaded() == uint64(width - 91) * height * 4);
			gpu.SetOffset(offset);
			BRegion incoming(frame & frame.OffsetByCopy(-offset.x, -offset.y));
			CHECK(gpu.Surface(9, frame, source.data(), pitch * 4, 22, 0, BRect()));
			CHECK(gpu.Window(incoming, 255));
			CHECK(pass == 0 || gpu.Uploaded() == 0);
			CHECK(gpu.Finish());
			CHECK(gpu.Present(BRegion(frame), 3, pitch * 4, output));
			for (int y = 0; y < height; y++) {
				for (int x = 0; x < width; x++) {
					int sx = (x - int(origin.x) + width) % width;
					int sy = (y - int(origin.y) + height) % height;
					CHECK(output[y * pitch + x] == source[sy * pitch + sx]);
				}
			}
		}
	}
	puts("PASS translated workspace tiles on both axes and zero-byte redraw");
	return 0;
}


static int
check_solid_tiles(GLESCompositor& gpu, uint32* output)
{
	const int width = 593, height = 201, pitch = 621;
	BRect frame(-17, -7, width - 1, height - 1);
	std::vector<uint32> source(pitch * (height + 7));
	for (int y = 7; y < height + 7; y++)
		std::fill_n(&source[y * pitch + 17], width, 0xffe2602a);
	auto draw = [&](int cols, uint64 revision, uint32 generation, bool solid) {
		BRect crop(17, 7, cols + 16, height + 6);
		BRegion damage(BRect(0, 0, cols - 1, height - 1));
		CHECK(gpu.Begin(width, height, generation));
		CHECK(gpu.OpaqueTile(1009, frame, source.data(), pitch * 4, revision, crop));
		CHECK(gpu.Uploaded() == (solid ? 0 : uint64(cols) * height * 4));
		CHECK(gpu.Finish());
		CHECK(gpu.Present(damage, generation, pitch * 4, output));
		for (int y = 0; y < height; y++) {
			for (int x = 0; x < cols; x++)
				CHECK(output[y * pitch + x] == source[(y + 7) * pitch + x + 17]);
		}
		return 0;
	};
	CHECK(draw(width, 41, 7, true) == 0);
	CHECK(draw(width / 2, 41, 7, true) == 0);
	source[107 * pitch + 144] ^= 1;
	CHECK(draw(width, 42, 7, false) == 0);
	source[107 * pitch + 144] ^= 1;
	source[(height + 6) * pitch + width + 16] ^= 0x800000;
	CHECK(draw(width - 1, 43, 7, true) == 0);
	CHECK(draw(width, 43, 7, false) == 0);
	source[(height + 6) * pitch + width + 16] ^= 0x800000;
	CHECK(draw(width, 44, 7, true) == 0);
	source[107 * pitch + 144] ^= 1;
	CHECK(draw(width, 44, 8, false) == 0);
	source[107 * pitch + 144] ^= 1;
	CHECK(draw(width, 0, 8, true) == 0);
	source[107 * pitch + 144] ^= 1;
	CHECK(draw(width, 0, 8, false) == 0);
	puts("PASS flat tiles, shrinking and growing crops, edits, generation and untracked pixels");
	return 0;
}


// A preview is a set of independently scaled rectangles. Test the center
// sample of each pixel, a nonzero crop, fades and a reused window texture.
static int
check_scale(GLESCompositor& gpu, uint32* output)
{
	const int width = 333, height = 147, pitch = 352;
	const uint32 background = 0xff2a4591;
	BRect frame(-13, 27, 178, 131), crop(7, 11, 179, 90);
	BRect source(4, 42, 161, 113);
	BRect bounds(0, 0, width - 1, height - 1);
	std::vector<uint32> bits(203 * 105);
	for (size_t i = 0; i < bits.size(); i++)
		bits[i] = 0xff000000 | ((i * 7919) & 0xffffff);
	int pass = 0;
	for (BRect dest : {BRect(1, 4, 321, 144), BRect(195, 55, 251, 66),
			BRect(332, 146, 332, 146)}) {
		for (uint8 alpha : {255, 232, 128, 1, 0}) {
			std::fill(output, output + pitch * height, 0xbaadbeef);
			CHECK(gpu.Begin(width, height, 4));
			CHECK(gpu.Fill(BRegion(bounds), {42, 69, 145, 255}));
			CHECK(gpu.Surface(17, frame, bits.data(), 203 * 4, 22, 0, BRect(), crop));
			CHECK(gpu.Uploaded() == (pass++ ? 0 : 173 * 80 * 4));
			CHECK(!gpu.Scale(frame, dest, alpha));
			CHECK(!gpu.Scale(source, BRect(-1, 0, 3, 1), alpha));
			ColorTransform matrix = {{{0, 0, 4096, 0}, {0, 2048, 0, 0}, {4096, 0, 0, 0}}, 1};
			bool filtered = pass % 2;
			CHECK(gpu.Scale(source, dest, alpha, filtered ? &matrix : NULL));
			CHECK(gpu.Finish());
			CHECK(gpu.Present(BRegion(bounds), 4, pitch * 4, output));
			for (int y = 0; y < height; y++) {
				for (int x = 0; x < pitch; x++) {
					uint32 expected = x < width ? background : 0xbaadbeef;
					if (dest.Contains(BPoint(x, y))) {
						int u = 17 + (2 * (x - int(dest.left)) + 1) * 158
							/ (2 * (dest.IntegerWidth() + 1));
						int v = 15 + (2 * (y - int(dest.top)) + 1) * 72
							/ (2 * (dest.IntegerHeight() + 1));
						uint32 pixel = bits[203 * v + u];
						if (filtered)
							pixel = matrix.Apply(pixel);
						expected = 0xff000000;
						uint32 a = alpha == 255 ? 256 : alpha;
						for (int shift = 0; shift < 24; shift += 8) {
							uint32 value = ((pixel >> shift) & 255) * a
								+ ((background >> shift) & 255) * (256 - a);
							expected |= (value >> 8) << shift;
						}
					}
					CHECK(output[y * pitch + x] == expected);
				}
			}
		}
	}
	puts("PASS zoom, preview, crop, partial opacity and guard pixels");
	return 0;
}


static int
check_blur(GLESCompositor& gpu, uint32* output)
{
	const int width = 317, height = 193, pitch = 336;
	BRect frame(0, 0, width - 1, height - 1);
	std::vector<uint32> pixels(pitch * height, 0x77baad11);
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			unsigned n = y * width + x;
			pixels[y * pitch + x] = 0xff000000 | ((n * 129791u ^ (n >> 3)) & 0xffffff);
		}
	}
	for (int pass = 0; pass < 2; pass++) {
		std::vector<uint32> expected(pixels);
		std::fill(output, output + pitch * height, 0x77baad11);
		CHECK(gpu.Begin(width, height, 5));
		CHECK(gpu.Surface(19, frame, pixels.data(), pitch * 4, 31, 0, BRect()));
		CHECK(gpu.Window(BRegion(frame), 255));
		CHECK(!gpu.Blur(BRect(-1, 10, 11, 12)));
		CHECK(!gpu.Blur(BRect(99, 99, width, height)));
		// Reuse the scratch images across overlapping, partial and
		// single-cell filters. The next draw must use the original output.
		for (BRect r : {BRect(9, 5, 282, 138), BRect(32, 81, 316, 192),
				BRect(0, 0, 0, 0), BRect(16, 7, 21, 144), BRect(110, 1, 290, 8)}) {
			CHECK(BackdropBlur::Apply(&expected[int(r.top) * pitch + int(r.left)],
				r.IntegerWidth() + 1, r.IntegerHeight() + 1, pitch * 4));
			CHECK(gpu.Blur(r));
		}
		CHECK(gpu.Fill(BRegion(BRect(121, 90, 123, 90)), {227, 31, 42, 255}));
		std::fill_n(&expected[90 * pitch + 121], 3, 0xffe31f2a);
		CHECK(pass == 0 || gpu.Uploaded() == 0);
		CHECK(gpu.Finish());
		CHECK(gpu.Present(BRegion(frame), 5, pitch * 4, output));
		for (size_t i = 0; i < expected.size(); i++) {
			if (output[i] != expected[i]) {
				fprintf(stderr, "Blur at %d,%d: 0x%08x expected 0x%08x\n", int(i % pitch),
					int(i / pitch), unsigned(output[i]), unsigned(expected[i]));
				return 1;
			}
		}
	}
	gpu.Trim();
	CHECK(gpu.ResidentBytes() == 0);
	puts("PASS overlapping backdrop blur, partial cells, padding and cache trim");
	return 0;
}


// Leave a real fence outstanding, regardless of how quickly the driver
// completes a small draw. This exercises the timeout path deterministically.
class GLESCompletionTest {
public:
	static int Run(GLESCompositor& gpu, uint32* output)
	{
		BRegion all(BRect(0, 0, 127, 63));
		CHECK(gpu.Begin(128, 64, 7));
		CHECK(gpu.Fill(all, {218, 0, 41, 255}));
		CHECK(gpu._Submit());
		CHECK(gpu.Pending() && !gpu.Failed());
		uint64 resident = gpu.ResidentBytes();
		gpu.Trim();
		CHECK(resident != 0 && gpu.ResidentBytes() == resident);
		CHECK(!gpu.Begin(64, 64, 8));
		CHECK(!gpu.Present(all, 7, 512, output));
		BRegion repaint(all);
		bigtime_t deadline = system_time() + 1000000;
		while (!gpu.CompletedLate(repaint) && system_time() < deadline)
			snooze(1000);
		CHECK(!gpu.Pending() && !gpu.Failed() && !repaint.CountRects());
		CHECK(!gpu.Present(all, 7, 512, output));
		CHECK(gpu.Begin(128, 64, 8));
		CHECK(gpu.Fill(all, {41, 0, 218, 255}));
		CHECK(gpu.Finish());
		CHECK(gpu.Present(all, 8, 512, output));
		for (int i = 0; i < 128 * 64; ++i)
			CHECK(output[i] == 0xff2900da);
		puts("PASS deferred GLES fence, stale frame rejection and recovery");

		// Inject the two responses to a timeout after a real submission.
		const uint32 timeout = 0x911b; // GL_TIMEOUT_EXPIRED
		CHECK(gpu.Begin(128, 64, 9));
		CHECK(gpu.Fill(all, {0, 255, 41, 255}));
		CHECK(gpu._Submit());
		CHECK(!gpu._FinishWait(timeout, false));
		CHECK(gpu.Pending() && !gpu.Failed());
		CHECK(gpu._FinishWait(timeout, true));
		CHECK(!gpu.Pending() && gpu.Failed() && gpu.CanRecover());
		CHECK(!gpu.Present(all, 9, 512, output));
		CHECK(!gpu.Begin(128, 64, 9));
		puts("PASS timed-out GLES fence retained until context loss");
		return 0;
	}
};


int
test_gles(bool buffered)
{
	void* bits;
	area_id area = create_area("GLES compositor test", &bits, B_ANY_ADDRESS,
		3840 * 2160 * 4, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	CHECK(area >= 0);
	{
		GLESCompositor gpu;
		if (!gpu.Init(buffered)) {
			fprintf(stderr, "No compatible GLES compositor\n");
			return 77;
		}
		CHECK(check(gpu, (uint32*)bits, 333) == 0);
		CHECK(check(gpu, (uint32*)bits, 512) == 0);
		CHECK(check_ramp(gpu, (uint32*)bits) == 0);
		CHECK(check_bands(gpu, (uint32*)bits) == 0);
		CHECK(check_growth(gpu, (uint32*)bits) == 0);
		CHECK(check_slide(gpu, (uint32*)bits) == 0);
		CHECK(check_solid_tiles(gpu, (uint32*)bits) == 0);
		CHECK(check_scale(gpu, (uint32*)bits) == 0);
		CHECK(check_blur(gpu, (uint32*)bits) == 0);
		CHECK(check_resize(gpu, (uint32*)bits) == 0);
		CHECK(GLESCompletionTest::Run(gpu, (uint32*)bits) == 0);
	}
	{
		GLESCompositor replacement;
		CHECK(replacement.Init(buffered));
		CHECK(check(replacement, (uint32*)bits, 333) == 0);
		puts("PASS replacement GLES context and pixels");
	}
	delete_area(area);
	return 0;
}
