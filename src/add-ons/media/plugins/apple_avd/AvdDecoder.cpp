/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The picture handling (references, output order, the copies out) is
 * sunxi_cedar's CedarDecoder's, for H.264, HEVC and VP9. Pictures of more
 * than eight bits (HEVC Main 10, VP9 profile 2, H.264 High 10 and High
 * 4:2:2) are P010 in the decoder's memory (P210 for 4:2:2); they go out as
 * P010, or rounded to eight bits for the other formats.
 */


#include "AvdDecoder.h"

#include <new>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON)
	// the header's vector literals narrow, which Haiku's flags warn about
#	pragma GCC diagnostic push
#	pragma GCC diagnostic ignored "-Wnarrowing"
#	include <arm_neon.h>
#	pragma GCC diagnostic pop
#endif


//#define TRACE_AVD
#ifdef TRACE_AVD
#	define TRACE(x...) fprintf(stderr, "apple_avd: " x)
#else
#	define TRACE(x...) ;
#endif


// the references, the current picture, the ones waiting to be shown and
// a few with the caller
static const size_t kMaxFrames = 36;


AvdDecoder::AvdDecoder(Codec codec)
	:
	fCodec(codec),
	fEngine(fDevice),
	fH264(NULL),
	fSlice(NULL),
	fFirst(NULL),
	fPrevious(NULL),
	fHavePrevious(false),
	fHevc(NULL),
	fHevcSlice(NULL),
	fHevcFirst(NULL),
	fNoRaslOutput(false),
	fVp9(NULL),
	fVp9Frame(NULL),
	fVp9Counts(NULL),
	fVp9Previous(-1),
	fVp9FailedInARow(0),
	fCurrent(-1),
	fSkipping(false),
	fAwaitRandomAccess(true),
	fSkipBefore(INT64_MIN),
	fReorder(0),
	fDpbSize(1),
	fDecoded(0),
	fFailed(0)
{
	fError[0] = fParseError[0] = '\0';
	for (int i = 0; i < VP9_REF_SLOTS; i++)
		fVp9Slots[i] = -1;
	// never moved: a picture is copied out while the next one is decoded
	fFrames.reserve(kMaxFrames);
}


AvdDecoder::~AvdDecoder()
{
	Close();
}


status_t
AvdDecoder::_Fail(status_t status, const char* format, ...)
{
	va_list args;
	va_start(args, format);
	vsnprintf(fError, sizeof(fError), format, args);
	va_end(args);
	return status;
}


status_t
AvdDecoder::Open(bool fake)
{
	if (fDevice.IsOpen())
		return B_OK;
	status_t status = fDevice.Open(fake);
	if (status != B_OK) {
		return _Fail(status, "%s: %s", APPLE_AVD_DEVICE_PATH,
			strerror(status));
	}
	if (fCodec == VP9) {
		fVp9 = new(std::nothrow) Vp9State;
		fVp9Frame = new(std::nothrow) Vp9Frame;
		fVp9Counts = new(std::nothrow) Vp9Counts;
		if (fVp9 == NULL || fVp9Frame == NULL || fVp9Counts == NULL) {
			Close();
			return B_NO_MEMORY;
		}
		vp9_init(fVp9);
		// (profiles 1 and 3, twelve bits: the M1's pipe was not seen to
		// decode them, AvdVp9.cpp; avd_decode: AVD_VP9_HIGH=7 tries them)
#if defined(AVD_TEST_HOOKS) || !defined(__HAIKU__)
		if (getenv("AVD_VP9_HIGH") != NULL)
			fVp9->highProfiles = strtoul(getenv("AVD_VP9_HIGH"), NULL, 0);
#endif
	} else if (fCodec == HEVC) {
		fHevc = new(std::nothrow) HevcState;
		fHevcSlice = new(std::nothrow) HevcSlice;
		fHevcFirst = new(std::nothrow) HevcSlice;
		if (fHevc == NULL || fHevcSlice == NULL || fHevcFirst == NULL) {
			Close();
			return B_NO_MEMORY;
		}
		hevc_init(fHevc);
		// 4:2:2, 4:4:4 and twelve bits: the range extension's formats, not
		// its coding tools
		fHevc->highProfiles = HEVC_HIGH_422 | HEVC_HIGH_444
			| HEVC_HIGH_12_BITS;
#if defined(AVD_TEST_HOOKS) || !defined(__HAIKU__)
		// (avd_decode: AVD_HEVC_HIGH=1 only 4:2:2, and so on)
		if (getenv("AVD_HEVC_HIGH") != NULL)
			fHevc->highProfiles = strtoul(getenv("AVD_HEVC_HIGH"), NULL, 0);
#endif
	} else {
		fH264 = new(std::nothrow) H264State;
		fSlice = new(std::nothrow) H264Slice;
		fFirst = new(std::nothrow) H264Slice;
		fPrevious = new(std::nothrow) H264Slice;
		if (fH264 == NULL || fSlice == NULL || fFirst == NULL
			|| fPrevious == NULL) {
			Close();
			return B_NO_MEMORY;
		}
		h264_init(fH264);
		fH264->highProfiles = 1;
	}
	Reset();
	return B_OK;
}


void
AvdDecoder::Close()
{
	fOutput.clear();
	for (AvdFrame* frame : fFrames) {
		fEngine.FreeFrame(*frame);
		delete frame;
	}
	fFrames.clear();
	fCurrent = -1;
	fEngine.Unconfigure();
	fDevice.Close();

	delete fH264;
	delete fSlice;
	delete fFirst;
	delete fPrevious;
	fH264 = NULL;
	fSlice = fFirst = fPrevious = NULL;
	delete fHevc;
	delete fHevcSlice;
	delete fHevcFirst;
	fHevc = NULL;
	fHevcSlice = fHevcFirst = NULL;
	delete fVp9;
	delete fVp9Frame;
	delete fVp9Counts;
	fVp9 = NULL;
	fVp9Frame = NULL;
	fVp9Counts = NULL;
}


//	#pragma mark - pictures in and out


