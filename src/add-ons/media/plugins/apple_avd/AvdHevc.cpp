/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * HEVC on the M1's video decoder: the buffers of a stream and a picture as
 * the HEVC pipe's instruction words.
 *
 * The words, their order, the buffer layout and the slice segment loop
 * (windows, tiles) are those of Eileen Yoon's MIT-licensed "avid"
 * (github.com/eiln/avd: avid/h265/halv3.py, avid/h265/decoder.py,
 * avid/decoder.py; Copyright 2023 Eileen Yoon), written anew in C++, and
 * the field layout of the MIT-licensed avd-inst.h of the Asahi Linux
 * driver. Where the comments say "the Asahi Linux driver", the fact (not
 * the code) is from its GPL-2.0 avd-hevc.c: what it sends where avid's
 * model is known to fail the conformance streams (weights, scaling lists,
 * the PCM and block size fields, the deblocking flag, the co-located
 * picture, the line buffer sizes, how often the post-processing pipe is
 * started).
 */


#include "AvdEngine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


// the instruction words' operation codes (as in AvdEngine.cpp)
#define OP_EXEC					0x2b000000
#define  EXEC_START				0x00000100	// revision 3 (M1)
#define  EXEC_END				0x00000400
#define OP_HEADER				0x2db00000
#define  HEADER_CONSTANT		0x000002e0
#define  HEADER_INTRA			0x00002000
#define  HEADER_FLAG			0x00001000
#define OP_CODED_DATA			0x2d800000
#define OP_CABAC_WINDOW			0x2c000000	// where the slice's entropy
											// decoding starts (y << 12 | x)
#define OP_QP					0x2d900000
#define OP_DEBLOCK				0x2da00000
#define OP_REF					0x2dc00000
#define OP_WEIGHTS_HEADER		0x2dd00000
#define OP_WEIGHT				0x2de00000
#define OP_OFFSET				0x2df00000
#define OP_CTB_WINDOW			0x2a000000	// start, then a word with the
											// end and the tile's place
#define OP_SLICE_TYPE			0x2d000000

#define DMA_CONFIG_A			0x04020002
#define DMA_CONFIG_B			0x00020002
#define DMA_CONFIG_C			0x00070007

// the slice type word (OP_SLICE_TYPE)
#define SLICE_COLLOCATED_L1		(1u << 4)
#define SLICE_CABAC_INIT		(1u << 5)
#define SLICE_MVD_L1			(1u << 6)
#define SLICE_TEMPORAL_MVP		(1u << 15)
#define SLICE_P					(1u << 16)
#define SLICE_I					(1u << 17)
#define SLICE_COLLOCATED_VALID	(1u << 18)	// its motion vectors follow

// the line buffers, by the Asahi Linux driver's names for them
enum {
	LINE_IP_ABOVE = 0,
	LINE_MV_ABOVE_INFO,
	LINE_LF_ABOVE,
	LINE_LF_ABOVE_INFO,
	LINE_LF_LEFT,
	LINE_LF_LEFT_INFO,
	LINE_AZ_ABOVE,
	LINE_SW_LEFT,
	LINE_COUNT
};

/*	Experiments (avd_decode only, AVD_HEVC_VARIANT in the environment, a
	sum of these): where avid and the Asahi Linux driver disagree and the
	conformance streams have to tell. 0 is the default. */
enum {
	// the deblocking word's bit 16 as avid has it (strong intra
	// smoothing) instead of the Asahi Linux driver's condition
	VARIANT_DEBLOCK_AVID		= 1,
	// the header's TMVP bit as avid has it (the first slice's flag, not
	// for IDR and CRA) instead of the SPS' flag (not for IDR)
	VARIANT_TMVP_AVID			= 2,
	// start the post-processing pipe for every independent slice and
	// entry point (avid, m1n1) instead of once a tile (the Asahi Linux
	// driver)
	VARIANT_SUBMIT_AVID			= 4,
	// the block size and PCM words as avid has them (no smallest coding
	// and transform block sizes, the PCM bit depths the other way round)
	// instead of the Asahi Linux driver's fields
	VARIANT_BLOCKS_AVID			= 8,
};


static inline size_t
round_up(size_t value, size_t to)
{
	return (value + to - 1) / to * to;
}


static inline uint32
max_u32(uint32 a, uint32 b)
{
	return a > b ? a : b;
}


static inline uint32
pack_column4(const uint8* list, int column)
{
	return (uint32)list[column] << 24 | (uint32)list[4 + column] << 16
		| (uint32)list[8 + column] << 8 | list[12 + column];
}


