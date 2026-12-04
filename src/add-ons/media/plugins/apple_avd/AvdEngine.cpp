/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The instruction words and buffer sizes are those of Eileen Yoon's
 * MIT-licensed "avid" (github.com/eiln/avd: avid/h264/halv3.py,
 * avid/h264/decoder.py, avid/decoder.py; Copyright 2023 Eileen Yoon),
 * written anew in C++. Where the comments say "the Asahi Linux driver",
 * the fact (not the code) is from its GPL-2.0 avd-h264.c.
 */


#include "AvdEngine.h"

#include <stdio.h>
#include <string.h>


// the instruction words' operation codes (the top bits)
#define OP_EXEC					0x2b000000
#define  EXEC_START				0x00000100	// revision 3 (M1)
#define  EXEC_END				0x00000400
#define OP_HEADER				0x2db00000
#define  HEADER_CONSTANT		0x000002e0
#define  HEADER_INTRA			0x00002000
#define  HEADER_FLAG			0x00001000
#define OP_CODED_DATA			0x2d800000
#define OP_SLICE_LOCATION		0x2c000000
#define OP_QP					0x2d900000
#define OP_DEBLOCK				0x2da00000
#define OP_REF					0x2dc00000
#define OP_WEIGHTS_HEADER		0x2dd00000
#define OP_WEIGHT				0x2de00000
#define OP_OFFSET				0x2df00000
#define OP_SLICE_DIMENSIONS		0x2a000000
#define OP_SLICE_TYPE			0x2d000000

// the words the Cortex-M3 firmware puts between the header's sections
// (what macOS' firmware writes; the Asahi Linux driver writes 0 there)
#define DMA_CONFIG_A			0x04020002
#define DMA_CONFIG_B			0x00020002
#define DMA_CONFIG_C			0x00070007


static const uint32 kDefault8x8Intra[16] = {
	0x060a0d10, 0x0a0b1012, 0x0d101217, 0x10121719,
	0x1217191b, 0x17191b1d, 0x191b1d1f, 0x1b1d1f21,
	0x1217191b, 0x17191b1d, 0x191b1d1f, 0x1b1d1f21,
	0x1d1f2124, 0x1f212426, 0x21242628, 0x2426282a,
};
static const uint32 kDefault8x8Inter[16] = {
	0x090d0f11, 0x0d0d1113, 0x0f111315, 0x11131516,
	0x13151618, 0x15161819, 0x1618191b, 0x18191b1c,
	0x13151618, 0x15161819, 0x1618191b, 0x18191b1c,
	0x191b1c1e, 0x1b1c1e20, 0x1c1e2021, 0x1e202123,
};


static inline size_t
round_up(size_t value, size_t to)
{
	return (value + to - 1) / to * to;
}


static uint32
next_power_of_two(uint32 value)
{
	uint32 result = 1;
	while (result < value)
		result <<= 1;
	return result;
}


static inline uint32
pack4(const uint8_t* values)
{
	return (uint32)values[0] << 24 | (uint32)values[1] << 16
		| (uint32)values[2] << 8 | values[3];
}


AvdEngine::AvdEngine(AvdDevice& device)
	:
	fDevice(device),
	fConfigured(false),
	fWidth(0),
	fHeight(0),
	fChromaFormat(1),
	fChromaStride(0),
	fBitDepth(8),
	fStride(0),
	fLumaSize(0),
	fPictureSize(0),
	fReferenceSize(0),
	fMotionSize(0),
	fSliceUsed(0),
	fDpbCount(0),
	fSliceCount(0),
	fLastStatus(0),
	fHevc(false),
	fHevcSegmentCount(0),
	fTilePosition(0),
	fLastTile(-1),
	fLastCabac(0),
	fContextRow(0),
	fContextColumn(0),
	fQ1Row(-1),
	fQ1Column(-1),
	fHevcVariant(0),
	fVp9(false),
	fVp9BuffersWidth(0),
	fVp9BuffersHeight(0),
	fVp9Width(0),
	fVp9Height(0),
	fVp9Variant(0),
	fVp9HaveLast(false),
	fVp9LastSegmentation(false),
	fVp9LastIntra(false)
#ifdef AVD_TEST_HOOKS
	, fTestHook(NULL),
	fTestCookie(NULL)