status_t
AvdDecoder::PutNal(const uint8* nal, size_t size, int64 pts)
{
	if (!fDevice.IsOpen())
		return B_NO_INIT;
	if (fCodec == HEVC)
		return size >= 2 ? _PutHevc(nal, size, pts) : B_OK;
	if (fCodec == VP9)
		return B_BAD_VALUE;
	if (size < 1)
		return B_OK;

	int type = nal[0] & 0x1f;
	switch (type) {
		case 1:		// a slice
		case 5:		// of an IDR picture
			return _Slice(nal, size, pts);

		case 2:		// a slice in data partitions (Extended profile)
		case 3:
		case 4:
			return _Fail(B_NOT_SUPPORTED, "the decoder does not do this "
				"stream: data partitioning");

		case 7:		// sequence parameter set
		case 8:		// picture parameter set
		{
			_FinishPicture();
			Rbsp rbsp;
			if (rbsp_from_nal(&rbsp, nal, size) != 0)
				return B_NO_MEMORY;
			BitReader reader;
			br_init(&reader, rbsp.data, rbsp.size);
			int result = type == 7
				? h264_parse_sps(fH264, &reader, fParseError)
				: h264_parse_pps(fH264, &reader, fParseError);
			rbsp_free(&rbsp);
			if (result != 0) {
				TRACE("a parameter set that cannot be used: %s\n",
					fParseError);
			}
			return B_OK;
		}

		case 6:		// SEI
		case 9:		// access unit delimiter
		case 10:	// end of sequence
		case 11:	// end of stream
		case 14:
		case 15:
		case 16:
		case 17:
		case 18:
			// a new access unit (7.4.1.2.3)
			_FinishPicture();
			return B_OK;
	}
	return B_OK;
}


status_t
AvdDecoder::EndAccessUnit()
{
	_FinishPicture();
	return B_OK;
}


void
AvdDecoder::Drain()
{
	_FinishPicture();
	_BumpAll();
	if (fHevc != NULL)
		fHevc->firstPicture = 1;
}


void
AvdDecoder::Reset()
{
	fEngine.AbandonPicture();
	fOutput.clear();
	for (AvdFrame* frame : fFrames) {
		frame->current = frame->waiting = false;
		frame->ready = frame->held = 0;
	}
	fCurrent = -1;
	fSkipping = false;
	fHavePrevious = false;
	fAwaitRandomAccess = true;
	// the parameter sets stay, the references go
	if (fH264 != NULL) {
		for (int i = 0; i < H264_MAX_REFS; i++)
			fH264->refs[i].ref = 0;
		fH264->maxLongTermFrameIdx = -1;
	}
	if (fHevc != NULL) {
		for (int i = 0; i < HEVC_MAX_DPB; i++)
			fHevc->refs[i].used = 0;
		fHevc->firstPicture = 1;
	}
	fNoRaslOutput = false;
	if (fVp9 != NULL)
		vp9_reset(fVp9);
	for (int i = 0; i < VP9_REF_SLOTS; i++)
		fVp9Slots[i] = -1;
	fVp9Previous = -1;
}


bool
AvdDecoder::NextPicture(Picture& picture)
{
	if (fOutput.empty())
		return false;
	OutputEntry entry = fOutput.front();
	fOutput.pop_front();
	int32 index = entry.frame;

	AvdFrame& frame = *fFrames[index];
	frame.ready--;
	frame.held++;
	picture.frame = index;
	picture.pts = entry.pts;
	picture.poc = frame.poc;
	picture.width = frame.width;
	picture.height = frame.height;
	picture.bitDepth = frame.bitDepth;
	picture.chromaFormat = frame.chromaFormat;
	picture.corrupt = frame.corrupt;
	return true;
}


void
AvdDecoder::ReleasePicture(const Picture& picture)
{
	if (picture.frame < 0 || (size_t)picture.frame >= fFrames.size())
		return;
	AvdFrame& frame = *fFrames[picture.frame];
	if (frame.held > 0)
		frame.held--;
}


//	#pragma mark - copies out


static void
split_chroma(const uint8* source, uint8* cb, uint8* cr, uint32 count)
{
	uint32 i = 0;
#if defined(__ARM_NEON)
	for (; i + 16 <= count; i += 16) {
		uint8x16x2_t pairs = vld2q_u8(source + 2 * i);
		vst1q_u8(cb + i, pairs.val[0]);
		vst1q_u8(cr + i, pairs.val[1]);
	}
#endif
	for (; i < count; i++) {
		cb[i] = source[2 * i];
		cr[i] = source[2 * i + 1];
	}
}


/*!	\a count P010 samples (ten bits in the top of 16) to eight bits,
	rounded. */
static void
narrow_samples(const uint16* source, uint8* target, uint32 count)
{
	uint32 i = 0;
#if defined(__ARM_NEON)
	for (; i + 16 <= count; i += 16) {
		uint16x8_t low = vld1q_u16(source + i);
		uint16x8_t high = vld1q_u16(source + i + 8);
		vst1q_u8(target + i, vcombine_u8(vqrshrn_n_u16(low, 8),
			vqrshrn_n_u16(high, 8)));
	}
#endif
	for (; i < count; i++) {
		uint32 value = ((uint32)source[i] + 0x80) >> 8;
		target[i] = value > 255 ? 255 : (uint8)value;
	}
}


/*!	A row of the picture's luma (\a plane 0) or of its chroma pairs (1),
	cropped, as eight bit samples: where it is, or (more than eight bits)
	narrowed into \a scratch. A 4:4:4 picture's chroma comes as (width + 1)
	/ 2 pairs, every other one, in fChromaRow (with \a full: all of them,
	as the other rows, in \a scratch).
*/
const uint8*
AvdDecoder::_Row8(const AvdFrame& frame, int plane, uint32 row,
	uint8* scratch, bool full) const
{
	uint32 sampleSize = frame.bitDepth > 8 ? 2 : 1;
	const uint8* source;
	uint32 count;
	bool decimate = false;
	if (plane == 0) {
		source = frame.picture.address
			+ (size_t)(frame.cropTop + row) * frame.stride
			+ (size_t)frame.cropLeft * sampleSize;
		count = frame.width;
	} else {
		// (\a row: of the chroma's own rows, half as many for 4:2:0)
		uint32 top = frame.chromaFormat >= 2 ? frame.cropTop
			: frame.cropTop / 2;
		if (frame.chromaFormat == 3) {
			source = frame.picture.address + frame.lumaSize
				+ (size_t)(top + row) * frame.chromaStride
				+ (size_t)frame.cropLeft * 2 * sampleSize;
			count = frame.width * 2;
			decimate = !full;
		} else {
			source = frame.picture.address + frame.lumaSize
				+ (size_t)(top + row) * frame.chromaStride
				+ (size_t)(frame.cropLeft & ~1u) * sampleSize;
			count = (frame.width + 1) / 2 * 2;
		}
	}
	if (decimate) {
		uint32 pairs = (frame.width + 1) / 2;
		fChromaRow.resize((size_t)pairs * 2 + 32);
		uint8* out = fChromaRow.data();
		if (sampleSize == 1) {
			for (uint32 i = 0; i < pairs; i++) {
				out[2 * i] = source[4 * i];
				out[2 * i + 1] = source[4 * i + 1];
			}
		} else {
			const uint16* wide = (const uint16*)source;
			for (uint32 i = 0; i < pairs; i++) {
				uint16 pair[2] = { wide[4 * i], wide[4 * i + 1] };
				narrow_samples(pair, out + 2 * i, 2);
			}
		}
		return out;
	}
	if (sampleSize == 1)
		return source;
	narrow_samples((const uint16*)source, scratch, count);
	return scratch;
}