//!	Rows 4 * half to 4 * half + 3 of a column of an 8x8 matrix.
static inline uint32
pack_column8(const uint8* list, int half, int column)
{
	const uint8* top = list + half * 32 + column;
	return (uint32)top[0] << 24 | (uint32)top[8] << 16 | (uint32)top[16] << 8
		| top[24];
}


status_t
AvdEngine::ConfigureHevc(const HevcSps& sps)
{
	// (pictures are a multiple of the smallest coding block, 8 or more)
	uint32 width = (uint32)round_up(sps.width, 2);
	uint32 height = (uint32)round_up(sps.height, 2);
	if (fConfigured && fHevc && width == fWidth && height == fHeight
		&& (uint32)sps.chromaFormatIdc == fChromaFormat
		&& (uint32)sps.bitDepthLuma == fBitDepth) {
		return B_OK;
	}
	Unconfigure();
#if defined(AVD_TEST_HOOKS) || !defined(__HAIKU__)
	// (avd_decode, and its host build)
	const char* variant = getenv("AVD_HEVC_VARIANT");
	fHevcVariant = variant != NULL ? strtoul(variant, NULL, 0) : 0;
#endif
	if (width < 64 || height < 64 || width > 4096 || height > 4096)
		return B_NOT_SUPPORTED;
	_ConfigureOutput(width, height, sps.chromaFormatIdc, sps.bitDepthLuma);

	// the motion vectors of a picture ("SPS tile"): avid's size or the
	// Asahi Linux driver's (256 bytes a 64x64 block), whichever is larger
	size_t blocks = ((size_t)width * height + 0x20000) / 0x40000;
	size_t motion = ((blocks > 1 ? blocks : 1) + 1) * 0x4000;
	size_t motion2 = (size_t)((width + 63) / 64) * ((height + 63) / 64) * 256;
	fMotionSize = round_up(motion > motion2 ? motion : motion2, 0x4000);

	// The line buffers ("PPS tiles"): avid's (32 KiB each, the last 160
	// KiB) or the Asahi Linux driver's sizes, whichever is larger. The
	// latter's are for the widest tile and ten bits; they are taken for a
	// tile of the whole picture, 20 tile columns, ten bits, any CTB size.
	uint32 columns = (uint32)round_up(width, 64);	// luma samples
	uint32 rows = (uint32)round_up(height, 64);
	// (twelve bits: as many more; 4:4:4: everything twice, for its chroma,
	// without knowing which of them hold chroma)
	const uint32 depth = sps.bitDepthLuma > 10 ? 12 : 10;
	const uint32 chromaFactor = sps.chromaFormatIdc == 3 ? 2 : 1;
	const uint32 tileColumns = HEVC_MAX_TILE_COLUMNS;
	uint32 sizes[LINE_COUNT] = {
		columns / 4 * depth,
		columns / 16 * 20,
		(width + 15) / 16 * depth * 16 + (tileColumns - 1) * 256,
		(width + 7 + 15) / 16 * 36 + tileColumns * 128,
		rows / 4 * 36 + 144,
		rows / 4 * 9,
		max_u32((width + 63) / 64 * 144 + (tileColumns - 1) * 128,
			(width + 7 + 15) / 16 * 4 * depth),
		max_u32(rows / 4 * 216, 0x28000),
	};
	size_t lines = 0;
	for (int i = 0; i < LINE_COUNT; i++) {
		fHevcLineOffsets[i] = (uint32)lines;
		lines += round_up(max_u32(sizes[i] * chromaFactor, 0x8000), 0x4000);
	}
	status_t status = fDevice.Allocate(fHevcLines, lines);
	if (status != B_OK)
		return status;

	// the coded slices: avid's first size, grown when a picture needs more
	size_t slices = (((round_up(width, 32) - 1) * (round_up(height, 32) - 1)
		/ 0x8000) + 2);
	if (slices > 0xff)
		slices = 0xff;
	slices *= 0x4000;
	if (slices < 1024 * 1024)
		slices = 1024 * 1024;
	status = fDevice.Allocate(fSlices, slices);
	if (status != B_OK) {
		fDevice.Free(fHevcLines);
		return status;
	}
	fHevc = true;
	fConfigured = true;
	return B_OK;
}


status_t
AvdEngine::BeginHevcPicture()
{
	if (!fConfigured || !fHevc)
		return B_NO_INIT;
	fWords.clear();
	fSliceUsed = 0;
	fHevcSegmentCount = 0;
	return B_OK;
}


