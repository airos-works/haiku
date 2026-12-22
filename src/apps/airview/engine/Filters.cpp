/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Filters.h"

#include <math.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "Parallel.h"


// #pragma mark - Adjustments


Adjustments::Adjustments()
	:
	exposure(0),
	contrast(0),
	highlights(0),
	shadows(0),
	whites(0),
	blacks(0),
	saturation(0),
	warmth(0),
	tint(0),
	sharpness(0)
{
}


bool
Adjustments::HasColorChange() const
{
	return exposure != 0 || contrast != 0 || highlights != 0 || shadows != 0
		|| whites != 0 || blacks != 0 || saturation != 0 || warmth != 0
		|| tint != 0;
}


bool
Adjustments::operator==(const Adjustments& other) const
{
	return exposure == other.exposure && contrast == other.contrast
		&& highlights == other.highlights && shadows == other.shadows
		&& whites == other.whites && blacks == other.blacks
		&& saturation == other.saturation && warmth == other.warmth
		&& tint == other.tint && sharpness == other.sharpness;
}


// How far the blacks and whites controls move the ends of the range
static const float kLevelRange = 0.25f;


Adjuster::Adjuster(const Adjustments& adjustments)
{
	const float gain[3] = {
		1 + 0.22f * adjustments.warmth + 0.08f * adjustments.tint,
		1 - 0.14f * adjustments.tint,
		1 - 0.22f * adjustments.warmth + 0.08f * adjustments.tint
	};
	// "blacks" at -1 makes the darkest quarter black, "whites" at 1 the
	// brightest quarter white; the other way round they flatten the ends.
	const float black = -adjustments.blacks * kLevelRange;
	const float white = 1 - adjustments.whites * kLevelRange;
	const float stops = powf(2, adjustments.exposure);

	for (int channel = 0; channel < 3; channel++) {
		for (int i = 0; i < 256; i++) {
			float value = i / 255.0f;
			value = (value - black) / (white - black);
			value = std::max(0.0f, value);

			// exposure works on light, not on its encoding
			float light = powf(value, 2.2f) * stops * gain[channel];
			if (stops > 1) {
				// The brightest tones roll off instead of clipping: a
				// Reinhard curve that ends at white, and is straight for no
				// change.
				light = light * (1 + light / (stops * stops)) / (1 + light);
			}
			value = powf(std::max(0.0f, light), 1 / 2.2f);
			value = std::min(1.0f, value);

			// each lifts or lowers its own end, and leaves the other alone
			float dark = (1 - value) * (1 - value) * value * 4 / 0.6f;
			float bright = value * value * (1 - value) * 4 / 0.6f;
			value += 0.22f * adjustments.shadows * dark;
			value += 0.22f * adjustments.highlights * bright;
			value = std::min(1.0f, std::max(0.0f, value));

			if (adjustments.contrast > 0) {
				// towards an S that keeps black and white
				float curve = value * value * (3 - 2 * value);
				value += (curve - value) * adjustments.contrast * 1.3f;
			} else if (adjustments.contrast < 0)
				value += (0.5f - value) * -adjustments.contrast * 0.6f;

			fCurves[channel][i] = clamp_byte((int)(value * 255 + 0.5f));
		}
	}
	fSaturation = (int)(256 * (adjustments.saturation < 0
		? 1 + adjustments.saturation : 1 + adjustments.saturation * 1.2f));
}


void
Adjuster::Apply(uint32_t* pixels, int count) const
{
	const int saturation = fSaturation;
	for (int i = 0; i < count; i++) {
		uint32_t pixel = pixels[i];
		int red = fCurves[0][(pixel >> 16) & 0xff];
		int green = fCurves[1][(pixel >> 8) & 0xff];
		int blue = fCurves[2][pixel & 0xff];
		if (saturation != 256) {
			int gray = (red * 54 + green * 183 + blue * 19) >> 8;
			red = clamp_byte(gray + (((red - gray) * saturation) >> 8));
			green = clamp_byte(gray + (((green - gray) * saturation) >> 8));
			blue = clamp_byte(gray + (((blue - gray) * saturation) >> 8));
		}
		pixels[i] = (pixel & 0xff000000) | (red << 16) | (green << 8) | blue;
	}
}


void
Adjuster::Apply(Raster& raster, const PixelRect& wanted) const
{
	PixelRect area = wanted.Intersect(raster.Bounds());
	parallel_for(area.Height(), 16, [&](int from, int to) {
		for (int y = from; y < to; y++)
			Apply(raster.Row(area.top + y) + area.left, area.Width());
	});
}