#endif
{
	memset(fReferenceOffsets, 0, sizeof(fReferenceOffsets));
	memset(fTileOffsets, 0, sizeof(fTileOffsets));
	memset(fHevcLineOffsets, 0, sizeof(fHevcLineOffsets));
	memset(fVp9Offsets, 0, sizeof(fVp9Offsets));
	fError[0] = '\0';
}


AvdEngine::~AvdEngine()
{
	Unconfigure();
}


void
AvdEngine::Unconfigure()
{
	fDevice.Free(fTiles);
	fDevice.Free(fSlices);
	fDevice.Free(fHevcLines);
	fDevice.Free(fVp9Buffers);
	fConfigured = false;
	fHevc = false;
	fVp9 = false;
	fWidth = fHeight = 0;
}


/*!	The output picture and the reference picture of a stream of this
	geometry (\a height in luma rows as the pipe writes them).
	More than eight bits: the pipe writes P010 (two bytes a sample, the
	sample in the top ten bits; the Asahi Linux driver's output format for
	ten bits without the header's "packed" flag) and its reference
	pictures take two bytes a sample too.
*/
void
AvdEngine::_ConfigureOutput(uint32 width, uint32 height, uint32 chromaFormat,
	uint32 bitDepth)
{
	fWidth = width;
	fHeight = height;
	fChromaFormat = chromaFormat;
	fBitDepth = bitDepth;
	uint32 sampleSize = bitDepth > 8 ? 2 : 1;

	// the output: NV12 (P010), rows of a multiple of 64 bytes; the chroma
	// from a multiple of 16 rows on (H.264 pictures are that already)
	fStride = (uint32)round_up(width * sampleSize, 64);
	// 4:4:4: a Cb Cr pair for every luma sample, rows twice as long (the
	// pipe's chroma row word says so: seen on the M1)
	fChromaStride = fChromaFormat == 3 ? fStride * 2 : fStride;
	fLumaSize = (size_t)fStride * round_up(height, 16);
	// (4:4:4: twice the luma, Cb and Cr in pairs)
	size_t chromaSize = fChromaFormat == 3 ? fLumaSize * 2
		: fChromaFormat == 2 ? fLumaSize : fLumaSize / 2;
	fPictureSize = fLumaSize + chromaSize;

	// the reference picture: four parts (avid/decoder.py, calc_rvra());
	// the luma's and the chroma's tile data twice as large for more than
	// eight bits (the Asahi Linux driver: 32x32 luma and 16x16 chroma
	// tiles of whole bytes a sample), their tile headers the same
	size_t ws = round_up(width, 32);
	size_t hs = round_up(height, 32);
	size_t size0 = (ws * hs + ws * hs / 4) * sampleSize;
	size_t size2 = fChromaFormat == 0 ? 0
		: fChromaFormat == 1 ? size0 / 2 : fChromaFormat == 2 ? size0
		: size0 * 2;
	size_t size1 = (size_t)next_power_of_two(width)
		* next_power_of_two(height) / 32;
	if (size1 < 0x100)
		size1 = 0x100;
	// The last part, after the chroma, is the chroma's tile data: 8 bytes
	// for each 16x16 tile of chroma (32x32 of luma), the counts rounded up
	// to powers of two (the Asahi Linux driver's size). avid's guess, a
	// number of pages by the width, is too small for 2560x1600 (the pipe
	// went past the buffer: DART faults, the bottom right of the chroma
	// wrong in P and B pictures; HEVC AMP_A_Samsung, TUSIZE_A_Samsung).
	size_t extra = width >= 3800 ? 9 : width >= 1800 ? 3
		: width >= 1000 ? 2 : 1;
	// (4:2:2: twice as many chroma tiles, as many rows of them as of the
	// luma's 16x16 blocks; 4:4:4: four times)
	uint32 tileWidth = fChromaFormat == 3 ? 16 : 32;
	uint32 tileHeight = fChromaFormat >= 2 ? 16 : 32;
	size_t chromaTiles = (size_t)next_power_of_two(
			(width + tileWidth - 1) / tileWidth)
		* next_power_of_two((height + tileHeight - 1) / tileHeight) * 8;
	size_t tail = extra * 0x4000;
	if (tail < chromaTiles)
		tail = round_up(chromaTiles, 0x4000);
	fReferenceSize = round_up(size0 + size1 + size2, 0x4000) + tail;
	fReferenceOffsets[0] = (uint32)size0;
	fReferenceOffsets[1] = 0;
	fReferenceOffsets[2] = (uint32)(size0 + size1 + size2);
	fReferenceOffsets[3] = (uint32)(size0 + size1);
}