status_t
AvdEngine::AddHevcSlice(const HevcSlice& slice, const int list0[16],
	const int list1[16], const uint8* nal, size_t size)
{
	if (!fConfigured || !fHevc)
		return B_NO_INIT;
	if (slice.dataOffsetRaw <= 0 || (size_t)slice.dataOffsetRaw >= size)
		return B_BAD_DATA;
	if (fHevcSegmentCount >= 1024)
		return B_BAD_DATA;

	// the NAL unit as macOS has it: three zeros and 0x2e before it
	size_t offset = round_up(fSliceUsed, 64);
	status_t status = _GrowSliceBuffer(offset + 4 + size + 64);
	if (status != B_OK)
		return status;
	uint8* target = fSlices.address + offset;
	target[0] = target[1] = target[2] = 0;
	target[3] = 0x2e;
	memcpy(target + 4, nal, size);
	memset(target + 4 + size, 0, 64);
	fSliceUsed = offset + 4 + size;

	if (fHevcSegments.size() <= fHevcSegmentCount)
		fHevcSegments.resize(fHevcSegmentCount + 1);
	AvdHevcSegment& segment = fHevcSegments[fHevcSegmentCount++];
	segment.slice = slice;
	memcpy(segment.list0, list0, sizeof(segment.list0));
	memcpy(segment.list1, list1, sizeof(segment.list1));
	segment.offset = (uint32)offset;
	segment.size = (uint32)(4 + size);
	segment.dataOffset = 4 + (uint32)slice.dataOffsetRaw;
	return B_OK;
}


/*!	The scaling lists, all of them (the Asahi Linux driver): the size word,
	the DC values of the 16x16 and 32x32 lists, then the lists column by
	column (four rows of a column to a word, the first in the top byte);
	an 8x8 matrix as its top four rows, then its bottom four.
*/
void
AvdEngine::_HevcScaling(const HevcScaling& scaling)
{
	_Push(0x127ffff);
	for (int i = 0; i < 6; i += 3) {
		_Push((uint32)scaling.dc16x16[i] << 16
			| (uint32)scaling.dc16x16[i + 1] << 8 | scaling.dc16x16[i + 2]);
	}
	for (int i = 0; i < 2; i++)
		_Push((uint32)scaling.dc32x32[i] << 16);
	for (int i = 0; i < 6; i++) {
		for (int j = 0; j < 4; j++)
			_Push(pack_column4(scaling.list4x4[i], j));
	}
	for (int size = 0; size < 3; size++) {
		int count = size == 2 ? 2 : 6;
		for (int i = 0; i < count; i++) {
			const uint8* list = size == 0 ? scaling.list8x8[i]
				: size == 1 ? scaling.list16x16[i] : scaling.list32x32[i];
			for (int half = 0; half < 2; half++) {
				for (int k = 0; k < 8; k++)
					_Push(pack_column8(list, half, k));
			}
		}
	}
}