// The value below which the given part of all counted pixels is
static int
percentile(const uint32_t* histogram, uint64_t total, double part)
{
	uint64_t wanted = (uint64_t)(total * part);
	uint64_t sum = 0;
	for (int i = 0; i < 256; i++) {
		sum += histogram[i];
		if (sum > wanted)
			return i;
	}
	return 255;
}


Adjustments
auto_enhance(const Pyramid& image)
{
	Adjustments result;
	if (!image.IsValid())
		return result;

	// A small version is enough, and noise and dead pixels don't count there.
	int level = 0;
	while (level + 1 < image.CountLevels()
		&& std::max(image.Level(level).Width(), image.Level(level).Height())
			> 640)
		level++;
	const Raster& source = image.Level(level);

	uint32_t histogram[256] = {};
	uint64_t total = 0;
	double sums[3] = {};
	uint64_t neutral = 0;
	double colorfulness = 0;
	for (int y = 0; y < source.Height(); y++) {
		for (int x = 0; x < source.Width(); x++) {
			uint32_t pixel = source.PixelAt(x, y);
			if ((pixel >> 24) < 128)
				continue;
			pixel = unpremultiply(pixel);
			int red = (pixel >> 16) & 0xff;
			int green = (pixel >> 8) & 0xff;
			int blue = pixel & 0xff;
			int luma = pixel_luma(pixel);
			histogram[luma]++;
			total++;
			int highest = std::max(red, std::max(green, blue));
			int lowest = std::min(red, std::min(green, blue));
			colorfulness += highest - lowest;
			// Only what is nearly gray tells about the light it was taken
			// in; a meadow is green for another reason.
			if (highest > 40 && highest < 250
				&& highest - lowest < highest * 0.28) {
				sums[0] += red;
				sums[1] += green;
				sums[2] += blue;
				neutral++;
			}
		}
	}
	if (total == 0)
		return result;

	int low = percentile(histogram, total, 0.004);
	int high = percentile(histogram, total, 0.996);
	if (high - low < 12) {
		// one flat color: there is nothing to bring out
		return result;
	}

	float black = low / 255.0f;
	float white = high / 255.0f;
	result.blacks = -std::min(1.0f, black / kLevelRange) * 0.9f;
	result.whites = std::min(1.0f, (1 - white) / kLevelRange) * 0.9f;

	// where the middle comes to lie with these ends
	float from = -result.blacks * kLevelRange;
	float to = 1 - result.whites * kLevelRange;
	float median = percentile(histogram, total, 0.5) / 255.0f;
	median = std::min(0.98f, std::max(0.02f, (median - from) / (to - from)));
	if (median < 0.42f) {
		float missing = std::min(1.0f, (0.42f - median) / 0.32f);
		result.exposure = 0.75f * missing;
		result.shadows = 0.55f * missing;
	} else if (median > 0.66f) {
		float excess = std::min(1.0f, (median - 0.66f) / 0.3f);
		result.exposure = -0.3f * excess;
		result.highlights = -0.4f * excess;
	}

	// A picture whose tones are bunched together gets more contrast.
	float quarter = (percentile(histogram, total, 0.75)
		- percentile(histogram, total, 0.25)) / 255.0f / (to - from);
	if (quarter < 0.38f)
		result.contrast = 0.45f * (0.38f - quarter) / 0.38f;

	if (neutral > total / 20) {
		// as they are once the tones are spread, which spreads the cast too
		double mean[3];
		for (int c = 0; c < 3; c++) {
			mean[c] = std::max(0.05,
				(sums[c] / neutral / 255 - from) / (to - from));
		}
		double red = mean[0];
		double green = mean[1];
		double blue = mean[2];
		double gray = (red + green + blue) / 3;
		// half of the way: the warmth of an evening should stay
		double warm = (blue - red) / gray;
		double greenish = (green - (red + blue) / 2) / gray;
		result.warmth = (float)std::min(0.6, std::max(-0.6,
			warm * 0.5 * 2.2 / 0.44));
		result.tint = (float)std::min(0.3, std::max(-0.3,
			greenish * 0.5 * 2.2 / 0.22));
		if (fabsf(result.warmth) < 0.02f)
			result.warmth = 0;
		if (fabsf(result.tint) < 0.02f)
			result.tint = 0;
	}

	double colors = colorfulness / total;
	if (colors > 6 && colors < 70)
		result.saturation = (float)(0.22 * (70 - colors) / 64);
			// black and white pictures stay that
	result.sharpness = 0.2f;
	return result;
}


// #pragma mark - blur