/*!	The chroma rows a copy has: those of 4:2:0, or (\a keep422, a 4:2:2
	or 4:4:4 picture) all of them. Of a 4:2:2 or 4:4:4 picture made 4:2:0,
	every other row is taken. */
static inline uint32
chroma_rows(const AvdFrame& frame, bool keep422, uint32& step)
{
	if (frame.chromaFormat >= 2 && keep422) {
		step = 1;
		return frame.height;
	}
	step = frame.chromaFormat >= 2 ? 2 : 1;
	return (frame.height + 1) / 2;
}


void
AvdDecoder::CopyPlanes(const Picture& picture, uint8* target, uint32 stride,
	bool interleaved, bool keep422)
{
	if (picture.frame < 0 || (size_t)picture.frame >= fFrames.size())
		return;
	const AvdFrame& frame = *fFrames[picture.frame];
	bool wide = frame.bitDepth > 8;
	if (wide) {
		// (narrowed straight into the target where it can be)
		fScratch.resize((size_t)frame.width + 64);
	}

	for (uint32 row = 0; row < frame.height; row++) {
		uint8* targetRow = target + (size_t)row * stride;
		const uint8* source = _Row8(frame, 0, row, targetRow);
		if (!wide)
			memcpy(targetRow, source, frame.width);
	}

	uint8* chromaTarget = target + (size_t)stride * frame.height;
	uint32 step;
	bool full = keep422 && interleaved;
	uint32 rows = chroma_rows(frame, full, step);
	bool full444 = full && frame.chromaFormat == 3;
	uint32 pairs = full444 ? frame.width : (frame.width + 1) / 2;
	// (NV24: chroma rows twice as long as the luma's)
	uint32 chromaStride = full444 ? stride * 2 : stride;
	if (interleaved) {
		for (uint32 row = 0; row < rows; row++) {
			uint8* targetRow = chromaTarget + (size_t)row * chromaStride;
			const uint8* source = _Row8(frame, 1, row * step, targetRow,
				full);
			if (source != targetRow)
				memcpy(targetRow, source, pairs * 2);
		}
		return;
	}
	if (!wide)
		fScratch.resize(1);
	uint32 halfStride = stride / 2;
	uint8* cb = chromaTarget;
	uint8* cr = chromaTarget + (size_t)halfStride * rows;
	for (uint32 row = 0; row < rows; row++) {
		split_chroma(_Row8(frame, 1, row * step, fScratch.data()),
			cb + (size_t)row * halfStride, cr + (size_t)row * halfStride,
			pairs);
	}
}


void
AvdDecoder::CopyPlanes16(const Picture& picture, uint8* target,
	uint32 stride, bool keep422)
{
	if (picture.frame < 0 || (size_t)picture.frame >= fFrames.size())
		return;
	const AvdFrame& frame = *fFrames[picture.frame];
	uint32 step;
	uint32 rows = chroma_rows(frame, keep422, step);
	bool full = keep422 && frame.chromaFormat == 3;
	uint32 pairs = full ? frame.width : (frame.width + 1) / 2;
	// (P410, P412: chroma rows twice as long as the luma's)
	uint32 chromaStride = full ? stride * 2 : stride;
	if (frame.bitDepth <= 8) {
		// (eight bit pictures as P010, for completeness)
		for (uint32 row = 0; row < frame.height + rows; row++) {
			int plane = row < frame.height ? 0 : 1;
			uint32 planeRow = plane == 0 ? row : (row - frame.height) * step;
			const uint8* source = _Row8(frame, plane, planeRow, NULL, full);
			uint16* targetRow = (uint16*)(target + (plane == 0
				? (size_t)row * stride : (size_t)stride * frame.height
					+ (size_t)(row - frame.height) * chromaStride));
			uint32 count = plane == 0 ? frame.width : pairs * 2;
			for (uint32 i = 0; i < count; i++)
				targetRow[i] = (uint16)(source[i] << 8);
		}
		return;
	}

	const uint8* luma = frame.picture.address
		+ (size_t)frame.cropTop * frame.stride + (size_t)frame.cropLeft * 2;
	for (uint32 row = 0; row < frame.height; row++) {
		memcpy(target + (size_t)row * stride,
			luma + (size_t)row * frame.stride, (size_t)frame.width * 2);
	}
	uint32 top = frame.chromaFormat >= 2 ? frame.cropTop : frame.cropTop / 2;
	uint8* chromaTarget = target + (size_t)stride * frame.height;
	if (frame.chromaFormat == 3) {
		const uint16* chroma = (const uint16*)(frame.picture.address
			+ frame.lumaSize + (size_t)top * frame.chromaStride)
			+ (size_t)frame.cropLeft * 2;
		for (uint32 row = 0; row < rows; row++) {
			const uint16* source = (const uint16*)((const uint8*)chroma
				+ (size_t)row * step * frame.chromaStride);
			uint16* targetRow = (uint16*)(chromaTarget
				+ (size_t)row * chromaStride);
			if (full)
				memcpy(targetRow, source, (size_t)pairs * 4);
			else {
				// every other pair
				for (uint32 i = 0; i < pairs; i++) {
					targetRow[2 * i] = source[4 * i];
					targetRow[2 * i + 1] = source[4 * i + 1];
				}
			}
		}
		return;
	}
	const uint8* chroma = frame.picture.address + frame.lumaSize
		+ (size_t)top * frame.chromaStride
		+ (size_t)(frame.cropLeft & ~1u) * 2;
	for (uint32 row = 0; row < rows; row++) {
		memcpy(chromaTarget + (size_t)row * stride,
			chroma + (size_t)row * step * frame.chromaStride,
			(size_t)pairs * 4);
	}
}