void
AvdEngine::_HevcHeader(const HevcState& state, const AvdHevcSegment& first,
	bool intra, AvdFrame& current, AvdFrame* const* frames)
{
	const HevcSlice& slice = first.slice;
	const HevcPps& pps = state.pps[slice.ppsId];
	const HevcSps& sps = state.sps[pps.spsId];
	uint32 w = fWidth;
	uint32 h = fHeight;

	_Push(OP_EXEC | EXEC_START | (0 << 4));
	_Push(OP_HEADER | HEADER_FLAG | (intra ? HEADER_INTRA : 0)
		| HEADER_CONSTANT);
	_Push(0);	// the codec: HEVC
	_Push(((h - 1) & 0xffff) << 16 | ((w - 1) & 0xffff));
	_Push(0);
	_Push(((h - 1) >> 3) << 16 | ((w - 1) >> 3));

	// the block sizes (avd-inst.h): the coding blocks' and transform
	// blocks' log2 sizes, smallest and largest
	int maxTbLog2 = sps.log2MinTbSize + sps.log2DiffMaxMinTbSize;
	bool avidBlocks = (fHevcVariant & VARIANT_BLOCKS_AVID) != 0;
	uint32 blocks = (uint32)(sps.chromaFormatIdc & 7) << 24
		| (uint32)(sps.maxTransformHierarchyDepthInter & 7) << 4
		| (uint32)(sps.maxTransformHierarchyDepthIntra & 7) << 1
		| (sps.amp ? 1u : 0);
	if (avidBlocks) {
		blocks |= (uint32)(sps.log2DiffMaxMinCbSize & 3) << 11
			| (uint32)(sps.log2DiffMaxMinTbSize & 3) << 7;
	} else {
		blocks |= (uint32)((sps.bitDepthChroma - 8) & 31) << 19
			| (uint32)((sps.bitDepthLuma - 8) & 15) << 15
			| (uint32)((sps.log2MinCbSize - 3) & 3) << 13
			| (uint32)((sps.ctbLog2 - 3) & 3) << 11
			| (uint32)((sps.log2MinTbSize - 2) & 3) << 9
			| (uint32)((maxTbLog2 - 2) & 3) << 7;
	}
	_Push(blocks);

	// PCM (the Asahi Linux driver's fields)
	uint32 pcm = 0;
	if (sps.pcm && avidBlocks) {
		pcm = 1u << 12 | (uint32)((sps.pcmBitDepthLuma - 1) & 15) << 4
			| (uint32)((sps.pcmBitDepthChroma - 1) & 15) << 8
			| (uint32)(sps.log2DiffMaxMinPcmCbSize & 3);
	} else if (sps.pcm) {
		pcm = 1u << 12 | (uint32)((sps.pcmBitDepthLuma - 1) & 15) << 8
			| (uint32)((sps.pcmBitDepthChroma - 1) & 15) << 4
			| (uint32)((sps.log2MinPcmCbSize - 3) & 3) << 2
			| (uint32)((sps.log2MinPcmCbSize + sps.log2DiffMaxMinPcmCbSize
				- 3) & 3);
	}
	_Push(pcm);
	_Push(1u << 3 | (sps.strongIntraSmoothing ? 1u << 9 : 0));

	bool idr = hevc_is_idr(slice.nalType);
	bool temporalMvp;
	if ((fHevcVariant & VARIANT_TMVP_AVID) != 0)
		temporalMvp = !idr && slice.nalType != 21 && slice.temporalMvp;
	else
		temporalMvp = !idr && sps.temporalMvp;
	_Push((uint32)(sps.ctbLog2 - 3) << 3
		| (uint32)(pps.log2ParallelMergeLevelMinus2 & 7) << 9
		| (pps.entropyCodingSync ? 1u << 12 : 0)
		| (pps.tilesEnabled ? 1u << 13 : 0)
		| (pps.transquantBypass ? 1u << 14 : 0)
		| (uint32)((sps.ctbLog2 - pps.diffCuQpDeltaDepth - 3) & 3) << 15
		| (pps.cuQpDeltaEnabled ? 1u << 17 : 0)
		| (pps.transformSkip ? 1u << 18 : 0)
		| (pps.constrainedIntraPred ? 1u << 19 : 0)
		| (pps.signDataHiding ? 1u << 20 : 0)
		| (temporalMvp ? 1u << 21 : 0));
	_Push((uint32)(pps.cbQpOffset & 31) << 5 | (uint32)(pps.crQpOffset & 31));
	for (int i = 0; i < 6; i++)
		_Push(0);
	_Push(0x300000);
	_Push(DMA_CONFIG_A);
	_Push(DMA_CONFIG_B);
	_Push(0);

	uint32 lines = fHevcLines.device;
	_Push(DMA_CONFIG_A);
	_Push(DMA_CONFIG_A);
	_Push(0);
	_Push((lines + fHevcLineOffsets[LINE_IP_ABOVE]) >> 8);
	_Push((lines + fHevcLineOffsets[LINE_LF_ABOVE]) >> 8);
	_Push((lines + fHevcLineOffsets[LINE_LF_ABOVE_INFO]) >> 8);
	if (pps.tilesEnabled) {
		_Push((lines + fHevcLineOffsets[LINE_LF_LEFT]) >> 8);
		_Push((lines + fHevcLineOffsets[LINE_LF_LEFT_INFO]) >> 8);
	} else {
		_Push(0);
		_Push(0);
	}
	_Push((lines + fHevcLineOffsets[LINE_AZ_ABOVE]) >> 8);
	_Push(pps.tilesEnabled ? (lines + fHevcLineOffsets[LINE_SW_LEFT]) >> 8 : 0);
	_Push(DMA_CONFIG_C);
	for (int i = 0; i < 4; i++)
		_Push((current.reference.device + fReferenceOffsets[i]) >> 7);
	_Push(0);
	_Push(current.picture.device >> 8);
	_Push(fStride >> 4);
	_Push((uint32)((current.picture.device + fLumaSize) >> 8));
	_Push(fChromaStride >> 4);
	_Push(0);
	_Push(((h - 1) & 0xffff) << 16 | ((w - 1) & 0xffff));

	if (!intra) {
		_Push(DMA_CONFIG_A);
		_Push((lines + fHevcLineOffsets[LINE_MV_ABOVE_INFO]) >> 8);
		_Push(current.motion.device >> 8);
		for (int i = 0; i < 4; i++)
			_Push(DMA_CONFIG_C);
		for (int32 n = 0; n < fDpbCount; n++) {
			const HevcRef& ref = state.refs[fDpb[n]];
			const AvdFrame& frame = *frames[ref.frame];
			// (long-term: the Asahi Linux driver)
			_Push((uint32)(fDpbCount - 1) << 28 | 0x1000000
				| (ref.used == 2 ? 1u << 17 : 0)
				| ((uint32)(state.curPoc - ref.poc) & 0x1ffff));
			for (int i = 0; i < 4; i++)
				_Push((frame.reference.device + fReferenceOffsets[i]) >> 7);
		}
	}

	if (sps.scalingListEnabled)
		_HevcScaling(*hevc_scaling(&state, &slice));
	else
		_Push(0);
}


