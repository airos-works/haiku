/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef BLEND_ROWS_H
#define BLEND_ROWS_H


#include <SupportDefs.h>

#if defined(__SSE2__)
#	include <emmintrin.h>
#	define BLEND_ROWS_SIMD 1
#elif defined(__aarch64__) && defined(__ARM_NEON)
	// the header narrows, which our flags make an error
#	pragma GCC diagnostic push
#	pragma GCC diagnostic ignored "-Wnarrowing"
#	include <arm_neon.h>
#	pragma GCC diagnostic pop
#	define BLEND_ROWS_SIMD 1
#endif


/*!	Alpha blending of rows of 32 bit pixels, four at once where the CPU can.
	The result is the same as that of the plain versions (in the namespace
	Plain), bit by bit: which one drew a pixel depends on the clipping, and
	must not show. BlendRowsTest compares them.

	The pixels are B_RGBA32 in memory order (blue, green, red, alpha).
*/
namespace BlendRows {


namespace Plain {


/*!	What B_OP_ALPHA does with a bitmap in B_PIXEL_ALPHA and B_ALPHA_OVERLAY:
	opaque pixels are copied, others mixed in; the destination keeps its alpha.
*/
static inline void
BlendBitmap(uint8* dst, const uint8* src, int32 count)
{
	for (; count > 0; count--, src += 4, dst += 4) {
		const int32 alpha = src[3];
		if (alpha == 255) {
			*(uint32*)dst = *(const uint32*)src;
			continue;
		}
		dst[0] = ((src[0] - dst[0]) * alpha + (dst[0] << 8)) >> 8;
		dst[1] = ((src[1] - dst[1]) * alpha + (dst[1] << 8)) >> 8;
		dst[2] = ((src[2] - dst[2]) * alpha + (dst[2] << 8)) >> 8;
	}
}


/*!	Mixes one color into the row. \a color is what is added to each pixel (the
	channels multiplied by the alpha already, and an alpha of 0), \a inverse is
	255 minus the alpha. The destination becomes opaque.
*/
static inline void
BlendColor(uint8* dst, const uint8 color[4], uint8 inverse, int32 count)
{
	for (; count > 0; count--, dst += 4) {
		dst[0] = ((dst[0] * inverse) >> 8) + color[0];
		dst[1] = ((dst[1] * inverse) >> 8) + color[1];
		dst[2] = ((dst[2] * inverse) >> 8) + color[2];
		dst[3] = 255;
	}
}


/*!	Mixes the row in with one alpha for all pixels, rounded to the nearest
	value. The destination keeps its alpha.
*/
static inline void
BlendConstant(uint8* dst, const uint8* src, uint8 alpha, int32 count)
{
	const uint32 inverse = 255 - alpha;
	for (; count > 0; count--, src += 4, dst += 4) {
		dst[0] = (src[0] * alpha + dst[0] * inverse + 127) / 255;
		dst[1] = (src[1] * alpha + dst[1] * inverse + 127) / 255;
		dst[2] = (src[2] * alpha + dst[2] * inverse + 127) / 255;
	}
}


//!	The same with the alpha of each pixel, multiplied by \a alpha.
static inline void
BlendPixels(uint8* dst, const uint8* src, uint8 alpha, int32 count)
{
	for (; count > 0; count--, src += 4, dst += 4) {
		const uint32 cover = src[3] * alpha / 255;
		const uint32 inverse = 255 - cover;
		dst[0] = (src[0] * cover + dst[0] * inverse + 127) / 255;
		dst[1] = (src[1] * cover + dst[1] * inverse + 127) / 255;
		dst[2] = (src[2] * cover + dst[2] * inverse + 127) / 255;
	}
}


}	// namespace Plain


#ifdef BLEND_ROWS_SIMD


// The few operations needed: four pixels of 8 bits per channel, or two of 16.
#ifdef __SSE2__

typedef __m128i Bytes;
typedef __m128i Words;

static inline Bytes Load(const uint8* from)
	{ return _mm_loadu_si128((const __m128i*)from); }
static inline void Store(uint8* to, Bytes pixels)
	{ _mm_storeu_si128((__m128i*)to, pixels); }
static inline Bytes AllBytes(uint32 pixel)
	{ return _mm_set1_epi32(pixel); }
static inline Words AllWords(uint16 value)
	{ return _mm_set1_epi16(value); }
static inline Words Low(Bytes pixels)
	{ return _mm_unpacklo_epi8(pixels, _mm_setzero_si128()); }
static inline Words High(Bytes pixels)
	{ return _mm_unpackhi_epi8(pixels, _mm_setzero_si128()); }
static inline Bytes Join(Words low, Words high)
	{ return _mm_packus_epi16(low, high); }
static inline Words AlphaOf(Words pixels)
{
	return _mm_shufflehi_epi16(_mm_shufflelo_epi16(pixels, 0xff), 0xff);
}
static inline Words Add(Words a, Words b)
	{ return _mm_add_epi16(a, b); }
static inline Words Subtract(Words a, Words b)
	{ return _mm_sub_epi16(a, b); }
static inline Words Multiply(Words a, Words b)
	{ return _mm_mullo_epi16(a, b); }
static inline Words DivideBy256(Words a)
	{ return _mm_srli_epi16(a, 8); }
static inline Words DivideBy255(Words a)
{
	// exact for all of the 16 bits
	return _mm_srli_epi16(_mm_mulhi_epu16(a, _mm_set1_epi16((short)0x8081)), 7);
}
static inline Bytes Or(Bytes a, Bytes b)
	{ return _mm_or_si128(a, b); }
//! The bits of \a a where the mask is set, and those of \a b elsewhere
static inline Bytes Select(Bytes mask, Bytes a, Bytes b)
{
	return _mm_or_si128(_mm_and_si128(mask, a), _mm_andnot_si128(mask, b));
}
//! Which pixels have all the bits in \a bits set
static inline Bytes HasBits(Bytes pixels, Bytes bits)
	{ return _mm_cmpeq_epi32(_mm_and_si128(pixels, bits), bits); }
static inline bool AllSet(Bytes mask)
	{ return _mm_movemask_epi8(mask) == 0xffff; }
static inline bool NoneSet(Bytes pixels)
{
	return _mm_movemask_epi8(_mm_cmpeq_epi8(pixels, _mm_setzero_si128()))
		== 0xffff;
}
static inline Bytes And(Bytes a, Bytes b)
	{ return _mm_and_si128(a, b); }

#else	// NEON

typedef uint8x16_t Bytes;
typedef uint16x8_t Words;

static inline Bytes Load(const uint8* from)
	{ return vld1q_u8(from); }
static inline void Store(uint8* to, Bytes pixels)
	{ vst1q_u8(to, pixels); }
static inline Bytes AllBytes(uint32 pixel)
	{ return vreinterpretq_u8_u32(vdupq_n_u32(pixel)); }
static inline Words AllWords(uint16 value)
	{ return vdupq_n_u16(value); }
static inline Words Low(Bytes pixels)
	{ return vmovl_u8(vget_low_u8(pixels)); }
static inline Words High(Bytes pixels)
	{ return vmovl_u8(vget_high_u8(pixels)); }
static inline Bytes Join(Words low, Words high)
	{ return vcombine_u8(vqmovn_u16(low), vqmovn_u16(high)); }
static inline Words AlphaOf(Words pixels)
{
	return vcombine_u16(vdup_lane_u16(vget_low_u16(pixels), 3),
		vdup_lane_u16(vget_high_u16(pixels), 3));
}
static inline Words Add(Words a, Words b)
	{ return vaddq_u16(a, b); }
static inline Words Subtract(Words a, Words b)
	{ return vsubq_u16(a, b); }
static inline Words Multiply(Words a, Words b)
	{ return vmulq_u16(a, b); }
static inline Words DivideBy256(Words a)
	{ return vshrq_n_u16(a, 8); }
static inline Words DivideBy255(Words a)
{
	// exact for all of the 16 bits
	return vshrq_n_u16(vcombine_u16(
		vshrn_n_u32(vmull_n_u16(vget_low_u16(a), 0x8081), 16),
		vshrn_n_u32(vmull_n_u16(vget_high_u16(a), 0x8081), 16)), 7);
}
static inline Bytes Or(Bytes a, Bytes b)
	{ return vorrq_u8(a, b); }
//! The bits of \a a where the mask is set, and those of \a b elsewhere
static inline Bytes Select(Bytes mask, Bytes a, Bytes b)
	{ return vbslq_u8(mask, a, b); }
//! Which pixels have all the bits in \a bits set
static inline Bytes HasBits(Bytes pixels, Bytes bits)
{
	return vreinterpretq_u8_u32(vceqq_u32(vreinterpretq_u32_u8(
		vandq_u8(pixels, bits)), vreinterpretq_u32_u8(bits)));
}
static inline bool AllSet(Bytes mask)
	{ return vminvq_u8(mask) == 0xff; }
static inline bool NoneSet(Bytes pixels)
	{ return vmaxvq_u8(pixels) == 0; }
static inline Bytes And(Bytes a, Bytes b)
	{ return vandq_u8(a, b); }

#endif	// NEON


static inline void
BlendBitmap(uint8* dst, const uint8* src, int32 count)
{
	const Bytes alphaBits = AllBytes(0xff000000);
	const Words k256 = AllWords(256);
	for (; count >= 4; count -= 4, src += 16, dst += 16) {
		const Bytes from = Load(src);
		const Bytes opaque = HasBits(from, alphaBits);
		if (AllSet(opaque)) {
			Store(dst, from);
			continue;
		}
		if (NoneSet(And(from, alphaBits)))
			continue;

		const Bytes to = Load(dst);
		// (src - dst) * alpha + dst * 256 is src * alpha + dst * (256 - alpha),
		// which fits in 16 bits
		Words alpha = AlphaOf(Low(from));
		const Words low = DivideBy256(Add(Multiply(Low(from), alpha),
			Multiply(Low(to), Subtract(k256, alpha))));
		alpha = AlphaOf(High(from));
		const Words high = DivideBy256(Add(Multiply(High(from), alpha),
			Multiply(High(to), Subtract(k256, alpha))));
		const Bytes mixed = Select(alphaBits, to, Join(low, high));
		Store(dst, Select(opaque, from, mixed));
	}
	Plain::BlendBitmap(dst, src, count);
}


static inline void
BlendColor(uint8* dst, const uint8 color[4], uint8 inverse, int32 count)
{
	const Bytes alphaBits = AllBytes(0xff000000);
	const Words factor = AllWords(inverse);
	const Words add = Low(AllBytes(color[0] | (color[1] << 8)
		| (color[2] << 16)));
	for (; count >= 4; count -= 4, dst += 16) {
		const Bytes to = Load(dst);
		Store(dst, Or(alphaBits, Join(
			Add(DivideBy256(Multiply(Low(to), factor)), add),
			Add(DivideBy256(Multiply(High(to), factor)), add))));
	}
	Plain::BlendColor(dst, color, inverse, count);
}


static inline void
BlendConstant(uint8* dst, const uint8* src, uint8 alpha, int32 count)
{
	const Bytes alphaBits = AllBytes(0xff000000);
	const Words factor = AllWords(alpha);
	const Words inverse = AllWords(255 - alpha);
	const Words half = AllWords(127);
	for (; count >= 4; count -= 4, src += 16, dst += 16) {
		const Bytes from = Load(src);
		const Bytes to = Load(dst);
		const Words low = DivideBy255(Add(half, Add(
			Multiply(Low(from), factor), Multiply(Low(to), inverse))));
		const Words high = DivideBy255(Add(half, Add(
			Multiply(High(from), factor), Multiply(High(to), inverse))));
		Store(dst, Select(alphaBits, to, Join(low, high)));
	}
	Plain::BlendConstant(dst, src, alpha, count);
}


static inline void
BlendPixels(uint8* dst, const uint8* src, uint8 alpha, int32 count)
{
	const Bytes alphaBits = AllBytes(0xff000000);
	const Words factor = AllWords(alpha);
	const Words k255 = AllWords(255);
	const Words half = AllWords(127);
	for (; count >= 4; count -= 4, src += 16, dst += 16) {
		const Bytes from = Load(src);
		if (NoneSet(And(from, alphaBits)))
			continue;
		const Bytes to = Load(dst);
		// a cover of 0 or 255 leaves dst or gives src exactly
		Words cover = DivideBy255(Multiply(AlphaOf(Low(from)), factor));
		const Words low = DivideBy255(Add(half, Add(
			Multiply(Low(from), cover),
			Multiply(Low(to), Subtract(k255, cover)))));
		cover = DivideBy255(Multiply(AlphaOf(High(from)), factor));
		const Words high = DivideBy255(Add(half, Add(
			Multiply(High(from), cover),
			Multiply(High(to), Subtract(k255, cover)))));
		Store(dst, Select(alphaBits, to, Join(low, high)));
	}
	Plain::BlendPixels(dst, src, alpha, count);
}


#else	// !BLEND_ROWS_SIMD

using Plain::BlendBitmap;
using Plain::BlendColor;
using Plain::BlendConstant;
using Plain::BlendPixels;

#endif


}	// namespace BlendRows


#endif	// BLEND_ROWS_H