/*!	One row pair of 4:2:0 as Y0 Cb Y1 Cr: \a pairs chroma samples. */
static void
pack_ycbcr422(const uint8* luma, const uint8* chroma, uint8* target,
	uint32 pairs)
{
	uint32 i = 0;
#if defined(__ARM_NEON)
	for (; i + 16 <= pairs; i += 16) {
		uint8x16x2_t y = vld2q_u8(luma + 2 * i);
		uint8x16x2_t c = vld2q_u8(chroma + 2 * i);
		uint8x16x4_t out;
		out.val[0] = y.val[0];
		out.val[1] = c.val[0];
		out.val[2] = y.val[1];
		out.val[3] = c.val[1];
		vst4q_u8(target + 4 * i, out);
	}
#endif
	for (; i < pairs; i++) {
		target[4 * i] = luma[2 * i];
		target[4 * i + 1] = chroma[2 * i];
		target[4 * i + 2] = luma[2 * i + 1];
		target[4 * i + 3] = chroma[2 * i + 1];
	}
}


static inline uint8
clamp_sample(int32 value)
{
	return value < 0 ? 0 : value > 255 ? 255 : (uint8)value;
}


/*!	One row of 4:2:0 as B_RGB32 (B, G, R, A in memory), studio range. The
	matrix is the luma scale and the chroma terms (Cr to R, Cb to G, Cr to
	G, Cb to B) in 1/64.
*/
static void
pack_rgb32(const uint8* luma, const uint8* chroma, uint8* target,
	uint32 width, const int16* matrix)
{
	uint32 x = 0;
#if defined(__ARM_NEON)
	int16x8_t sixteen = vdupq_n_s16(16);
	int16x8_t half = vdupq_n_s16(128);
	uint8x8_t opaque = vdup_n_u8(255);
	for (; x + 16 <= width; x += 16) {
		uint8x16_t y = vld1q_u8(luma + x);
		uint8x8x2_t c = vld2_u8(chroma + x);
		int16x8_t cb = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(c.val[0])),
			half);
		int16x8_t cr = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(c.val[1])),
			half);
		int16x8_t r = vmulq_n_s16(cr, matrix[1]);
		int16x8_t g = vaddq_s16(vmulq_n_s16(cb, matrix[2]),
			vmulq_n_s16(cr, matrix[3]));
		int16x8_t b = vmulq_n_s16(cb, matrix[4]);
		// each chroma sample for two luma samples
		int16x8x2_t rr = vzipq_s16(r, r);
		int16x8x2_t gg = vzipq_s16(g, g);
		int16x8x2_t bb = vzipq_s16(b, b);
		for (int h = 0; h < 2; h++) {
			uint8x8_t yHalf = h == 0 ? vget_low_u8(y) : vget_high_u8(y);
			int16x8_t yy = vmulq_n_s16(vsubq_s16(
				vreinterpretq_s16_u16(vmovl_u8(yHalf)), sixteen), matrix[0]);
			uint8x8x4_t pixels;
			pixels.val[0] = vqrshrun_n_s16(vqaddq_s16(yy, bb.val[h]), 6);
			pixels.val[1] = vqrshrun_n_s16(vqsubq_s16(yy, gg.val[h]), 6);
			pixels.val[2] = vqrshrun_n_s16(vqaddq_s16(yy, rr.val[h]), 6);
			pixels.val[3] = opaque;
			vst4_u8(target + 4 * (x + 8 * h), pixels);
		}
	}
#endif
	for (; x < width; x++) {
		int32 y = ((int32)luma[x] - 16) * matrix[0];
		int32 cb = (int32)chroma[x & ~1u] - 128;
		int32 cr = (int32)chroma[(x & ~1u) + 1] - 128;
		target[4 * x + 2] = clamp_sample((y + matrix[1] * cr + 32) >> 6);
		target[4 * x + 1] = clamp_sample((y - matrix[2] * cb - matrix[3] * cr
			+ 32) >> 6);
		target[4 * x] = clamp_sample((y + matrix[4] * cb + 32) >> 6);
		target[4 * x + 3] = 255;
	}
}


void
AvdDecoder::CopyPacked(const Picture& picture, uint8* target, uint32 stride,
	color_space space)
{
	if (picture.frame < 0 || (size_t)picture.frame >= fFrames.size())
		return;
	const AvdFrame& frame = *fFrames[picture.frame];

	// luma scale (255/219), then Cr to R, Cb to G, Cr to G, Cb to B with
	// studio range chroma (255/224), all in 1/64
	static const int16 kBt601[] = { 75, 102, 25, 52, 129 };
	static const int16 kBt709[] = { 75, 115, 14, 34, 135 };
	const int16* matrix = frame.height >= 720 ? kBt709 : kBt601;

	if (frame.bitDepth > 8)
		fScratch.resize(((size_t)frame.width + 64) * 2);
	uint8* lumaScratch = fScratch.data();
	uint8* chromaScratch = fScratch.data() + frame.width + 64;
	for (uint32 row = 0; row < frame.height; row++) {
		const uint8* lumaRow = _Row8(frame, 0, row, lumaScratch);
		const uint8* chromaRow = _Row8(frame, 1,
			frame.chromaFormat >= 2 ? row : row / 2, chromaScratch);
		uint8* targetRow = target + (size_t)row * stride;
		if (space == B_YCbCr422)
			pack_ycbcr422(lumaRow, chromaRow, targetRow, frame.width / 2);
		else
			pack_rgb32(lumaRow, chromaRow, targetRow, frame.width, matrix);
	}
}


//	#pragma mark - the decoded picture buffer


bool
AvdDecoder::_IsReference(int32 index) const
{
	if (fVp9 != NULL) {
		for (int i = 0; i < VP9_REF_SLOTS; i++) {
			if (fVp9Slots[i] == index)
				return true;
		}
		return false;
	}
	if (fHevc != NULL) {
		for (int i = 0; i < HEVC_MAX_DPB; i++) {
			if (fHevc->refs[i].used != 0 && fHevc->refs[i].frame == index)
				return true;
		}
		return false;
	}
	for (int i = 0; i < H264_MAX_REFS; i++) {
		if (fH264->refs[i].ref != 0 && fH264->refs[i].frame == index)
			return true;
	}
	return false;
}


bool
AvdDecoder::_IsFree(int32 index) const
{
	const AvdFrame& frame = *fFrames[index];
	return !frame.current && !frame.waiting && !frame.ready && !frame.held
		&& !_IsReference(index);
}


uint32
AvdDecoder::_CountWaiting() const
{
	uint32 count = 0;
	for (const AvdFrame* frame : fFrames) {
		if (frame->waiting)
			count++;
	}
	return count;
}