/*!	Explicit weights: only those that are not the defaults go (as the
	Asahi Linux driver found for HEVC and air/OS for H.264: the decoder
	takes every entry it gets as explicit).
*/
void
AvdEngine::_HevcWeights(const HevcState& state, const HevcSlice& slice)
{
	const HevcPps& pps = state.pps[slice.ppsId];
	bool explicitWeights = (slice.sliceType == 1 && pps.weightedPred)
		|| (slice.sliceType == 0 && pps.weightedBipred);
	if (!explicitWeights) {
		_Push(OP_WEIGHTS_HEADER);
		return;
	}
	_Push(OP_WEIGHTS_HEADER | 0x40 | (uint32)(slice.lumaLog2Denom & 7) << 3
		| (uint32)(slice.chromaLog2Denom & 7));
	int32 lumaDefault = 1 << slice.lumaLog2Denom;
	int32 chromaDefault = 1 << slice.chromaLog2Denom;
	for (int l = 0; l < (slice.sliceType == 0 ? 2 : 1); l++) {
		for (int i = 0; i < slice.numRefIdxActive[l] && i < 16; i++) {
			uint32 base = OP_WEIGHT | (uint32)l << 13 | (uint32)i << 9;
			if (slice.deltaLumaWeight[l][i] != 0
				|| slice.lumaOffset[l][i] != 0) {
				_Push(base | 1u << 14 | (uint32)((lumaDefault
					+ slice.deltaLumaWeight[l][i]) & 0x1ff));
				_Push(OP_OFFSET | (uint32)(slice.lumaOffset[l][i] & 0xffff));
			}
			bool chroma = false;
			for (int c = 0; c < 2; c++) {
				if (slice.deltaChromaWeight[l][i][c] != 0
					|| slice.chromaOffset[l][i][c] != 0) {
					chroma = true;
				}
			}
			if (!chroma)
				continue;
			for (int c = 0; c < 2; c++) {
				_Push(base | (uint32)(2 + c) << 14 | (uint32)((chromaDefault
					+ slice.deltaChromaWeight[l][i][c]) & 0x1ff));
				_Push(OP_OFFSET
					| (uint32)(slice.chromaOffset[l][i][c] & 0xffff));
			}
		}
	}
}


void
AvdEngine::_HevcQuantDeblock(const HevcState& state,
	const AvdHevcSegment& segment)
{
	const HevcSlice& slice = segment.slice;
	const HevcPps& pps = state.pps[slice.ppsId];
	const HevcSps& sps = state.sps[pps.spsId];

	uint32 qp = (uint32)(26 + pps.initQpMinus26 + slice.sliceQpDelta);
	_Push(OP_QP | (qp << 10 & 0x1fc00)
		| (uint32)((pps.cbQpOffset + slice.cbQpOffset) & 31) << 5
		| (uint32)((pps.crQpOffset + slice.crQpOffset) & 31));

	// bit 16: avid has strong intra smoothing there; the Asahi Linux
	// driver the filter, when anything says how it goes
	bool filter;
	if ((fHevcVariant & VARIANT_DEBLOCK_AVID) != 0)
		filter = sps.strongIntraSmoothing;
	else {
		filter = !slice.deblockingDisabled && (sps.strongIntraSmoothing
			|| slice.saoLuma || pps.deblockingOverrideEnabled
			|| pps.deblockingControlPresent);
	}
	_Push(OP_DEBLOCK
		| (slice.saoChroma ? 1u << 6 : 0)
		| (slice.saoLuma ? 1u << 7 : 0)
		| (uint32)(slice.tcOffsetDiv2 & 15) << 8
		| (uint32)(slice.betaOffsetDiv2 & 15) << 12
		| (filter ? 1u << 16 : 0)
		| (slice.loopFilterAcrossSlices ? 1u << 17 : 0)
		| (!pps.tilesEnabled || pps.loopFilterAcrossTiles ? 1u << 18 : 0)
		| (sps.pcm && !sps.pcmLoopFilterDisabled ? 1u << 19 : 0));

	if (slice.sliceType == 2)
		return;
	for (int l = 0; l < (slice.sliceType == 0 ? 2 : 1); l++) {
		const int* list = l == 0 ? segment.list0 : segment.list1;
		for (int i = 0; i < slice.numRefIdxActive[l] && i < 16; i++) {
			int32 position = 0;
			for (int32 n = 0; n < fDpbCount; n++) {
				if (fDpb[n] == list[i]) {
					position = n;
					break;
				}
			}
			_Push(OP_REF | (uint32)l << 8 | (uint32)i << 4
				| (uint32)position);
		}
	}
	_HevcWeights(state, slice);
}


