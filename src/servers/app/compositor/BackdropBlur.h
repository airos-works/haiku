/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef BACKDROP_BLUR_H
#define BACKDROP_BLUR_H

#include <algorithm>
#include <stdint.h>
#include <stdlib.h>


// CPU fallback and reference for Blend.comp. Use 16 bits per channel so
// that the integer filter weights (at most 256 in total) cannot overflow.
namespace BackdropBlur {

inline uint64_t
expand(uint32_t color)
{
	return (color & 0xff00ffu) | (uint64_t(color & 0xff00u) << 24);
}


inline uint32_t
pack(uint64_t sum, unsigned shift)
{
	uint64_t rounded = (sum + (0x100010001ULL << (shift - 1))) >> shift;
	return 0xff000000u | (rounded & 0xff00ffu) | ((rounded >> 24) & 0xff00u);
}


inline bool
Apply(void* bits, int width, int height, int stride)
{
	if (width <= 0 || height <= 0 || uint64_t(width) * height > 32 * 1024 * 1024)
		return false;
	int cols = (width + 7) / 8;
	int rows = (height + 7) / 8;
	uint32_t* image = (uint32_t*)malloc(2 * cols * rows * sizeof(uint32_t));
	if (!image)
		return false;
	uint32_t* temp = image + cols * rows;
	auto row = [&](int y) {
		return (uint32_t*)((uint8_t*)bits + size_t(y) * stride);
	};
	for (int y = 0; y < rows; y++) {
		for (int x = 0; x < cols; x++) {
			uint64_t sum = 0;
			for (int j = 0; j < 8; j++) {
				const uint32_t* src = row(std::min(8 * y + j, height - 1));
				for (int i = 0; i < 8; i++)
					sum += expand(src[std::min(8 * x + i, width - 1)]);
			}
			image[y * cols + x] = pack(sum, 6);
		}
	}

	// Separable five-tap binomial filter on the reduced image.
	auto filter = [](const uint32_t* src, int pos, int last, int step) {
		auto tap = [&](int delta) {
			return expand(src[std::max(0, std::min(pos + delta, last)) * step]);
		};
		return pack(tap(-2) + 4 * tap(-1) + 6 * tap(0) + 4 * tap(1) + tap(2), 4);
	};
	for (int y = 0; y < rows; y++) {
		for (int x = 0; x < cols; x++)
			temp[y * cols + x] = filter(image + y * cols, x, cols - 1, 1);
	}
	for (int y = 0; y < rows; y++) {
		for (int x = 0; x < cols; x++)
			image[y * cols + x] = filter(temp + x, y, rows - 1, cols);
	}

	// Bilinear reconstruction at pixel centers.
	for (int y = 0; y < height; y++) {
		uint32_t* dst = row(y);
		int v = (y + 4) / 8;
		int fy = 2 * ((y + 4) % 8) + 1;
		uint32_t* top = image + std::max(0, v - 1) * cols;
		uint32_t* bottom = image + std::min(rows - 1, v) * cols;
		for (int x = 0; x < width; x++) {
			int u = (x + 4) / 8;
			int fx = 2 * ((x + 4) % 8) + 1;
			int l = std::max(0, u - 1);
			int r = std::min(cols - 1, u);
			uint64_t a = expand(top[l]) * (16 - fx) + expand(top[r]) * fx;
			uint64_t b = expand(bottom[l]) * (16 - fx) + expand(bottom[r]) * fx;
			dst[x] = pack(a * (16 - fy) + b * fy, 8);
		}
	}
	free(image);
	return true;
}

} // namespace BackdropBlur

#endif