/*!	The pictures the stream's decoded picture buffer holds besides the
	current one: references and those waiting to be shown.
*/
uint32
AvdDecoder::_CountHeld() const
{
	uint32 count = 0;
	for (size_t i = 0; i < fFrames.size(); i++) {
		if ((int32)i != fCurrent
			&& (fFrames[i]->waiting || _IsReference((int32)i))) {
			count++;
		}
	}
	return count;
}


//!	The first picture in output order of those waiting goes out.
bool
AvdDecoder::_Bump()
{
	int32 first = -1;
	for (size_t i = 0; i < fFrames.size(); i++) {
		if (fFrames[i]->waiting
			&& (first < 0 || fFrames[i]->poc < fFrames[first]->poc)) {
			first = (int32)i;
		}
	}
	if (first < 0)
		return false;
	fFrames[first]->waiting = false;
	_Output(first, fFrames[first]->pts);
	return true;
}


void
AvdDecoder::_Output(int32 index, int64 pts)
{
	fFrames[index]->ready++;
	fOutput.push_back(OutputEntry{index, pts});
}


void
AvdDecoder::_BumpAll()
{
	while (_Bump()) {
	}
}


void
AvdDecoder::_DropWaiting()
{
	for (AvdFrame* frame : fFrames)
		frame->waiting = false;
}


/*!	A frame for the picture that starts, with memory for the stream's
	geometry; it becomes fCurrent.
*/
status_t
AvdDecoder::_NewFrame(uint32 width, uint32 height, uint32 cropLeft,
	uint32 cropTop, int64 pts)
{
	int32 index = -1;
	for (size_t i = 0; i < fFrames.size(); i++) {
		if (!_IsFree((int32)i))
			continue;
		const AvdFrame& frame = *fFrames[i];
		bool fits = frame.picture.IsValid()
			&& frame.picture.size >= fEngine.PictureSize()
			&& frame.reference.size >= fEngine.ReferenceSize()
			&& frame.motion.size >= fEngine.MotionSize();
		// one with fitting memory, else any
		if (fits) {
			index = (int32)i;
			break;
		}
		if (index < 0)
			index = (int32)i;
	}
	if (index < 0) {
		if (fFrames.size() >= kMaxFrames) {
			return _Fail(B_NO_MEMORY, "all %u pictures are in use",
				(unsigned)kMaxFrames);
		}
		AvdFrame* frame = new(std::nothrow) AvdFrame;
		if (frame == NULL)
			return B_NO_MEMORY;
		fFrames.push_back(frame);
		index = (int32)fFrames.size() - 1;
	}

	AvdFrame& frame = *fFrames[index];
	if (!frame.picture.IsValid() || frame.picture.size < fEngine.PictureSize()
		|| frame.reference.size < fEngine.ReferenceSize()
		|| frame.motion.size < fEngine.MotionSize()) {
		fEngine.FreeFrame(frame);
		status_t status = fEngine.AllocateFrame(frame);
		if (status != B_OK) {
			return _Fail(status, "no memory for a picture of %ux%u: %s",
				(unsigned)fEngine.CodedWidth(), (unsigned)fEngine.CodedHeight(),
				strerror(status));
		}
	}

	frame.poc = 0;
	frame.pts = pts;
	frame.order = fDecoded + fFailed;
	frame.current = true;
	frame.waiting = false;
	frame.ready = frame.held = 0;
	frame.corrupt = false;
	frame.intra = true;		// no motion vectors until it is decoded
	frame.latency = 0;
	memcpy(frame.referenceOffsets, fEngine.ReferenceOffsets(),
		sizeof(frame.referenceOffsets));
	frame.stride = fEngine.Stride();
	frame.bitDepth = fEngine.BitDepth();
	frame.chromaFormat = fEngine.ChromaFormat();
	frame.chromaStride = fEngine.ChromaStride();
	frame.lumaSize = fEngine.LumaSize();
	frame.cropLeft = cropLeft;
	frame.cropTop = cropTop;
	frame.width = width;
	frame.height = height;
	fCurrent = index;
	return B_OK;
}


void
AvdDecoder::_FinishPicture()
{
	if (fCurrent >= 0) {
		if (fCodec == HEVC)
			_FinishHevcPicture();
		else if (fCodec == H264)
			_FinishH264Picture();
	}
	fCurrent = -1;
	fSkipping = false;
}


void
AvdDecoder::_FinishH264Picture()
{
	AvdFrame& frame = *fFrames[fCurrent];
	const H264Slice& first = *fFirst;

	status_t status = fEngine.EndH264Picture(frame);
	if (status != B_OK) {
		fprintf(stderr, "apple_avd: picture %u (POC %d): %s\n",
			(unsigned)(fDecoded + fFailed), (int)frame.poc,
			fEngine.LastError());
		frame.corrupt = true;
		fFailed++;
	} else
		fDecoded++;

	// 8.2.5: its marking, and what that leaves of the others
	h264_finish_picture(fH264, &first, fCurrent);
	frame.current = false;

	// C.4.4: an IDR picture or one that resets the order counts first
	// sends out (or drops) all before it
	if (first.idr || fH264->curHadMmco5) {
		if (first.idr && first.noOutputOfPriorPics)
			_DropWaiting();
		else
			_BumpAll();
		if (fH264->curHadMmco5)
			frame.poc = 0;
	}

	// C.4.5.2 and C.4.5.3: no room in the picture buffer. A picture
	// nothing refers to that comes before all that wait goes out at once.
	bool reference = _IsReference(fCurrent);
	bool shown = false;
	while (_CountHeld() >= fDpbSize) {
		if (!reference) {
			bool isFirst = true;
			for (const AvdFrame* other : fFrames) {
				if (other->waiting && other->poc < frame.poc)
					isFirst = false;
			}
			if (isFirst) {
				if (!frame.corrupt)
					_Output(fCurrent, frame.pts);
				shown = true;
				break;
			}
		}
		if (!_Bump())
			break;
	}

	if (!shown) {
		frame.waiting = !frame.corrupt;
		while (_CountWaiting() > fReorder && _Bump()) {
		}
	}
}


//	#pragma mark - H.264