void
AvdEngine::_HevcMotion(const HevcState& state, const AvdHevcSegment& segment,
	bool dependent, AvdFrame* const* frames)
{
	const HevcSlice& slice = segment.slice;
	int type = slice.sliceType;		// 0 B, 1 P, 2 I
	uint32 word = type == 2 ? SLICE_I : type == 1 ? SLICE_P : 0;
	uint32 motion = 0;
	if (type != 2) {
		word |= (uint32)(5 - slice.fiveMinusMaxNumMergeCand) << 1;
		if (slice.temporalMvp && !slice.collocatedFromL0)
			word |= SLICE_COLLOCATED_L1;
		if (slice.cabacInit)
			word |= SLICE_CABAC_INIT;
		if (type == 0) {
			if (!slice.mvdL1Zero)
				word |= SLICE_MVD_L1;
			word |= (uint32)((slice.numRefIdxActive[1] - 1) & 15) << 7;
		}
		word |= (uint32)((slice.numRefIdxActive[0] - 1) & 31) << 11;
		if (slice.temporalMvp || dependent)
			word |= SLICE_TEMPORAL_MVP;

		// The co-located picture's motion vectors, from the first slice
		// segment (all slices of a picture have the same one), if it has
		// any: a picture decoded as intra keeps none (avid: not after an
		// intra random access picture; the Asahi Linux driver: not after
		// an intra picture, at collocated_ref_idx).
		if (!dependent && slice.temporalMvp && slice.firstSliceSegmentInPic) {
			const int* list = type == 1 || slice.collocatedFromL0
				? segment.list0 : segment.list1;
			int index = slice.collocatedRefIdx;
			int ref = index >= 0 && index < 16 ? list[index] : -1;
			if (ref >= 0 && state.refs[ref].frame >= 0) {
				const AvdFrame& frame = *frames[state.refs[ref].frame];
				if (!frame.intra && frame.motion.IsValid())
					motion = frame.motion.device;
			}
			if (motion != 0)
				word |= SLICE_COLLOCATED_VALID;
		}
	}
	_Push(OP_SLICE_TYPE | word);
	if (motion != 0)
		_Push(motion >> 8);
}


/*!	The tile (its index in raster order) of a CTB address. */
static int32
tile_of(uint32 address, uint32 widthCtbs, const uint32* columnBoundary,
	int32 columns, const uint32* rowBoundary, int32 rows)
{
	uint32 x = address % widthCtbs;
	uint32 y = address / widthCtbs;
	int32 column = 0, row = 0;
	for (int32 i = 0; i < columns; i++) {
		if (x >= columnBoundary[i])
			column = i;
	}
	for (int32 i = 0; i < rows; i++) {
		if (y >= rowBoundary[i])
			row = i;
	}
	return row * columns + column;
}