status_t
AvdEngine::ConfigureH264(const H264Sps& sps)
{
	uint32 width = sps.widthMbs * 16;
	uint32 height = sps.heightMapUnits * 16 * (sps.frameMbsOnly ? 1 : 2);
	if (fConfigured && !fHevc && width == fWidth && height == fHeight
		&& (uint32)sps.chromaFormatIdc == fChromaFormat
		&& (uint32)sps.bitDepthLuma == fBitDepth) {
		return B_OK;
	}
	Unconfigure();
	if (width < 64 || height < 64 || width > 4096 || height > 4096)
		return B_NOT_SUPPORTED;
	_ConfigureOutput(width, height, sps.chromaFormatIdc, sps.bitDepthLuma);

	// motion vectors of a picture ("SPS tile"): avid's size, or the Asahi
	// Linux driver's, whichever is larger
	size_t motion = (((size_t)(width - 1) * (height - 1) / 0x10000) + 2)
		* 0x4000;
	size_t motion2 = (size_t)((width + 15) / 16 + 1) * ((height + 15) / 16 + 1)
		* 64;
	fMotionSize = round_up(motion > motion2 ? motion : motion2, 0x4000);

	// five line buffers ("PPS tiles")
	size_t mbColumns = round_up(width, 16) / 16;
	size_t tileSizes[5] = {
		0x8000,
		(16 + 8 + 8) * mbColumns,
		round_up(width * 1, 64) > 2048 ? (size_t)0xc000
			: (2 * 32 + 32 + 32) * mbColumns,
		32 * mbColumns,
		32 * mbColumns,
	};
	size_t tiles = 0;
	for (int i = 0; i < 5; i++) {
		if (tileSizes[i] < 0x8000)
			tileSizes[i] = 0x8000;
		fTileOffsets[i] = (uint32)tiles;
		tiles += round_up(tileSizes[i], 0x4000);
	}
	status_t status = fDevice.Allocate(fTiles, tiles);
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
		fDevice.Free(fTiles);
		return status;
	}
	fConfigured = true;
	return B_OK;
}


status_t
AvdEngine::AllocateFrame(AvdFrame& frame)
{
	status_t status = fDevice.Allocate(frame.picture, fPictureSize);
	if (status == B_OK)
		status = fDevice.Allocate(frame.reference, fReferenceSize);
	if (status == B_OK)
		status = fDevice.Allocate(frame.motion, fMotionSize);
	if (status != B_OK)
		FreeFrame(frame);
	return status;
}


void
AvdEngine::FreeFrame(AvdFrame& frame)
{
	fDevice.Free(frame.picture);
	fDevice.Free(frame.reference);
	fDevice.Free(frame.motion);
}


int32
AvdEngine::_DpbIndex(int32 frame) const
{
	for (int32 i = 0; i < fDpbCount; i++) {
		if (fDpb[i] == frame)
			return i;
	}
	return -1;
}


/*!	The matrices in effect: six 4x4 lists in raster order, then the two
	8x8 ones, each as its four 4x4 quarters (top left, top right, bottom
	left, bottom right) in raster order: the Asahi Linux driver's order,
	which avid's default 8x8 lists show too. Four entries to a word, the
	first in the top byte. Without 8x8 transforms the defaults go.
*/
void
AvdEngine::_PushScaling(const H264Pps& pps)
{
	_Push(0x1000000 | ((64 / 4) << 5) | (((16 / 4) << 5) - 1));
	for (int i = 0; i < 6; i++) {
		for (int j = 0; j < 16; j += 4)
			_Push(pack4(&pps.scaling4x4[i][j]));
	}
	if (pps.transform8x8Mode) {
		static const uint8 kQuarter[16] = {
			0, 8, 16, 24, 4, 12, 20, 28, 32, 40, 48, 56, 36, 44, 52, 60
		};
		for (int i = 0; i < 2; i++) {
			for (int j = 0; j < 16; j++)
				_Push(pack4(&pps.scaling8x8[i][kQuarter[j]]));
		}
	} else {
		for (int i = 0; i < 16; i++)
			_Push(kDefault8x8Intra[i]);
		for (int i = 0; i < 16; i++)
			_Push(kDefault8x8Inter[i]);
	}
}