status_t
AvdDecoder::_Slice(const uint8* nal, size_t size, int64 pts)
{
	Rbsp rbsp;
	if (rbsp_from_nal(&rbsp, nal, size) != 0)
		return B_NO_MEMORY;
	BitReader reader;
	br_init(&reader, rbsp.data, rbsp.size);
	int result = h264_parse_slice(fH264, &reader, fSlice, fParseError);
	if (result != 0) {
		rbsp_free(&rbsp);
		if (result == -2) {
			return _Fail(B_NOT_SUPPORTED, "the decoder does not do this "
				"stream: %s", fParseError);
		}
		TRACE("a slice header that cannot be read: %s\n", fParseError);
		return B_OK;
	}
	const H264Slice& slice = *fSlice;
	const H264Pps& pps = fH264->pps[slice.ppsId];

	// where slice_data() starts in the NAL unit as it is: after the
	// header and, with CABAC, its alignment bits
	size_t bits = slice.headerBits;
	if (pps.entropyCodingMode)
		bits = (bits + 7) & ~(size_t)7;
	uint32 dataBit = (uint32)(rbsp_to_raw(&rbsp, bits / 8) * 8 + bits % 8);
	rbsp_free(&rbsp);

	// (the rest of a picture that was ended early is dropped)
	bool newPicture = h264_new_picture(fHavePrevious ? fPrevious : NULL,
		&slice) != 0;
	*fPrevious = slice;
	fHavePrevious = true;

	if (newPicture) {
		_FinishPicture();
		status_t status = _StartPicture(slice, pts);
		if (status != B_OK)
			return status;
	}
	if (fSkipping || fCurrent < 0)
		return B_OK;

	AvdFrame& current = *fFrames[fCurrent];
	int list0[32], list1[32];
	h264_ref_lists(fH264, &slice, list0, list1);

	// a reference that is not there (a gap, a broken stream, decoding
	// that started at a picture that is no IDR): another one stands in,
	// and the picture is not shown
	bool predicted = slice.sliceType == 0 || slice.sliceType == 1;
	if (predicted) {
		int standIn = -1;
		for (int i = 0; i < H264_MAX_REFS && standIn < 0; i++) {
			const H264Ref& ref = fH264->refs[i];
			if (ref.ref != 0 && ref.frame >= 0 && !ref.nonExisting)
				standIn = i;
		}
		for (int l = 0; l < 2; l++) {
			int* list = l == 0 ? list0 : list1;
			for (int i = 0; i < slice.numRefIdxActive[l] && i < 32; i++) {
				if (list[i] >= 0) {
					const H264Ref& ref = fH264->refs[list[i]];
					if (ref.frame >= 0 && !ref.nonExisting)
						continue;
					// a frame of a frame_num gap is in the list but never
					// predicted from in a conforming stream
					if (ref.nonExisting) {
						list[i] = standIn;
						continue;
					}
				}
				list[i] = standIn;
				current.corrupt = true;
			}
		}
		if (standIn < 0) {
			TRACE("picture %d: nothing to refer to\n", (int)fH264->curPoc);
			current.corrupt = true;
			return B_OK;
		}
	}

	status_t status = fEngine.AddH264Slice(*fH264, slice, dataBit,
		fFrames.data(), list0, list1, nal, size);
	if (status != B_OK) {
		fprintf(stderr, "apple_avd: picture %u, slice at MB %d: %s\n",
			(unsigned)(fDecoded + fFailed), slice.firstMb, strerror(status));
		current.corrupt = true;
	}
	return B_OK;
}


status_t
AvdDecoder::_StartPicture(const H264Slice& slice, int64 pts)
{
	const H264Pps& pps = fH264->pps[slice.ppsId];
	const H264Sps& sps = fH264->sps[pps.spsId];

	// decoding starts (again) at an IDR picture, or at an intra picture
	// that the ones after it may refer to
	if (fAwaitRandomAccess) {
		if (!slice.idr && slice.sliceType != 2) {
			fSkipping = true;
			return B_OK;
		}
		fAwaitRandomAccess = false;
	}

	// a picture nothing refers to that nobody wants to see: only its
	// order count is of interest
	if (slice.nalRefIdc == 0 && pts < fSkipBefore) {
		h264_start_picture(fH264, &slice);
		h264_finish_picture(fH264, &slice, -1);
		fSkipping = true;
		return B_OK;
	}

	if (!sps.frameMbsOnly) {
		return _Fail(B_NOT_SUPPORTED, "the decoder does not do this stream: "
			"interlaced pictures");
	}
	// (4:2:0 and 4:2:2, eight and ten bits: High 10 and High 4:2:2)
	if ((sps.chromaFormatIdc != 1 && sps.chromaFormatIdc != 2)
		|| (sps.bitDepthLuma != 8 && sps.bitDepthLuma != 10)
		|| sps.bitDepthChroma != sps.bitDepthLuma) {
		return _Fail(B_NOT_SUPPORTED, "the decoder does not do this stream "
			"yet: chroma format %d, %d/%d bits", sps.chromaFormatIdc,
			sps.bitDepthLuma, sps.bitDepthChroma);
	}
	uint32 width = sps.widthMbs * 16;
	uint32 height = sps.heightMapUnits * 16;
	if (width < 64 || height < 64 || width > 4096 || height > 4096) {
		return _Fail(B_NOT_SUPPORTED, "the decoder does 64x64 to 4096x4096, "
			"this is %ux%u", (unsigned)width, (unsigned)height);
	}
	status_t status = fEngine.ConfigureH264(sps);
	if (status != B_OK) {
		return _Fail(status, "no memory for the decoder: %s",
			strerror(status));
	}

	fDpbSize = sps.maxDecFrameBuffering;
	if (fDpbSize < (uint32)sps.maxNumRefFrames)
		fDpbSize = sps.maxNumRefFrames;
	if (fDpbSize < 1)
		fDpbSize = 1;
	if (fDpbSize > 16)
		fDpbSize = 16;
	fReorder = sps.numReorderFrames;
	if (fReorder > fDpbSize)
		fReorder = fDpbSize;

	h264_start_picture(fH264, &slice);

	status = _NewFrame(width - sps.cropLeft - sps.cropRight,
		height - sps.cropTop - sps.cropBottom, sps.cropLeft, sps.cropTop, pts);
	if (status != B_OK)
		return status;
	AvdFrame& frame = *fFrames[fCurrent];
	frame.poc = fH264->curPoc;
	*fFirst = slice;

	status = fEngine.BeginH264Picture(*fH264, slice, frame, fFrames.data());
	if (status != B_OK) {
		frame.corrupt = true;
		return B_OK;
	}
	return B_OK;
}


//	#pragma mark - HEVC


