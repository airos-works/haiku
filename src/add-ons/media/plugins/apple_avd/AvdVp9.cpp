/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * VP9 on the M1's video decoder: the buffers of a stream and a frame as the
 * VP9 pipe's instruction words, the probabilities it decodes with and the
 * symbol counts it gives back for the backward adaptation.
 *
 * The order of the header's words and what they are is Eileen Yoon's
 * MIT-licensed "avid" (github.com/eiln/avd: avid/vp9/halv3.py, a trace of
 * macOS on this SoC, t8103) and the field layout of the MIT-licensed
 * avd-inst.h of the Asahi Linux driver. Where the comments say "the Asahi
 * Linux driver", the fact (not the code) is from its GPL-2.0 avd-vp9.c:
 * the fields of the header's flags, segment, quantiser and loop filter
 * words, the buffers between the frames and their sizes, the layout of
 * the probabilities and of the symbol counts in memory, the reference
 * words, the tile words. The parsing, the forward updates and the
 * backward adaptation are sunxi_cedar's vp9_parse.c (air/OS, after
 * libvpx); the key frame tables are libvpx's (BSD licence).
 */


#include "AvdEngine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define OP_EXEC					0x2b000000
#define  EXEC_START				0x00000100	// revision 3 (M1)
#define  EXEC_END				0x00000400
#define  EXEC_VP9				0x00fff000	// revision 3: VP9's mask
#define OP_HEADER				0x2db00000
#define  HEADER_CONSTANT		0x000002e0
#define  HEADER_INTRA			0x00002000
#define  HEADER_FLAG			0x00001000	// linear output ("decompress")
#define OP_CODED_DATA			0x2d800000
#define OP_TILE_START			0x2a000000	// then a word with its end

#define CODEC_VP9				0x02000000
#define FEATURE_VP9				0x00020000
#define REFERENCE_CONSTANT		0x01000000

// the header's flag word (the Asahi Linux driver's fields)
#define FLAGS_SELECT_LAST(v)	((uint32)(v) << 0)
#define FLAGS_BIAS_LAST			(1u << 3)
#define FLAGS_SELECT_GOLDEN(v)	((uint32)(v) << 4)
#define FLAGS_BIAS_GOLDEN		(1u << 7)
#define FLAGS_SELECT_ALTREF(v)	((uint32)(v) << 8)
#define FLAGS_BIAS_ALTREF		(1u << 11)
#define FLAGS_REFERENCE_MODE(v)	((uint32)(v) << 12)
#define FLAGS_PARALLEL			(1u << 14)
#define FLAGS_REFRESH_CONTEXT	(1u << 15)
#define FLAGS_FILTER(v)			((uint32)(v) << 16)
#define FLAGS_HIGH_PRECISION_MV	(1u << 19)
#define FLAGS_ERROR_RESILIENT	(1u << 20)
#define FLAGS_PREVIOUS_MVS		(1u << 21)
#define FLAGS_SEGMENT_ABSOLUTE	(1u << 22)
#define FLAGS_SEGMENT_TEMPORAL	(1u << 23)
#define FLAGS_SEGMENT_MAP		(1u << 24)
#define FLAGS_SEGMENTATION		(1u << 25)
#define FLAGS_SEGMENT_RESET		(1u << 26)

// the buffers kept between the frames
enum {
	VP9_PROBABILITIES = 0,
	VP9_COUNTS,
	VP9_ABOVE_INFO,
	VP9_SEGMENTS,
	VP9_COLOCATED,		// the last frame's motion vectors ("color")
	VP9_IP_ABOVE,
	VP9_LF_ABOVE,
	VP9_LF_LEFT,
	VP9_LF_LEFT_INFO,
	VP9_AZ_LEFT,
	VP9_BUFFER_COUNT
};

/*	Experiments (avd_decode only, AVD_VP9_VARIANT in the environment, a sum
	of these); 0 is the default. */