status_t
AvdEngine::BeginH264Picture(const H264State& state, const H264Slice& slice,
	AvdFrame& current, AvdFrame* const* frames)
{
	const H264Pps& pps = state.pps[slice.ppsId];
	const H264Sps& sps = state.sps[pps.spsId];
	if (!fConfigured)
		return B_NO_INIT;

	fWords.clear();
	fSliceUsed = 0;
	fSliceCount = 0;

	// the references, in the order of state.refs[]
	fDpbCount = 0;
	if (!slice.idr) {
		for (int i = 0; i < H264_MAX_REFS && fDpbCount < 16; i++) {
			const H264Ref& ref = state.refs[i];
			if (ref.ref == 0 || ref.frame < 0 || ref.nonExisting
				|| !frames[ref.frame]->reference.IsValid()) {
				continue;
			}
			fDpb[fDpbCount++] = ref.frame;
		}
		// in the order they were decoded, as macOS lists them (avid)
		for (int32 i = 1; i < fDpbCount; i++) {
			for (int32 j = i; j > 0
					&& frames[fDpb[j]]->order < frames[fDpb[j - 1]]->order;
					j--) {
				int32 swap = fDpb[j];
				fDpb[j] = fDpb[j - 1];
				fDpb[j - 1] = swap;
			}
		}
	}

	// A picture that is no IDR but has no reference left (an I picture
	// after a memory management operation removed all) goes as an IDR
	// one: with the reference section and an empty list, or without it,
	// the pipe never finishes (conformance MR3_TANDBERG_B, MR4, MR5).
	// Nothing in it refers to another picture, so the result is the same.
	bool intra = slice.idr || fDpbCount == 0;

	uint32 w = fWidth;
	uint32 h = fHeight;
	_Push(OP_EXEC | EXEC_START | (0 << 4));
	_Push(OP_HEADER | HEADER_FLAG | (intra ? HEADER_INTRA : 0)
		| HEADER_CONSTANT);
	_Push(0x1000000);
	_Push(((h - 1) & 0xffff) << 16 | ((w - 1) & 0xffff));
	_Push(0);
	_Push(((h - 1) >> 3) << 16 | ((w - 1) >> 3));
	_Push((uint32)(sps.chromaFormatIdc & 3) << 24
		| (uint32)((sps.bitDepthLuma - 8) & 15) << 19
		| (uint32)((sps.bitDepthChroma - 8) & 15) << 15
		| 0x2800
		| (pps.transform8x8Mode ? 1u << 7 : 0)
		| (sps.direct8x8 ? 1u : 0));
	// (constrained intra prediction: a fact the Asahi Linux driver uses)
	_Push((pps.constrainedIntraPred ? 1u << 19 : 0)
		| (pps.entropyCodingMode ? 1u << 20 : 0) | (intra ? 0 : 1u << 21));
	_Push((uint32)(pps.chromaQpIndexOffset & 31) << 5
		| (uint32)(pps.secondChromaQpIndexOffset & 31));
	_Push(0x30000a);
	_Push(DMA_CONFIG_A);
	_Push(DMA_CONFIG_B);
	_Push(0);
	_Push((fTiles.device + fTileOffsets[0]) >> 8);
	_Push(DMA_CONFIG_A);
	_Push(DMA_CONFIG_A);
	_Push(0);
	_Push((fTiles.device + fTileOffsets[1]) >> 8);
	_Push((fTiles.device + fTileOffsets[2]) >> 8);
	_Push((fTiles.device + fTileOffsets[3]) >> 8);
	_Push(DMA_CONFIG_C);
	for (int i = 0; i < 4; i++)
		_Push((current.reference.device + fReferenceOffsets[i]) >> 7);
	_Push(current.picture.device >> 8);
	_Push(fStride >> 4);
	_Push((uint32)((current.picture.device + fLumaSize) >> 8));
	_Push(fChromaStride >> 4);
	_Push(0);
	_Push(((h - 1) & 0xffff) << 16 | ((w - 1) & 0xffff));

	if (!intra) {
		_Push(DMA_CONFIG_A);
		_Push((fTiles.device + fTileOffsets[4]) >> 8);
		_Push(current.motion.device >> 8);
		for (int i = 0; i < 4; i++)
			_Push(DMA_CONFIG_C);
		for (int32 n = 0; n < fDpbCount; n++) {
			const AvdFrame& frame = *frames[fDpb[n]];
			int32 poc = 0;
			bool longTerm = false;
			for (int i = 0; i < H264_MAX_REFS; i++) {
				if (state.refs[i].ref != 0 && state.refs[i].frame == fDpb[n]) {
					poc = state.refs[i].poc;
					longTerm = state.refs[i].ref == 2;
					break;
				}
			}
			_Push((uint32)(fDpbCount - 1) << 28 | 0x1000000
				| (longTerm ? 1u << 17 : 0)
				| ((uint32)(state.curPoc - poc) & 0x1ffff));
			for (int i = 0; i < 4; i++)
				_Push((frame.reference.device + fReferenceOffsets[i]) >> 7);
		}
	}

	if (pps.scalingMatrixPresent)
		_PushScaling(pps);
	else
		_Push(0);
	return B_OK;
}