status_t
AvdDecoder::_PutHevc(const uint8* nal, size_t size, int64 pts)
{
	int type = (nal[0] >> 1) & 0x3f;
	int layer = ((nal[0] & 1) << 5) | (nal[1] >> 3);
	if (layer != 0)
		return B_OK;

	if (type <= 31) {
		// reserved ones of the slice types
		if (type > 21 || (type > 9 && type < 16))
			return B_OK;
		return _HevcSlice(nal, size, pts);
	}

	switch (type) {
		case 33:	// sequence parameter set
		case 34:	// picture parameter set
		{
			_FinishPicture();
			Rbsp rbsp;
			if (rbsp_from_nal(&rbsp, nal, size) != 0)
				return B_NO_MEMORY;
			BitReader reader;
			br_init(&reader, rbsp.data, rbsp.size);
			int result = type == 33
				? hevc_parse_sps(fHevc, &reader, fParseError)
				: hevc_parse_pps(fHevc, &reader, fParseError);
			rbsp_free(&rbsp);
			if (result != 0) {
				TRACE("a parameter set that cannot be used: %s\n",
					fParseError);
			}
			return B_OK;
		}

		case 36:	// end of sequence
		case 37:	// end of bitstream
			_FinishPicture();
			fHevc->firstPicture = 1;
			return B_OK;

		case 32:	// video parameter set
		case 35:	// access unit delimiter
		case 39:	// SEI before the picture
			_FinishPicture();
			return B_OK;
	}
	return B_OK;
}


status_t
AvdDecoder::_HevcSlice(const uint8* nal, size_t size, int64 pts)
{
	Rbsp rbsp;
	if (rbsp_from_nal(&rbsp, nal, size) != 0)
		return B_NO_MEMORY;
	BitReader reader;
	br_init(&reader, rbsp.data, rbsp.size);
	int result = hevc_parse_slice(fHevc, &reader, &rbsp, fHevcSlice,
		fParseError);
	rbsp_free(&rbsp);
	if (result == -2) {
		return _Fail(B_NOT_SUPPORTED, "the decoder does not do this stream: "
			"%s", fParseError);
	}
	if (result != 0) {
		TRACE("a slice header that cannot be read: %s\n", fParseError);
		return B_OK;
	}
	const HevcSlice& slice = *fHevcSlice;

	if (slice.firstSliceSegmentInPic) {
		_FinishPicture();
		status_t status = _StartHevcPicture(slice, pts);
		if (status != B_OK)
			return status;
	}
	if (fSkipping || fCurrent < 0)
		return B_OK;
	AvdFrame& current = *fFrames[fCurrent];
	if (slice.ppsId != fHevcFirst->ppsId) {
		current.corrupt = true;
		return B_OK;
	}

	int list0[16], list1[16];
	if (hevc_ref_lists(fHevc, &slice, list0, list1, fParseError) != 0) {
		TRACE("picture %d: %s\n", (int)fHevc->curPoc, fParseError);
		current.corrupt = true;
		return B_OK;
	}

	status_t status = fEngine.AddHevcSlice(slice, list0, list1, nal, size);
	if (status != B_OK) {
		fprintf(stderr, "apple_avd: picture %u, slice at CTB %d: %s\n",
			(unsigned)(fDecoded + fFailed), slice.segmentAddress,
			strerror(status));
		current.corrupt = true;
	}
	return B_OK;
}


status_t
AvdDecoder::_StartHevcPicture(const HevcSlice& slice, int64 pts)
{
	const HevcPps& pps = fHevc->pps[slice.ppsId];
	const HevcSps& sps = fHevc->sps[pps.spsId];
	int type = slice.nalType;
	bool randomAccess = hevc_is_irap(type);

	if (fAwaitRandomAccess && !randomAccess) {
		fSkipping = true;
		return B_OK;
	}
	// the pictures that lead up to the random access point decoding
	// started at cannot be decoded
	if ((type == 8 || type == 9) && fNoRaslOutput) {
		fSkipping = true;
		return B_OK;
	}
	// a picture nobody wants to see and nothing refers to: one of the
	// highest sub-layer that says so in its type
	if (pts < fSkipBefore && hevc_is_sub_layer_non_reference(type)
		&& slice.temporalId >= sps.maxSubLayersMinus1) {
		fSkipping = true;
		return B_OK;
	}
	fAwaitRandomAccess = false;

	// (hevc_parse_slice() refused the chroma formats and bit depths not
	// in highProfiles)
	if (sps.width < 64 || sps.height < 64 || sps.width > 4096
		|| sps.height > 4096) {
		return _Fail(B_NOT_SUPPORTED, "the decoder does 64x64 to 4096x4096, "
			"this is %dx%d", sps.width, sps.height);
	}

	// C.5.2.2: at a random access point that shows nothing of what came
	// before, all that waits goes out first (or is dropped)
	bool noRaslOutput = randomAccess && (hevc_is_idr(type) || type <= 18
		|| fHevc->firstPicture);
	if (noRaslOutput) {
		// a CRA picture there drops them whatever its flag says
		if (slice.noOutputOfPriorPics || type == 21)
			_DropWaiting();
		else
			_BumpAll();
	}

	if (hevc_start_picture(fHevc, &slice, fParseError) != 0)
		return _Fail(B_BAD_DATA, "%s", fParseError);
	if (randomAccess)
		fNoRaslOutput = fHevc->noRaslOutput != 0;

	status_t status = fEngine.ConfigureHevc(sps);
	if (status != B_OK) {
		return _Fail(status, "no memory for the decoder: %s",
			strerror(status));
	}

	if (!noRaslOutput) {
		uint32 reorder = sps.maxNumReorder;
		uint32 buffering = sps.maxDecPicBuffering;
		while (true) {
			uint32 waiting = _CountWaiting();
			if (waiting == 0
				|| (waiting <= reorder && _CountHeld() < buffering)) {
				break;
			}
			_Bump();
		}
	}

	status = _NewFrame(sps.width - sps.cropLeft - sps.cropRight,
		sps.height - sps.cropTop - sps.cropBottom, sps.cropLeft, sps.cropTop,
		pts);
	if (status != B_OK)
		return status;
	AvdFrame& frame = *fFrames[fCurrent];
	frame.poc = fHevc->curPoc;
	frame.corrupt = fHevc->missingReference != 0;
	*fHevcFirst = slice;

	status = fEngine.BeginHevcPicture();
	if (status != B_OK)
		frame.corrupt = true;
	return B_OK;
}