enum {
	// the last frame's motion vectors in the frames' own buffers, read
	// from the last frame's and written into the current one's, instead
	// of one buffer for both (the Asahi Linux driver)
	VARIANT_COLOCATED_PAIR		= 1,
	// the same, the other way round
	VARIANT_COLOCATED_SWAPPED	= 2,
	// the Asahi Linux driver's condition for the segment map reset
	// instead of libvpx's (vp9_parse's)
	VARIANT_SEGMENT_RESET		= 4,
	// the references' sizes as the current frame's (avid)
	VARIANT_REFERENCE_SIZE		= 8,
	// the reference scale word as the Asahi Linux driver has it (the
	// horizontal scale in the top half; fails vp90-2-05-resize and
	// vp90-2-18-resize, whose pictures change their aspect)
	VARIANT_SCALE_ASAHI			= 16,
	// Profiles 1 and 3 (AVD_VP9_HIGH=1 lets 4:2:2 through; none decoded
	// on the M1: the first picture times out with all of these): the
	// header's chroma format field (bits 24-26) the frame's; bits 19-23
	// the profile (the Asahi Linux driver, with format 1); the line
	// buffers twice the size
	VARIANT_CHROMA_FORMAT		= 32,
	VARIANT_CHROMA_PROFILE		= 128,
	VARIANT_LINES_TWICE			= 64,
};


// libvpx's vp9_kf_partition_probs and vp9_kf_uv_mode_prob (vp9_entropymode.c,
// BSD licence): what intra frames decode with
static const uint8 kKeyPartition[16][3] = {
	{ 158, 97, 94 }, { 93, 24, 99 }, { 85, 119, 44 }, { 62, 59, 67 },
	{ 149, 53, 53 }, { 94, 20, 48 }, { 83, 53, 24 }, { 52, 18, 18 },
	{ 150, 40, 39 }, { 78, 12, 26 }, { 67, 33, 11 }, { 24, 7, 5 },
	{ 174, 35, 49 }, { 68, 11, 27 }, { 57, 15, 9 }, { 12, 3, 3 },
};
static const uint8 kKeyUvMode[10][9] = {
	{ 144, 11, 54, 157, 195, 130, 46, 58, 108 },
	{ 118, 15, 123, 148, 131, 101, 44, 93, 131 },
	{ 113, 12, 23, 188, 226, 142, 26, 32, 125 },
	{ 120, 11, 50, 123, 163, 135, 64, 77, 103 },
	{ 113, 9, 36, 155, 111, 157, 32, 44, 161 },
	{ 116, 9, 55, 176, 76, 96, 37, 61, 149 },
	{ 115, 9, 28, 141, 161, 167, 21, 25, 193 },
	{ 120, 12, 32, 145, 195, 142, 32, 38, 86 },
	{ 116, 12, 64, 120, 140, 125, 49, 115, 121 },
	{ 102, 19, 66, 162, 182, 122, 35, 59, 128 },
};

// the size of the probabilities and the counts in the pipe's memory
static const size_t kProbabilitiesSize = 1905;
static const size_t kCountsWords = 3063;


static inline size_t
round_up(size_t value, size_t to)
{
	return (value + to - 1) / to * to;
}


static inline uint32
divide_up(uint32 value, uint32 by)
{
	return (value + by - 1) / by;
}