// One dimension of a blur over "count" pixels, "stride" apart, for "lines"
// neighboring lines at once, which keeps the vertical direction in the cache.
static void
box_columns(const uint32_t* in, int inStride, uint32_t* out, int outStride,
	int lines, int count, int radius)
{
	const uint32_t window = radius * 2 + 1;
	const uint32_t factor = ((1u << 24) + window / 2) / window;
	std::vector<uint32_t> sums((size_t)lines * 4, 0);

	auto add = [&](const uint32_t* row, int sign) {
		const uint8_t* bytes = (const uint8_t*)row;
		if (sign > 0) {
			for (int i = 0; i < lines * 4; i++)
				sums[i] += bytes[i];
		} else {
			for (int i = 0; i < lines * 4; i++)
				sums[i] -= bytes[i];
		}
	};
	auto line = [&](int y) {
		return in + (size_t)std::min(std::max(y, 0), count - 1) * inStride;
	};

	for (int y = -radius; y <= radius; y++)
		add(line(y), 1);
	for (int y = 0; y < count; y++) {
		uint8_t* bytes = (uint8_t*)(out + (size_t)y * outStride);
		for (int i = 0; i < lines * 4; i++)
			bytes[i] = (sums[i] * (uint64_t)factor + (1u << 23)) >> 24;
		add(line(y + radius + 1), 1);
		add(line(y - radius), -1);
	}
}


static void
box_row(const uint32_t* in, uint32_t* out, int count, int radius)
{
	const uint32_t window = radius * 2 + 1;
	const uint64_t factor = ((1u << 24) + window / 2) / window;
	const uint8_t* from = (const uint8_t*)in;
	uint8_t* to = (uint8_t*)out;
	uint32_t sums[4] = {};
	for (int x = -radius; x <= radius; x++) {
		int at = std::min(std::max(x, 0), count - 1) * 4;
		for (int c = 0; c < 4; c++)
			sums[c] += from[at + c];
	}
	for (int x = 0; x < count; x++) {
		int enter = std::min(x + radius + 1, count - 1) * 4;
		int leave = std::max(x - radius, 0) * 4;
		for (int c = 0; c < 4; c++) {
			to[x * 4 + c] = (sums[c] * factor + (1u << 23)) >> 24;
			sums[c] += from[enter + c] - from[leave + c];
		}
	}
}


// A small blur with its exact weights. Boxes are too coarse for it.
static void
kernel_pass(const Raster& in, Raster& out, const std::vector<int>& kernel,
	bool vertical)
{
	const int radius = (int)kernel.size() - 1;
	const int width = in.Width();
	const int height = in.Height();
	parallel_for(height, 16, [&](int from, int to) {
		std::vector<uint32_t> sums((size_t)width * 4);
		for (int y = from; y < to; y++) {
			std::fill(sums.begin(), sums.end(), 1u << 15);
			for (int k = -radius; k <= radius; k++) {
				uint32_t weight = kernel[abs(k)];
				if (vertical) {
					const uint8_t* row = (const uint8_t*)in.Row(
						std::min(std::max(y + k, 0), height - 1));
					for (int i = 0; i < width * 4; i++)
						sums[i] += row[i] * weight;
				} else {
					const uint8_t* row = (const uint8_t*)in.Row(y);
					for (int x = 0; x < width; x++) {
						int at = std::min(std::max(x + k, 0), width - 1) * 4;
						for (int c = 0; c < 4; c++)
							sums[x * 4 + c] += row[at + c] * weight;
					}
				}
			}
			uint8_t* target = (uint8_t*)out.Row(y);
			for (int i = 0; i < width * 4; i++)
				target[i] = std::min(255u, sums[i] >> 16);
		}
	});
}