void
AvdDecoder::_FinishHevcPicture()
{
	AvdFrame& frame = *fFrames[fCurrent];
	const HevcSlice& first = *fHevcFirst;
	const HevcSps& sps = fHevc->sps[fHevc->pps[first.ppsId].spsId];

	status_t status = fEngine.EndHevcPicture(*fHevc, frame, fFrames.data());
	if (status != B_OK) {
		fprintf(stderr, "apple_avd: picture %u (POC %d): %s\n",
			(unsigned)(fDecoded + fFailed), (int)frame.poc,
			fEngine.LastError());
		frame.corrupt = true;
		fFailed++;
	} else
		fDecoded++;

	frame.current = false;
	if (hevc_finish_picture(fHevc, &first, fCurrent) < 0)
		fprintf(stderr, "apple_avd: more references than HEVC allows\n");

	// a picture that did not decode is not shown, but stays to be
	// referred to: the ones after it are less wrong with it than without
	frame.waiting = first.picOutputFlag && !frame.corrupt;
	frame.latency = 0;
	if (frame.waiting) {
		for (size_t i = 0; i < fFrames.size(); i++) {
			if ((int32)i != fCurrent && fFrames[i]->waiting)
				fFrames[i]->latency++;
		}
	}

	// C.5.2.3
	uint32 reorder = sps.maxNumReorder;
	uint32 maxLatency = sps.maxLatencyIncreasePlus1 != 0
		? reorder + sps.maxLatencyIncreasePlus1 - 1 : 0;
	while (true) {
		uint32 waiting = 0;
		bool late = false;
		for (const AvdFrame* other : fFrames) {
			if (!other->waiting)
				continue;
			waiting++;
			if (maxLatency != 0 && other->latency >= maxLatency)
				late = true;
		}
		if (waiting == 0 || (waiting <= reorder && !late))
			break;
		_Bump();
	}
}


//	#pragma mark - VP9


status_t
AvdDecoder::PutVp9(const uint8* chunk, size_t size, int64 pts)
{
	if (!fDevice.IsOpen() || fVp9 == NULL)
		return B_NO_INIT;
	size_t offsets[VP9_MAX_FRAMES], sizes[VP9_MAX_FRAMES];
	int count = vp9_split_superframe(chunk, size, offsets, sizes);
	size_t queued = fOutput.size();
	status_t status = B_OK;
	for (int i = 0; i < count && status == B_OK; i++)
		status = _Vp9Frame(chunk + offsets[i], sizes[i], pts);

	// As libvpx, a chunk shows one picture, the last it decoded to be shown
	// (a spatial SVC superframe has one of every layer).
	while (fOutput.size() > queued + 1) {
		fFrames[fOutput[queued].frame]->ready--;
		fOutput.erase(fOutput.begin() + queued);
	}
	return status;
}


status_t
AvdDecoder::_Vp9Frame(const uint8* data, size_t size, int64 pts)
{
	Vp9Frame& frame = *fVp9Frame;
	int result = vp9_parse_frame(fVp9, data, size, &frame, fParseError);
	if (result == -2) {
		return _Fail(B_NOT_SUPPORTED, "the decoder does not do this stream: "
			"%s", fParseError);
	}
	if (result != 0) {
		// as libvpx: nothing until a key frame (or an intra-only one) sets
		// the references up again
		if (!fAwaitRandomAccess)
			TRACE("VP9 frame %" B_PRIu32 ": %s\n", fDecoded, fParseError);
		fAwaitRandomAccess = true;
		return B_OK;
	}

	if (frame.showExistingFrame) {
		int32 index = fVp9Slots[frame.frameToShow];
		if (!fAwaitRandomAccess && index >= 0 && !fFrames[index]->corrupt)
			_Output(index, pts);
		return B_OK;
	}

	bool intra = frame.frameType == VP9_KEY_FRAME || frame.intraOnly;
	if (fAwaitRandomAccess && !intra)
		return B_OK;
	fAwaitRandomAccess = false;

	if (frame.width < 64 || frame.height < 64 || frame.width > 4096
		|| frame.height > 4096) {
		return _Fail(B_NOT_SUPPORTED, "the decoder does 64x64 to 4096x4096, "
			"this is %dx%d", frame.width, frame.height);
	}
	// 4:2:0, 4:2:2 or 4:4:4 (vp9_parse_frame() refused the bit depths and
	// the chroma formats not in highProfiles)
	uint32 chromaFormat = frame.subsamplingY ? 1 : frame.subsamplingX ? 2 : 3;

	AvdFrame* references[3] = { NULL, NULL, NULL };
	if (!intra) {
		for (int i = 0; i < 3; i++) {
			int32 index = fVp9Slots[frame.refSlot[i]];
			if (index < 0 || !fFrames[index]->reference.IsValid()) {
				fAwaitRandomAccess = true;
				return B_OK;
			}
			references[i] = fFrames[index];
			// (the pipe scales references by up to two times smaller and
			// sixteen times larger, as VP9 allows)
		}
	}

	status_t status = fEngine.ConfigureVp9(frame.width, frame.height,
		frame.bitDepth, chromaFormat);
	if (status != B_OK) {
		return _Fail(status, "no memory for the decoder: %s",
			strerror(status));
	}
	status = _NewFrame(frame.width, frame.height, 0, 0, pts);
	if (status != B_OK)
		return status;
	AvdFrame& current = *fFrames[fCurrent];
	current.poc = (int32)fDecoded;

	AvdFrame* previous = fVp9Previous >= 0 && fVp9Previous != fCurrent
		? fFrames[fVp9Previous] : NULL;
	status = fEngine.DecodeVp9Frame(frame, current, references, previous,
		data, size, fVp9Counts);
	bool decoded = status == B_OK;
	if (!decoded) {
		TRACE("VP9 frame %" B_PRIu32 ": %s\n", fDecoded, fEngine.LastError());
		current.corrupt = true;
		fFailed++;
		// what follows refers to it: a stream the decoder does not get
		// right goes elsewhere rather than to more errors and timeouts
		if (status == B_TIMED_OUT || ++fVp9FailedInARow >= 3) {
			current.current = false;
			fCurrent = -1;
			return _Fail(B_IO_ERROR, "the decoder fails on this stream: %s",
				fEngine.LastError());
		}
	} else {
		fVp9FailedInARow = 0;
		fDecoded++;
	}
	vp9_finish_frame(fVp9, &frame, decoded ? fVp9Counts : NULL);

	for (int i = 0; i < VP9_REF_SLOTS; i++) {
		if ((frame.refreshFrameFlags & (1 << i)) != 0)
			fVp9Slots[i] = fCurrent;
	}
	current.current = false;
	if (frame.showFrame && !current.corrupt)
		_Output(fCurrent, pts);
	fVp9Previous = fCurrent;
	fCurrent = -1;
	return B_OK;
}