status_t
AvdEngine::ConfigureVp9(uint32 width, uint32 height, uint32 bitDepth,
	uint32 chromaFormat)
{
	// The pipe writes whole 64x64 blocks: the output and the reference
	// pictures are made for a picture of them.
	uint32 outputWidth = (uint32)round_up(width, 64);
	uint32 outputHeight = (uint32)round_up(height, 64);
	if (fConfigured && fVp9 && fWidth == outputWidth
		&& fHeight == outputHeight && fBitDepth == bitDepth
		&& fChromaFormat == chromaFormat) {
		fVp9Width = width;
		fVp9Height = height;
		return B_OK;
	}
	if (width < 64 || height < 64 || width > 4096 || height > 4096)
		return B_NOT_SUPPORTED;
#if defined(AVD_TEST_HOOKS) || !defined(__HAIKU__)
	const char* variant = getenv("AVD_VP9_VARIANT");
	fVp9Variant = variant != NULL ? strtoul(variant, NULL, 0) : 0;
#endif

	// What lasts from frame to frame (the last frame's motion vectors,
	// the segment map) is lost when the size changes, as in libvpx: a
	// frame of another size uses neither. The line buffers are kept when
	// they are large enough (streams that change their size often).
	bool keep = fVp9 && fVp9Buffers.IsValid()
		&& outputWidth <= fVp9BuffersWidth
		&& outputHeight <= fVp9BuffersHeight;
	AvdBuffer buffers = fVp9Buffers;
	fVp9Buffers = AvdBuffer();
	if (!keep) {
		fDevice.Free(buffers);
		buffers = AvdBuffer();
	}
	Unconfigure();
	fVp9Buffers = buffers;
	fVp9HaveLast = false;
	_ConfigureOutput(outputWidth, outputHeight, chromaFormat, bitDepth);
	fVp9Width = width;
	fVp9Height = height;

	// the last frame's motion vectors, also kept with each frame
	// (VARIANT_COLOCATED_PAIR): the Asahi Linux driver's size
	fMotionSize = round_up((size_t)divide_up(outputWidth, 16)
		* divide_up(outputHeight, 64) * 144, 0x4000);

	if (!keep) {
		// the Asahi Linux driver's sizes, for ten bits and 16 tile columns
		uint32 w = outputWidth;
		uint32 h = outputHeight;
		const uint32 depth = 10;
		const uint32 tileColumns = 16;
		size_t sizes[VP9_BUFFER_COUNT] = {
			kProbabilitiesSize,
			kCountsWords * 4,
			(size_t)divide_up(w, 64) * 288 + (tileColumns - 1) * 128,
			(size_t)divide_up(w, 8) * 24,
			fMotionSize,
			(size_t)divide_up(w, 16) * 4 * depth + (tileColumns - 1) * 128,
			(size_t)divide_up(w, 8) * 16 * depth,
			(size_t)divide_up(h, 8) * 16 * depth,
			(size_t)divide_up(h, 64) * 16,
			(size_t)depth * 36 * divide_up(h, 8)
				+ (size_t)depth * 18 * divide_up(h, 16),
		};
		if ((fVp9Variant & VARIANT_LINES_TWICE) != 0) {
			for (int i = 2; i < VP9_BUFFER_COUNT; i++)
				sizes[i] *= 2;
		}
		size_t total = 0;
		for (int i = 0; i < VP9_BUFFER_COUNT; i++) {
			fVp9Offsets[i] = (uint32)total;
			total += round_up(sizes[i] > 0x4000 ? sizes[i] : 0x4000, 0x4000);
		}
		status_t status = fDevice.Allocate(fVp9Buffers, total);
		if (status != B_OK)
			return status;
		fVp9BuffersWidth = outputWidth;
		fVp9BuffersHeight = outputHeight;
	}
	memset(fVp9Buffers.address, 0, fVp9Buffers.size);
	fDevice.SyncForDevice(fVp9Buffers, 0, fVp9Buffers.size);

	// the frame's data
	size_t slices = 1024 * 1024;
	if (!fSlices.IsValid() || fSlices.size < slices) {
		fDevice.Free(fSlices);
		status_t status = fDevice.Allocate(fSlices, slices);
		if (status != B_OK)
			return status;
	}
	fVp9 = true;
	fConfigured = true;
	return B_OK;
}


/*!	The probabilities the frame decodes with, in the order the pipe reads
	them (the Asahi Linux driver's layout): intra frames take the key frame
	partition and chroma mode probabilities.
*/
void
AvdEngine::_Vp9Probabilities(const Vp9Frame& frame, uint8* target)
{
	const Vp9Probs& probs = frame.probs;
	bool intra = frame.frameType == VP9_KEY_FRAME || frame.intraOnly;
	uint8* out = target;
#define PUT(array) \
	memcpy(out, &(array), sizeof(array)); \
	out += sizeof(array)

	PUT(frame.seg.treeProbs);
	PUT(frame.seg.predProbs);
	PUT(probs.tx8);
	PUT(probs.tx16);
	PUT(probs.tx32);
	for (int t = 0; t < 4; t++) {
		for (int i = 0; i < 2; i++) {
			for (int j = 0; j < 2; j++) {
				for (int k = 0; k < 6; k++) {
					for (int l = 0; l < (k == 0 ? 3 : 6); l++) {
						memcpy(out, probs.coef[t][i][j][k][l], 3);
						out += 3;
					}
				}
			}
		}
	}
	PUT(probs.skip);
	PUT(probs.interMode);
	PUT(probs.interp);
	PUT(probs.intraInter);
	PUT(probs.compInter);
	PUT(probs.singleRef);
	PUT(probs.compRef);
	PUT(probs.yMode);
	if (intra) {
		PUT(kKeyUvMode);
	} else {
		PUT(probs.uvMode);
	}
	if (intra) {
		PUT(kKeyPartition);
	} else {
		PUT(probs.partition);
	}
	PUT(probs.mvJoints);
	for (int c = 0; c < 2; c++) {
		const Vp9MvComponentProbs& mv = probs.mv[c];
		*out++ = mv.sign;
		PUT(mv.classes);
		*out++ = mv.class0[0];
		PUT(mv.bits);
	}
	for (int c = 0; c < 2; c++) {
		PUT(probs.mv[c].class0Fp);
		PUT(probs.mv[c].fp);
	}
	for (int c = 0; c < 2; c++) {
		*out++ = probs.mv[c].class0Hp;
		*out++ = probs.mv[c].hp;
	}
#undef PUT
}