/*!	One slice segment: its coded data in one piece, or with tiles one
	piece for each entry point, each with its windows (where the entropy
	decoding, the CTBs and the motion vectors start and end) and, at the
	start of the segment, the slice's quantisation, deblocking,
	references and type.

	The words are avid's (set_slice()); when a piece starts a new tile is
	the Asahi Linux driver's: at the first segment of the picture, at an
	entry point and where a segment is in another tile than the one
	before. Only then does it get a CTB window and count as a tile (the
	post-processing pipe is started once a tile); avid took every slice
	for a tile, which hangs the pipe when a tile has several slices
	(DSLICE_C_HHI, SAODBLK_B_MainConcept). The tile flags (bits 28 to 31
	of the CTB window's end) are avid's, not understood, only copied.
*/
void
AvdEngine::_HevcSegment(const HevcState& state, const AvdHevcSegment& segment,
	bool firstOfPicture, bool last, AvdFrame* const* frames)
{
	const HevcSlice& slice = segment.slice;
	const HevcPps& pps = state.pps[slice.ppsId];
	const HevcSps& sps = state.sps[pps.spsId];
	bool dependent = slice.dependentSliceSegment != 0;
	int32 columns = pps.tilesEnabled ? pps.numTileColumns : 1;
	int32 rows = pps.tilesEnabled ? pps.numTileRows : 1;
	int32 tile = pps.tilesEnabled ? tile_of((uint32)slice.segmentAddress,
		sps.widthCtbs, fColumnBoundary, columns, fRowBoundary, rows) : 0;
	uint32 sliceStart = ((uint32)slice.segmentAddress / sps.widthCtbs) << 12
		| ((uint32)slice.segmentAddress % sps.widthCtbs);

	int entries = pps.tilesEnabled ? slice.numEntryPoints : 0;
	uint32 dataSize = segment.size - segment.dataOffset;
	uint32 used = 0;
	for (int n = 0; n <= entries; n++) {
		uint32 size = dataSize;
		if (entries > 0) {
			size = n < entries ? slice.entryPointMinus1[n] + 1
				: dataSize - used;
			if (used + size > dataSize)
				size = used < dataSize ? dataSize - used : 0;
		}

		bool newSlice = n == 0;
		bool newTile = n > 0 || firstOfPicture || tile != fLastTile;
		// (a dependent segment goes on with its slice)
		uint32 kind = (newTile ? 1 : 0) | (newSlice && !dependent ? 2 : 0);
		_Push(OP_CODED_DATA | kind << 13);
		_Push(fSlices.device + segment.offset + segment.dataOffset + used);
		_Push(size);
		used += size;

		int32 position = fTilePosition < columns * rows ? fTilePosition
			: columns * rows - 1;
		int32 tileRow = position / columns;
		int32 tileColumn = position % columns;
		uint32 boundary = (fRowBoundary[tileRow] & 0xffff) << 12
			| (fColumnBoundary[tileColumn] & 0xffff);
		uint32 start = newSlice ? sliceStart : boundary;

		if (newSlice) {
			// a dependent segment goes on with its slice's entropy window
			if (!dependent)
				fLastCabac = sliceStart;
			_Push(OP_CABAC_WINDOW | fLastCabac);
			_HevcQuantDeblock(state, segment);
		}

		if (newTile) {
			_Push(OP_CTB_WINDOW | start);
			if (pps.tilesEnabled) {
				uint32 flags = 0;
				if ((tileColumn != 0 && tileColumn >= fContextColumn
						&& tileRow > fContextRow)
					|| (tileColumn != 0 && tileColumn <= fQ1Column
						&& tileRow > fQ1Row)) {
					flags |= 8;
				}
				if (!newSlice) {
					if (tileRow != 0 && tileRow == fContextRow + 1) {
						flags |= 4;
						if (flags == 4) {
							fQ1Row = tileRow;
							fQ1Column = tileColumn;
						}
					}
				} else {
					fContextRow = tileRow;
					fContextColumn = tileColumn;
					fQ1Row = fQ1Column = -1;
				}
				_Push(flags << 28 | (uint32)(tileColumn & 15) << 24
					| ((fRowBoundary[tileRow + 1] - 1) & 0xffff) << 12
					| ((fColumnBoundary[tileColumn + 1] - 1) & 0xffff));
			} else {
				_Push(((uint32)(sps.heightCtbs - 1) & 0xffff) << 12
					| ((uint32)(sps.widthCtbs - 1) & 0xffff));
			}
		}

		if (newSlice)
			_HevcMotion(state, segment, dependent, frames);
		// (avid: macOS has column 1 there; it does not matter)
		_Push(1u << 24 | start);
		_Push(OP_EXEC | (n == entries && last ? EXEC_END : 0));
		if (newTile)
			fTilePosition++;
	}
	fLastTile = tile;
}