// Blurs a whole raster, of opaque or premultiplied colors.
static bool
blur_whole(Raster& raster, double sigma)
{
	MutableRasterRef other = create_raster(raster.Width(), raster.Height(),
		raster.HasAlpha());
	if (other == NULL)
		return false;

	if (sigma < 3) {
		int radius = std::max(1, (int)ceil(sigma * 3));
		std::vector<double> weights(radius + 1);
		double sum = 0;
		for (int i = 0; i <= radius; i++) {
			weights[i] = exp(-i * i / (2 * sigma * sigma));
			sum += i == 0 ? weights[i] : weights[i] * 2;
		}
		std::vector<int> kernel(radius + 1);
		int whole = 0;
		for (int i = radius; i > 0; i--) {
			kernel[i] = (int)(weights[i] / sum * 65536 + 0.5);
			whole += kernel[i] * 2;
		}
		kernel[0] = 65536 - whole;
		kernel_pass(raster, *other, kernel, false);
		kernel_pass(*other, raster, kernel, true);
		return true;
	}

	// three boxes come close to a bell curve
	int radii[3];
	double ideal = sqrt(sigma * sigma * 12 / 3 + 1);
	int lower = (int)floor(ideal);
	if (lower % 2 == 0)
		lower--;
	int small = (int)floor((12 * sigma * sigma - 3.0 * lower * lower
		- 12.0 * lower - 9) / (-4.0 * lower - 4) + 0.5);
	for (int i = 0; i < 3; i++)
		radii[i] = ((i < small ? lower : lower + 2) - 1) / 2;

	const int width = raster.Width();
	const int height = raster.Height();
	for (int pass = 0; pass < 3; pass++) {
		int radius = std::max(1, radii[pass]);
		parallel_for(height, 16, [&](int from, int to) {
			for (int y = from; y < to; y++)
				box_row(raster.Row(y), other->Row(y), width, radius);
		});
		const int block = 64;
		parallel_for((width + block - 1) / block, 1, [&](int from, int to) {
			int left = from * block;
			int lines = std::min(to * block, width) - left;
			box_columns(other->Row(0) + left, other->Stride(),
				raster.Row(0) + left, raster.Stride(), lines, height, radius);
		});
	}
	return true;
}


// A copy of the area, ready to be blurred
static MutableRasterRef
copy_premultiplied(const Raster& raster, const PixelRect& area)
{
	MutableRasterRef copy = create_raster(area.Width(), area.Height(),
		raster.HasAlpha());
	if (copy == NULL)
		return copy;
	parallel_for(area.Height(), 32, [&](int from, int to) {
		for (int y = from; y < to; y++) {
			const uint32_t* in = raster.Row(area.top + y) + area.left;
			uint32_t* out = copy->Row(y);
			if (raster.HasAlpha()) {
				for (int x = 0; x < area.Width(); x++)
					out[x] = premultiply(in[x]);
			} else {
				for (int x = 0; x < area.Width(); x++)
					out[x] = in[x] | 0xff000000;
			}
		}
	});
	return copy;
}


bool
blur_area(Raster& raster, const PixelRect& wanted, double radius)
{
	PixelRect area = wanted.Intersect(raster.Bounds());
	double sigma = radius / 2;
	if (area.IsEmpty() || sigma < 0.15)
		return true;

	// What is around the area takes part, so that its edges fit in.
	int margin = (int)ceil(sigma * 3);
	PixelRect around = PixelRect(area.left - margin, area.top - margin,
		area.right + margin, area.bottom + margin).Intersect(raster.Bounds());
	MutableRasterRef copy = copy_premultiplied(raster, around);
	if (copy == NULL || !blur_whole(*copy, sigma))
		return false;

	parallel_for(area.Height(), 32, [&](int from, int to) {
		for (int y = area.top + from; y < area.top + to; y++) {
			const uint32_t* in = copy->Row(y - around.top) + area.left
				- around.left;
			uint32_t* out = raster.Row(y) + area.left;
			for (int x = 0; x < area.Width(); x++)
				out[x] = raster.HasAlpha() ? unpremultiply(in[x]) : in[x];
		}
	});
	return true;
}


bool
sharpen_area(Raster& raster, const PixelRect& wanted, double amount,
	double radius)
{
	PixelRect area = wanted.Intersect(raster.Bounds());
	double sigma = radius / 2;
	if (area.IsEmpty() || amount <= 0 || sigma < 0.15)
		return true;

	int margin = (int)ceil(sigma * 3);
	PixelRect around = PixelRect(area.left - margin, area.top - margin,
		area.right + margin, area.bottom + margin).Intersect(raster.Bounds());
	MutableRasterRef copy = copy_premultiplied(raster, around);
	if (copy == NULL || !blur_whole(*copy, sigma))
		return false;

	const int strength = (int)(amount * 256);
	parallel_for(area.Height(), 16, [&](int from, int to) {
		for (int y = area.top + from; y < area.top + to; y++) {
			const uint32_t* soft = copy->Row(y - around.top) + area.left
				- around.left;
			uint32_t* out = raster.Row(y) + area.left;
			for (int x = 0; x < area.Width(); x++) {
				uint32_t pixel = out[x];
				uint32_t blurred = raster.HasAlpha() ? unpremultiply(soft[x])
					: soft[x];
				// The brightness only: sharpened colors get fringes. Small
				// differences are noise.
				int difference = pixel_luma(pixel) - pixel_luma(blurred);
				if (difference > -2 && difference < 2)
					continue;
				int delta = difference * strength / 256;
				out[x] = (pixel & 0xff000000)
					| make_pixel(clamp_byte(((pixel >> 16) & 0xff) + delta),
						clamp_byte(((pixel >> 8) & 0xff) + delta),
						clamp_byte((pixel & 0xff) + delta), 0);
			}
		}
	});
	return true;
}