/*!	The symbol counts the pipe wrote, as libvpx's FRAME_COUNTS (the Asahi
	Linux driver's layout of them; the coefficients' counts as libvpx's:
	the three token counts and the "end of block" model count, then
	apart the "end of block" branch counts).
*/
void
AvdEngine::_Vp9Counts(const uint32* source, Vp9Counts& counts)
{
	memset(&counts, 0, sizeof(counts));
	const uint32* in = source + 1;
#define GET(array) \
	memcpy(&(array), in, sizeof(array)); \
	in += sizeof(array) / 4

	GET(counts.tx8);
	GET(counts.tx16);
	GET(counts.tx32);
	const uint32* eob = in;
	const uint32* coef = in + 528;
	for (int t = 0; t < 4; t++) {
		for (int i = 0; i < 2; i++) {
			for (int j = 0; j < 2; j++) {
				for (int k = 0; k < 6; k++) {
					for (int l = 0; l < (k == 0 ? 3 : 6); l++) {
						counts.eobBranch[t][i][j][k][l] = *eob++;
						memcpy(counts.coef[t][i][j][k][l], coef, 16);
						coef += 4;
					}
				}
			}
		}
	}
	in += 528 + 2112;
	GET(counts.skip);
	GET(counts.interMode);
	GET(counts.interp);
	GET(counts.intraInter);
	GET(counts.compInter);
	GET(counts.singleRef);
	GET(counts.compRef);
	GET(counts.yMode);
	GET(counts.uvMode);
	GET(counts.partition);
	GET(counts.mvJoints);
	for (int c = 0; c < 2; c++) {
		Vp9MvComponentCounts& mv = counts.mv[c];
		GET(mv.sign);
		GET(mv.classes);
		GET(mv.class0);
		GET(mv.bits);
	}
	for (int c = 0; c < 2; c++) {
		GET(counts.mv[c].class0Fp);
		GET(counts.mv[c].fp);
	}
	for (int c = 0; c < 2; c++) {
		GET(counts.mv[c].class0Hp);
		GET(counts.mv[c].hp);
	}
#undef GET
}