status_t
AvdEngine::_GrowSliceBuffer(size_t needed)
{
	if (needed <= fSlices.size)
		return B_OK;
	// the slices so far are in the old one; keep them
	AvdBuffer grown;
	status_t status = fDevice.Allocate(grown, round_up(needed * 2, 0x4000));
	if (status != B_OK)
		return status;
	memcpy(grown.address, fSlices.address, fSliceUsed);
	// the words of earlier slices name the old addresses: move them
	int64 delta = (int64)grown.device - fSlices.device;
	for (size_t i = 0; i + 1 < fWords.size(); i++) {
		if ((fWords[i] & 0xfff00000) == OP_CODED_DATA)
			fWords[i + 1] = (uint32)((int64)fWords[i + 1] + delta);
	}
	fDevice.Free(fSlices);
	fSlices = grown;
	return B_OK;
}


status_t
AvdEngine::AddH264Slice(const H264State& state, const H264Slice& slice,
	uint32 dataBit, AvdFrame* const* frames, const int list0[32],
	const int list1[32], const uint8* nal, size_t size)
{
	const H264Pps& pps = state.pps[slice.ppsId];
	const H264Sps& sps = state.sps[pps.spsId];
	if (dataBit / 8 >= size)
		return B_BAD_DATA;

	// the slice as macOS has it: three zeros and 0x2e, then the NAL unit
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

	if (fSliceCount > 0)
		_Push(OP_EXEC);
	fSliceCount++;

	uint32 skip = 4 + dataBit / 8;
	_Push(OP_CODED_DATA
		| (pps.entropyCodingMode ? 0 : (dataBit % 8) << 15));
	_Push(fSlices.device + (uint32)offset + skip);
	_Push((uint32)(4 + size - skip));

	uint32 widthMbs = sps.widthMbs;
	_Push(OP_SLICE_LOCATION | (uint32)(slice.firstMb / widthMbs) << 12
		| (uint32)(slice.firstMb % widthMbs));
	_Push(OP_QP | ((uint32)(pps.picInitQp + slice.sliceQpDelta) << 10
		& 0x1fc00));

	uint32 deblock = 0;
	if (slice.disableDeblockingFilterIdc == 0)
		deblock |= 1u << 17;
	if (slice.disableDeblockingFilterIdc != 1) {
		deblock |= 1u << 16;
		deblock |= (uint32)(slice.sliceBetaOffsetDiv2 & 15) << 12;
		deblock |= (uint32)(slice.sliceAlphaC0OffsetDiv2 & 15) << 8;
	}
	_Push(OP_DEBLOCK | deblock);

	int type = slice.sliceType;		// 0 P, 1 B, 2 I
	if (type == 0 || type == 1) {
		for (int l = 0; l < (type == 1 ? 2 : 1); l++) {
			const int* list = l == 0 ? list0 : list1;
			for (int i = 0; i < slice.numRefIdxActive[l] && i < 16; i++) {
				int32 position = 0;
				if (list[i] >= 0) {
					position = _DpbIndex(state.refs[list[i]].frame);
					if (position < 0)
						position = 0;
				}
				_Push(OP_REF | (uint32)l << 8 | (uint32)i << 4
					| (uint32)position);
			}
		}

		// prediction weights: explicit ones (bit 6) with their
		// denominators, or implicit ones (bit 7, denominators 5). Only the
		// entries that are not the defaults go: the decoder takes every
		// entry it gets as explicit (the Asahi Linux driver found that,
		// against avid's model, which sent those the slice header has)
		bool explicitWeights = (type == 0 && pps.weightedPred)
			|| (type == 1 && pps.weightedBipredIdc == 1);
		bool implicitWeights = type == 1 && pps.weightedBipredIdc == 2;
		uint32 header = OP_WEIGHTS_HEADER;
		if (explicitWeights) {
			header |= 0x40 | (uint32)(slice.lumaLog2Denom & 7) << 3
				| (uint32)(slice.chromaLog2Denom & 7);
		} else if (implicitWeights)
			header |= 0x80 | 5 << 3 | 5;
		_Push(header);
		if (explicitWeights) {
			int32 lumaDefault = 1 << slice.lumaLog2Denom;
			int32 chromaDefault = 1 << slice.chromaLog2Denom;
			for (int l = 0; l < (type == 1 ? 2 : 1); l++) {
				for (int i = 0; i < slice.numRefIdxActive[l] && i < 16; i++) {
					uint32 base = OP_WEIGHT | (uint32)l << 13 | (uint32)i << 9;
					if (slice.lumaWeight[l][i] != lumaDefault
						|| slice.lumaOffset[l][i] != 0) {
						_Push(base | 1u << 14
							| (uint32)(slice.lumaWeight[l][i] & 0x1ff));
						_Push(OP_OFFSET
							| (uint32)(slice.lumaOffset[l][i] & 0xffff));
					}
					bool chroma = false;
					for (int c = 0; c < 2; c++) {
						if (slice.chromaWeight[l][i][c] != chromaDefault
							|| slice.chromaOffset[l][i][c] != 0) {
							chroma = true;
						}
					}
					if (!chroma)
						continue;
					for (int c = 0; c < 2; c++) {
						_Push(base | (uint32)(2 + c) << 14
							| (uint32)(slice.chromaWeight[l][i][c] & 0x1ff));
						_Push(OP_OFFSET
							| (uint32)(slice.chromaOffset[l][i][c] & 0xffff));
					}
				}
			}
		}
	}

	if (fSliceCount == 1) {
		_Push(OP_SLICE_DIMENSIONS);
		_Push((uint32)(fHeight / 16 - 1) << 12 | (uint32)(fWidth / 16 - 1));
	}

	uint32 sliceType = 0;
	if (type == 2)
		sliceType = 0x20000;
	else if (type == 0)
		sliceType = 0x10000;
	else if (type == 1)
		sliceType = 0x40000;
	if (type == 0 || type == 1) {
		if (pps.entropyCodingMode)
			sliceType |= (uint32)slice.cabacInitIdc << 5;
		if (type == 1) {
			sliceType |= (uint32)(slice.numRefIdxActive[1] - 1) << 7;
			if (!slice.directSpatialMvPred)
				sliceType |= 1u << 15;
		}
		sliceType |= (uint32)(slice.numRefIdxActive[0] - 1) << 11;
	}
	_Push(OP_SLICE_TYPE | sliceType);

	if (type == 1) {
		// the co-located picture's motion vectors
		uint32 motion = 0;
		if (list1[0] >= 0 && state.refs[list1[0]].frame >= 0)
			motion = frames[state.refs[list1[0]].frame]->motion.device;
		_Push(motion >> 8);
	}
	return B_OK;
}