void
pixelate_area(Raster& raster, const PixelRect& wanted, double blockSize)
{
	PixelRect area = wanted.Intersect(raster.Bounds());
	if (area.IsEmpty() || blockSize < 1.5)
		return;
	const bool alpha = raster.HasAlpha();
	const int firstBlock = (int)((area.top - wanted.top) / blockSize);
	const int lastBlock = (int)((area.bottom - 1 - wanted.top) / blockSize);
	const int firstColumn = (int)((area.left - wanted.left) / blockSize);
	const int lastColumn = (int)((area.right - 1 - wanted.left) / blockSize);

	parallel_for(lastBlock - firstBlock + 1, 1, [&](int from, int to) {
		for (int block = firstBlock + from; block < firstBlock + to; block++) {
			int top = std::max(area.top,
				wanted.top + (int)(block * blockSize + 0.5));
			int bottom = std::min(area.bottom,
				wanted.top + (int)((block + 1) * blockSize + 0.5));
			for (int column = firstColumn; column <= lastColumn; column++) {
				int left = std::max(area.left,
					wanted.left + (int)(column * blockSize + 0.5));
				int right = std::min(area.right,
					wanted.left + (int)((column + 1) * blockSize + 0.5));
				if (left >= right || top >= bottom)
					continue;
				uint64_t sums[4] = {};
				for (int y = top; y < bottom; y++) {
					const uint32_t* row = raster.Row(y);
					for (int x = left; x < right; x++) {
						uint32_t pixel = alpha ? premultiply(row[x])
							: row[x] | 0xff000000;
						for (int c = 0; c < 4; c++)
							sums[c] += (pixel >> (c * 8)) & 0xff;
					}
				}
				uint64_t count = (uint64_t)(bottom - top) * (right - left);
				uint32_t mean = 0;
				for (int c = 0; c < 4; c++) {
					mean |= (uint32_t)((sums[c] + count / 2) / count)
						<< (c * 8);
				}
				mean = unpremultiply(mean);
				for (int y = top; y < bottom; y++) {
					std::fill(raster.Row(y) + left, raster.Row(y) + right,
						mean);
				}
			}
		}
	});
}


// #pragma mark - geometry


MutableRasterRef
turn_raster(const Raster& from, turn what)
{
	const int width = from.Width();
	const int height = from.Height();
	bool swapped = what == kTurnRight || what == kTurnLeft;
	MutableRasterRef result = create_raster(swapped ? height : width,
		swapped ? width : height, from.HasAlpha());
	if (result == NULL)
		return result;

	if (!swapped) {
		parallel_for(height, 32, [&](int first, int last) {
			for (int y = first; y < last; y++) {
				const uint32_t* in = from.Row(what == kFlipHorizontal ? y
					: height - 1 - y);
				uint32_t* out = result->Row(y);
				if (what == kFlipVertical)
					memcpy(out, in, (size_t)width * 4);
				else {
					for (int x = 0; x < width; x++)
						out[x] = in[width - 1 - x];
				}
			}
		});
		return result;
	}

	// in tiles, as one of both sides jumps from row to row
	const int tile = 32;
	parallel_for((width + tile - 1) / tile, 1, [&](int first, int last) {
		int top = first * tile;
		int bottom = std::min(last * tile, width);
		for (int left = 0; left < height; left += tile) {
			int right = std::min(left + tile, height);
			for (int y = top; y < bottom; y++) {
				uint32_t* out = result->Row(y);
				int column = what == kTurnRight ? y : width - 1 - y;
				for (int x = left; x < right; x++) {
					int row = what == kTurnRight ? height - 1 - x : x;
					out[x] = from.Row(row)[column];
				}
			}
		}
	});
	return result;
}


MutableRasterRef
crop_raster(const Raster& from, const PixelRect& wanted)
{
	PixelRect area = wanted.Intersect(from.Bounds());
	if (area.IsEmpty())
		return MutableRasterRef();
	MutableRasterRef result = create_raster(area.Width(), area.Height(),
		from.HasAlpha());
	if (result == NULL)
		return result;
	parallel_for(area.Height(), 32, [&](int first, int last) {
		for (int y = first; y < last; y++) {
			memcpy(result->Row(y), from.Row(area.top + y) + area.left,
				(size_t)area.Width() * 4);
		}
	});
	return result;
}