status_t
AvdEngine::EndHevcPicture(const HevcState& state, AvdFrame& current,
	AvdFrame* const* frames)
{
	uint32 count = fHevcSegmentCount;
	if (count == 0 || fHevcSegments[0].slice.dependentSliceSegment) {
		AbandonPicture();
		return B_BAD_DATA;
	}
	const AvdHevcSegment& first = fHevcSegments[0];
	const HevcPps& pps = state.pps[first.slice.ppsId];
	const HevcSps& sps = state.sps[pps.spsId];

	// Intra (no references, no motion vectors kept) when all its slices
	// are. The references: those of the lists, in the order the lists
	// name them (avid; macOS does so).
	bool intra = true;
	fDpbCount = 0;
	for (uint32 s = 0; s < count; s++) {
		const AvdHevcSegment& segment = fHevcSegments[s];
		int type = segment.slice.sliceType;
		if (type == 2)
			continue;
		intra = false;
		for (int l = 0; l < (type == 0 ? 2 : 1); l++) {
			const int* list = l == 0 ? segment.list0 : segment.list1;
			for (int i = 0; i < segment.slice.numRefIdxActive[l] && i < 16;
					i++) {
				int ref = list[i];
				if (ref < 0 || state.refs[ref].frame < 0
					|| !frames[state.refs[ref].frame]->reference.IsValid()) {
					continue;
				}
				bool known = false;
				for (int32 n = 0; n < fDpbCount; n++) {
					if (fDpb[n] == ref)
						known = true;
				}
				if (!known && fDpbCount < 16)
					fDpb[fDpbCount++] = ref;
			}
		}
	}
	if (!intra && fDpbCount == 0) {
		snprintf(fError, sizeof(fError), "a P or B picture without "
			"references");
		AbandonPicture();
		return B_BAD_DATA;
	}

	fWords.clear();
	_HevcHeader(state, first, intra, current, frames);

	// the tiles' boundaries, in CTBs
	int columnWidth[HEVC_MAX_TILE_COLUMNS], rowHeight[HEVC_MAX_TILE_ROWS];
	hevc_tiles(&state, &first.slice, columnWidth, rowHeight);
	int columns = pps.tilesEnabled ? pps.numTileColumns : 1;
	int rows = pps.tilesEnabled ? pps.numTileRows : 1;
	if (!pps.tilesEnabled) {
		columnWidth[0] = sps.widthCtbs;
		rowHeight[0] = sps.heightCtbs;
	}
	fColumnBoundary[0] = fRowBoundary[0] = 0;
	for (int i = 0; i < HEVC_MAX_TILE_COLUMNS; i++) {
		fColumnBoundary[i + 1] = fColumnBoundary[i]
			+ (i < columns ? columnWidth[i] : 0);
	}
	for (int i = 0; i < HEVC_MAX_TILE_ROWS; i++)
		fRowBoundary[i + 1] = fRowBoundary[i] + (i < rows ? rowHeight[i] : 0);

	fTilePosition = 0;
	fLastTile = -1;
	fLastCabac = 0;
	fContextRow = fContextColumn = 0;
	fQ1Row = fQ1Column = -1;
	for (uint32 s = 0; s < count; s++) {
		_HevcSegment(state, fHevcSegments[s], s == 0, s + 1 == count,
			frames);
	}
	// the post-processing pipe is started once a tile (the Asahi Linux
	// driver); avid (m1n1) once a slice and a tile
	uint32 submits = (uint32)fTilePosition;
	if ((fHevcVariant & VARIANT_SUBMIT_AVID) != 0) {
		submits = 0;
		for (uint32 s = 0; s < count; s++) {
			const HevcSlice& slice = fHevcSegments[s].slice;
			if (s == 0 || !slice.dependentSliceSegment)
				submits++;
			if (state.pps[slice.ppsId].tilesEnabled)
				submits += slice.numEntryPoints;
		}
	}
	if (submits == 0)
		submits = 1;
	fHevcSegmentCount = 0;

#ifdef AVD_TEST_HOOKS
	if (fTestHook != NULL)
		fTestHook(*this, current, fWords, fTestCookie);
#endif
	fDevice.SyncForDevice(fSlices, 0, round_up(fSliceUsed + 64, 64));
	status_t status = fDevice.Decode(APPLE_AVD_PIPE_HEVC, fWords.data(),
		(uint32)fWords.size(), fLastStatus, submits);
	fWords.clear();
	current.intra = intra;
	if (status != B_OK) {
		snprintf(fError, sizeof(fError), "%s (status %#" B_PRIx32 ")",
			strerror(status), fLastStatus);
		return status;
	}
	// the "error" bit of the HEVC VP (bit 1)
	if ((fLastStatus & 0x2) != 0) {
		snprintf(fError, sizeof(fError), "the pipe reports an error (status %#"
			B_PRIx32 ")", fLastStatus);
		return B_IO_ERROR;
	}
	fDevice.SyncForCpu(current.picture, 0, current.picture.size);
	return B_OK;
}