status_t
AvdEngine::DecodeVp9Frame(const Vp9Frame& frame, AvdFrame& current,
	AvdFrame* const references[3], AvdFrame* previous, const uint8* data,
	size_t size, Vp9Counts* counts)
{
	if (!fConfigured || !fVp9)
		return B_NO_INIT;
	bool intra = frame.frameType == VP9_KEY_FRAME || frame.intraOnly;
	size_t offset = frame.uncompressedHeaderSize + frame.compressedHeaderSize;
	if (offset > size)
		return B_BAD_DATA;

	// the frame as it is
	status_t status = _GrowSliceBuffer(size + 64);
	if (status != B_OK)
		return status;
	memcpy(fSlices.address, data, size);
	memset(fSlices.address + size, 0, 64);
	fSliceUsed = size;

	// the probabilities, and the counts' room
	uint8* buffers = fVp9Buffers.address;
	memset(buffers + fVp9Offsets[VP9_PROBABILITIES], 0, kProbabilitiesSize);
	_Vp9Probabilities(frame, buffers + fVp9Offsets[VP9_PROBABILITIES]);
	memset(buffers + fVp9Offsets[VP9_COUNTS], 0, kCountsWords * 4);
	fDevice.SyncForDevice(fVp9Buffers, fVp9Offsets[VP9_PROBABILITIES],
		round_up(kProbabilitiesSize, 64));
	fDevice.SyncForDevice(fVp9Buffers, fVp9Offsets[VP9_COUNTS],
		kCountsWords * 4);

	uint32 w = frame.width;
	uint32 h = frame.height;
	uint32 size16 = ((h - 1) & 0xffff) << 16 | ((w - 1) & 0xffff);
	uint32 device = fVp9Buffers.device;

	fWords.clear();
	_Push(OP_EXEC | EXEC_VP9 | EXEC_START | (0 << 4));
	_Push(OP_HEADER | HEADER_FLAG | (intra ? HEADER_INTRA : 0)
		| HEADER_CONSTANT);
	_Push(CODEC_VP9);
	_Push(size16);
	_Push(0);
	_Push(size16);
	// chroma format, bit depths, the largest coding block (64), the
	// largest transform and whether blocks choose theirs
	uint32 chroma = (fVp9Variant & VARIANT_CHROMA_FORMAT) != 0
		? (fChromaFormat & 7) << 24 : 1u << 24;
	chroma |= (fVp9Variant & VARIANT_CHROMA_PROFILE) != 0
		? (uint32)(frame.profile & 31) << 19
		: (uint32)((frame.bitDepth - 8) & 31) << 19;
	_Push(chroma
		| (uint32)((frame.bitDepth - 8) & 15) << 15 | 3u << 11
		| (uint32)(frame.txMode < 3 ? frame.txMode : 3) << 7
		| (frame.txMode == VP9_TX_MODE_SELECT ? 1u : 0));

	// the references (the same frame named twice: the first name of it)
	uint32 flags = FLAGS_SELECT_LAST(1);
	if (!intra) {
		AvdFrame* last = references[0];
		AvdFrame* golden = references[1];
		AvdFrame* altref = references[2];
		flags |= FLAGS_SELECT_GOLDEN(golden == last ? 1 : 2)
			| FLAGS_SELECT_ALTREF(altref != golden ? 3
				: altref != last ? 2 : 1);
		if (frame.signBias[VP9_LAST])
			flags |= FLAGS_BIAS_LAST;
		if (frame.signBias[VP9_GOLDEN])
			flags |= FLAGS_BIAS_GOLDEN;
		if (frame.signBias[VP9_ALTREF])
			flags |= FLAGS_BIAS_ALTREF;
		flags |= FLAGS_REFERENCE_MODE(frame.referenceMode);
	}
	if (frame.frameParallel)
		flags |= FLAGS_PARALLEL;
	if (frame.refreshFrameContext)
		flags |= FLAGS_REFRESH_CONTEXT;
	flags |= FLAGS_FILTER(frame.interpFilter);
	if (frame.allowHighPrecisionMv)
		flags |= FLAGS_HIGH_PRECISION_MV;
	if (frame.errorResilient)
		flags |= FLAGS_ERROR_RESILIENT;
	if (frame.usePrevFrameMvs)
		flags |= FLAGS_PREVIOUS_MVS;
	const Vp9Segmentation& seg = frame.seg;
	if (seg.enabled) {
		flags |= FLAGS_SEGMENTATION;
		if (seg.absDelta)
			flags |= FLAGS_SEGMENT_ABSOLUTE;
		if (seg.updateData && seg.temporalUpdate)
			flags |= FLAGS_SEGMENT_TEMPORAL;
		if (seg.updateMap)
			flags |= FLAGS_SEGMENT_MAP;
		bool reset = frame.resetSegmentMap != 0;
		if ((fVp9Variant & VARIANT_SEGMENT_RESET) != 0) {
			reset = frame.frameType == VP9_KEY_FRAME
				|| (fVp9HaveLast && !fVp9LastSegmentation
					&& fVp9LastIntra);
		}
		if (reset)
			flags |= FLAGS_SEGMENT_RESET;
	}
	_Push(flags);

	// the segments' features
	for (int i = 0; i < VP9_MAX_SEGMENTS; i++) {
		uint32 features = 0;
		uint8 enabled = seg.enabled ? seg.featureEnabled[i] : 0;
		if ((enabled & (1 << VP9_SEG_ALT_Q)) != 0) {
			features |= 1u << 21
				| (uint32)(seg.featureData[i][VP9_SEG_ALT_Q] & 0x1ff) << 12;
		}
		if ((enabled & (1 << VP9_SEG_ALT_LF)) != 0) {
			features |= 1u << 11
				| (uint32)(seg.featureData[i][VP9_SEG_ALT_LF] & 0x7f) << 4;
		}
		if ((enabled & (1 << VP9_SEG_REF_FRAME)) != 0) {
			features |= 1u << 3
				| (uint32)(seg.featureData[i][VP9_SEG_REF_FRAME] & 3) << 1;
		}
		if ((enabled & (1 << VP9_SEG_SKIP)) != 0)
			features |= 1;
		_Push(features);
	}

	_Push(FEATURE_VP9);
	_Push(0);
	_Push(0);
	_Push((device + fVp9Offsets[VP9_COUNTS]) >> 8);
	_Push((device + fVp9Offsets[VP9_PROBABILITIES]) >> 8);
	_Push((device + fVp9Offsets[VP9_ABOVE_INFO]) >> 8);
	_Push((device + fVp9Offsets[VP9_SEGMENTS]) >> 8);
	_Push((device + fVp9Offsets[VP9_SEGMENTS]) >> 8);
	// the last frame's motion vectors: read, written
	uint32 colocated = (device + fVp9Offsets[VP9_COLOCATED]) >> 8;
	uint32 colocatedRead = colocated;
	uint32 colocatedWrite = colocated;
	if ((fVp9Variant & (VARIANT_COLOCATED_PAIR | VARIANT_COLOCATED_SWAPPED))
			!= 0) {
		colocatedWrite = current.motion.device >> 8;
		colocatedRead = previous != NULL && previous->motion.IsValid()
			? previous->motion.device >> 8 : colocatedWrite;
		if ((fVp9Variant & VARIANT_COLOCATED_SWAPPED) != 0) {
			uint32 swap = colocatedRead;
			colocatedRead = colocatedWrite;
			colocatedWrite = swap;
		}
	}
	_Push(colocatedRead);
	_Push(colocatedWrite);

	// the quantiser, the loop filter
	_Push((uint32)(frame.baseQIdx & 0xff) << 15
		| (uint32)(frame.deltaQYDc & 31) << 10
		| (uint32)(frame.deltaQUvDc & 31) << 5
		| (uint32)(frame.deltaQUvAc & 31));
	uint32 deltas = (uint32)(frame.sharpness & 15) << 28;
	uint32 level = (uint32)(frame.filterLevel & 0x3ffff) << 14;
	if (frame.modeRefDeltaEnabled) {
		deltas |= (uint32)(frame.refDeltas[0] & 0x7f) << 21
			| (uint32)(frame.refDeltas[1] & 0x7f) << 14
			| (uint32)(frame.refDeltas[2] & 0x7f) << 7
			| (uint32)(frame.refDeltas[3] & 0x7f);
		level |= (uint32)(frame.modeDeltas[0] & 0x7f) << 7
			| (uint32)(frame.modeDeltas[1] & 0x7f);
	}
	_Push(deltas);
	_Push(level);
	_Push(0);
	_Push(0);
	_Push(0);

	// the line buffers
	_Push((device + fVp9Offsets[VP9_IP_ABOVE]) >> 8);
	_Push((device + fVp9Offsets[VP9_LF_ABOVE]) >> 8);
	_Push(0);
	_Push((device + fVp9Offsets[VP9_LF_LEFT]) >> 8);
	_Push((device + fVp9Offsets[VP9_LF_LEFT_INFO]) >> 8);
	_Push((device + fVp9Offsets[VP9_AZ_LEFT]) >> 8);
	_Push(0);

	// the frame: the pipe's copy, then the output
	for (int i = 0; i < 4; i++)
		_Push((current.reference.device + current.referenceOffsets[i]) >> 7);
	_Push(0);
	_Push(current.picture.device >> 8);
	_Push(current.stride >> 4);
	_Push((uint32)((current.picture.device + current.lumaSize) >> 8));
	_Push(current.stride >> 4);
	_Push(0);
	_Push(size16);

	if (!intra) {
		_Push(0);
		_Push(0);
		_Push(0);
		for (int r = 0; r < 3; r++) {
			const AvdFrame& reference = *references[r];
			uint32 rw = reference.width;
			uint32 rh = reference.height;
			if ((fVp9Variant & VARIANT_REFERENCE_SIZE) != 0) {
				rw = w;
				rh = h;
			}
			_Push(REFERENCE_CONSTANT);
			_Push(((rh - 1) & 0xffff) << 16 | ((rw - 1) & 0xffff));
			// the scale in 1/16384 (libvpx's fixed point), vertical in the
			// top half as the sizes have it (found on the Mac: the Asahi
			// Linux driver's order fails references of another aspect)
			uint32 xScale = (rw << 14) / w;
			uint32 yScale = (rh << 14) / h;
			if ((fVp9Variant & VARIANT_SCALE_ASAHI) != 0)
				_Push((xScale & 0xffff) << 16 | (yScale & 0xffff));
			else
				_Push((yScale & 0xffff) << 16 | (xScale & 0xffff));
			for (int i = 0; i < 4; i++) {
				_Push((reference.reference.device
					+ reference.referenceOffsets[i]) >> 7);
			}
		}
	}

	// the tiles, row by row, in superblocks of 64x64
	uint32 columns = 1u << frame.log2TileCols;
	uint32 rows = 1u << frame.log2TileRows;
	uint32 superColumns = divide_up(w, 64);
	uint32 superRows = divide_up(h, 64);
	size_t left = size - offset;
	uint32 tiles = 0;
	for (uint32 row = 0; row < rows; row++) {
		for (uint32 column = 0; column < columns; column++) {
			bool last = row == rows - 1 && column == columns - 1;
			size_t tileSize;
			if (last)
				tileSize = left;
			else {
				if (left < 4) {
					snprintf(fError, sizeof(fError), "the tile sizes are "
						"past the frame");
					fWords.clear();
					return B_BAD_DATA;
				}
				const uint8* p = data + offset;
				tileSize = (size_t)p[0] << 24 | (size_t)p[1] << 16
					| (size_t)p[2] << 8 | p[3];
				offset += 4;
				left -= 4;
				if (tileSize > left) {
					snprintf(fError, sizeof(fError), "a tile is longer than "
						"the frame");
					fWords.clear();
					return B_BAD_DATA;
				}
			}
			uint32 startX = column * superColumns / columns;
			uint32 endX = (column + 1) * superColumns / columns;
			uint32 startY = row * superRows / rows;
			uint32 endY = (row + 1) * superRows / rows;
			if (endX > startX && endY > startY) {
				_Push(OP_CODED_DATA);
				_Push((uint32)(fSlices.device + offset));
				_Push((uint32)tileSize);
				_Push(OP_TILE_START | (startY & 0xfff) << 12
					| (startX & 0xfff));
				_Push((column & 15) << 24 | ((endY - 1) & 0xfff) << 12
					| ((endX - 1) & 0xfff));
				_Push(OP_EXEC | EXEC_VP9);
				tiles++;
			}
			offset += tileSize;
			left -= tileSize;
		}
	}
	if (tiles == 0) {
		snprintf(fError, sizeof(fError), "a frame without tiles");
		fWords.clear();
		return B_BAD_DATA;
	}
	// the last tile's exec word ends the frame
	fWords.back() |= EXEC_END;

#ifdef AVD_TEST_HOOKS
	if (fTestHook != NULL)
		fTestHook(*this, current, fWords, fTestCookie);
#endif
	fDevice.SyncForDevice(fSlices, 0, round_up(size + 64, 64));
	status = fDevice.Decode(APPLE_AVD_PIPE_VP9, fWords.data(),
		(uint32)fWords.size(), fLastStatus, tiles);
	fWords.clear();
	current.intra = intra;
	fVp9HaveLast = true;
	fVp9LastSegmentation = seg.enabled != 0;
	fVp9LastIntra = intra;
	if (status != B_OK) {
		snprintf(fError, sizeof(fError), "%s (status %#" B_PRIx32 ")",
			strerror(status), fLastStatus);
		return status;
	}
	// the "error" bit of the VP9 VP
	if ((fLastStatus & 0x10000) != 0) {
		snprintf(fError, sizeof(fError), "the pipe reports an error (status %#"
			B_PRIx32 ")", fLastStatus);
		return B_IO_ERROR;
	}
	fDevice.SyncForCpu(current.picture, 0, current.picture.size);
	if (counts != NULL) {
		fDevice.SyncForCpu(fVp9Buffers, fVp9Offsets[VP9_COUNTS],
			kCountsWords * 4);
		_Vp9Counts((const uint32*)(buffers + fVp9Offsets[VP9_COUNTS]),
			*counts);
	}
	return B_OK;
}