void
AvdEngine::AbandonPicture()
{
	fWords.clear();
	fSliceCount = 0;
	fSliceUsed = 0;
	fHevcSegmentCount = 0;
}


status_t
AvdEngine::EndH264Picture(AvdFrame& current)
{
	if (fSliceCount == 0) {
		AbandonPicture();
		return B_BAD_DATA;
	}
	_Push(OP_EXEC | EXEC_END);
#ifdef AVD_TEST_HOOKS
	if (fTestHook != NULL)
		fTestHook(*this, current, fWords, fTestCookie);
#endif
	fDevice.SyncForDevice(fSlices, 0, round_up(fSliceUsed + 64, 64));
	status_t status = fDevice.Decode(APPLE_AVD_PIPE_H264, fWords.data(),
		(uint32)fWords.size(), fLastStatus);
	fWords.clear();
	fSliceCount = 0;
	if (status != B_OK) {
		snprintf(fError, sizeof(fError), "%s (status %#" B_PRIx32 ")",
			strerror(status), fLastStatus);
		return status;
	}
	// the pipe's "error" bit of the H.264 VP (bit 11)
	if ((fLastStatus & 0x800) != 0) {
		snprintf(fError, sizeof(fError), "the pipe reports an error (status %#"
			B_PRIx32 ")", fLastStatus);
		return B_IO_ERROR;
	}
	fDevice.SyncForCpu(current.picture, 0, current.picture.size);
	return B_OK;
}
