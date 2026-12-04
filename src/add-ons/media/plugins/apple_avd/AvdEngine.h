/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef AVD_ENGINE_H
#define AVD_ENGINE_H


#include <vector>

#include "AvdDevice.h"
#include "h264_parse.h"
#include "hevc_parse.h"
#include "vp9_parse.h"


/*!	A picture in the decoder's memory and what the decoder keeps of it. */
struct AvdFrame {
	AvdBuffer	picture;	// NV12 (P010 for more than eight bits): luma,
							// then Cb and Cr in pairs
	AvdBuffer	reference;	// the pipes' own copy, for prediction ("RVRA")
	AvdBuffer	motion;		// its motion vectors
	int32		poc;
	int64		pts;
	uint32		order;		// in decoding order
	bool		current;	// being decoded
	bool		waiting;	// decoded, not yet in output order
	uint8		ready;		// in output order, not yet taken
	uint8		held;		// with the caller
	bool		corrupt;
	bool		intra;		// HEVC: decoded as intra, no motion vectors kept
	uint32		latency;	// HEVC: pictures decoded since it waits (C.5.2)
	// the picture's geometry, for copying it out
	uint32		referenceOffsets[4];	// of the parts of "reference"
	uint32		stride;
	uint32		bitDepth;	// 8, or 10 and 12: two bytes a sample, the
							// sample in the top bits (P010, P012)
	uint32		chromaFormat;	// 1 (4:2:0), 2 (4:2:2: chroma rows as many
								// as luma rows) or 3 (4:4:4: also a pair
								// for every luma sample)
	uint32		chromaStride;	// of the chroma's rows
	size_t		lumaSize;	// where the chroma starts
	uint32		cropLeft;
	uint32		cropTop;
	uint32		width;		// what is to be shown
	uint32		height;

	AvdFrame() : poc(0), pts(0), order(0), current(false), waiting(false),
		ready(0), held(0), corrupt(false), intra(false), latency(0), stride(0),
		bitDepth(8), chromaFormat(1), chromaStride(0), lumaSize(0),
		cropLeft(0), cropTop(0),
		width(0), height(0)
		{ referenceOffsets[0] = referenceOffsets[1] = referenceOffsets[2]
			= referenceOffsets[3] = 0; }
};


/*!	A slice segment of the HEVC picture being put together: its header,
	its final reference lists and where its NAL unit is in the slice
	buffer. */
struct AvdHevcSegment {
	HevcSlice	slice;
	int			list0[16];	// HevcState::refs[] indices, -1: none
	int			list1[16];
	uint32		offset;		// of its copy (the 4 byte prefix, then the NAL)
	uint32		size;		// of the copy
	uint32		dataOffset;	// slice_data() from the start of the copy
};


/*!	H.264, HEVC and VP9 on the M1's video decoder: the buffers of a stream
	and a picture as the pipe's instruction words (VP9: AvdVp9.cpp; HEVC:
	AvdHevc.cpp; a
	picture's words are made when all its slice segments are in, as the
	first ones depend on the later ones).

	The words, the buffer sizes and the reference picture layout follow
	Eileen Yoon's MIT-licensed model of the decoder ("avid",
	github.com/eiln/avd, avid/h264/halv3.py and decoder.py, 2023), which
	matched macOS on this SoC (t8103); the scaling list order and the
	words between the slices of one picture are facts the Asahi Linux
	driver relies on. A picture is one submission: the header, then its
	slices with an "exec" word between them.
*/
class AvdEngine {
public:
								AvdEngine(AvdDevice& device);
								~AvdEngine();

			//!	The stream's geometry; sets up the side buffers anew when it
			//	changed (the pictures are the caller's).
			status_t			ConfigureH264(const H264Sps& sps);
			void				Unconfigure();

			status_t			AllocateFrame(AvdFrame& frame);
			void				FreeFrame(AvdFrame& frame);

			/*!	The header of the picture that starts: \a frames are the
				caller's pictures, indexed by H264Ref::frame. */
			status_t			BeginH264Picture(const H264State& state,
									const H264Slice& slice,
									AvdFrame& current,
									AvdFrame* const* frames);
			/*!	A slice of it. \a dataBit: where slice_data() starts in
				the NAL unit as it is (emulation prevention bytes
				included), in bits from the NAL header's first. */
			status_t			AddH264Slice(const H264State& state,
									const H264Slice& slice, uint32 dataBit,
									AvdFrame* const* frames,
									const int list0[32], const int list1[32],
									const uint8* nal, size_t size);
			//!	Decodes it.
			status_t			EndH264Picture(AvdFrame& current);

			/*!	HEVC (AvdHevc.cpp): the stream's geometry, as for H.264. */
			status_t			ConfigureHevc(const HevcSps& sps);
			//!	A picture starts: its slice segments follow.
			status_t			BeginHevcPicture();
			/*!	A slice segment of it, with its final lists
				(hevc_ref_lists()); the NAL unit is copied. */
			status_t			AddHevcSlice(const HevcSlice& slice,
									const int list0[16], const int list1[16],
									const uint8* nal, size_t size);
			/*!	The picture's words, from all its segments, and the
				decode. \a frames: the caller's pictures, indexed by
				HevcRef::frame. */
			status_t			EndHevcPicture(const HevcState& state,
									AvdFrame& current,
									AvdFrame* const* frames);
			/*!	VP9 (AvdVp9.cpp): the stream's geometry, as for H.264; the
				buffers between the frames go when it changes. */
			status_t			ConfigureVp9(uint32 width, uint32 height,
									uint32 bitDepth, uint32 chromaFormat = 1);
			/*!	Decodes a frame (\a data, \a size: all of it, headers
				included). \a references: LAST, GOLDEN and ALTREF (not
				for intra frames); \a previous: the frame decoded before
				(VARIANT_COLOCATED_PAIR only). \a counts: where the
				symbol counts go, for the backward adaptation (NULL:
				not wanted). */
			status_t			DecodeVp9Frame(const Vp9Frame& frame,
									AvdFrame& current,
									AvdFrame* const references[3],
									AvdFrame* previous, const uint8* data,
									size_t size, Vp9Counts* counts);

			//!	How many slice segments the picture has so far.
			uint32				HevcSegments() const
									{ return fHevcSegmentCount; }
			void				AbandonPicture();

			uint32				CodedWidth() const { return fWidth; }
			uint32				CodedHeight() const { return fHeight; }
			uint32				Stride() const { return fStride; }
			uint32				ChromaStride() const
									{ return fChromaStride; }
			uint32				BitDepth() const { return fBitDepth; }
			uint32				ChromaFormat() const { return fChromaFormat; }
			size_t				LumaSize() const { return fLumaSize; }
			size_t				PictureSize() const { return fPictureSize; }
			size_t				ReferenceSize() const
									{ return fReferenceSize; }
			const uint32*		ReferenceOffsets() const
									{ return fReferenceOffsets; }
			size_t				MotionSize() const { return fMotionSize; }
			uint32				LastStatus() const { return fLastStatus; }
			const char*			LastError() const { return fError; }

#ifdef AVD_TEST_HOOKS
			/*!	avd_decode's isolation test (-I): called with a picture's
				words just before they go to the device; it may change
				them. Not in the Media Kit add-on. */
			typedef void		(*TestHook)(AvdEngine& engine,
									AvdFrame& current,
									std::vector<uint32>& words, void* cookie);
			void				SetTestHook(TestHook hook, void* cookie)
									{ fTestHook = hook; fTestCookie = cookie; }
			const AvdBuffer&	SliceBuffer() const { return fSlices; }
			size_t				SliceUsed() const { return fSliceUsed; }
			AvdDevice&			Device() { return fDevice; }
#endif

private:
			void				_Push(uint32 word) { fWords.push_back(word); }
			void				_PushScaling(const H264Pps& pps);
			int32				_DpbIndex(int32 frame) const;
			status_t			_GrowSliceBuffer(size_t needed);
			void				_ConfigureOutput(uint32 width, uint32 height,
									uint32 chromaFormat, uint32 bitDepth);

			// VP9
			void				_Vp9Probabilities(const Vp9Frame& frame,
									uint8* target);
			void				_Vp9Counts(const uint32* source,
									Vp9Counts& counts);

			// HEVC
			void				_HevcHeader(const HevcState& state,
									const AvdHevcSegment& first, bool intra,
									AvdFrame& current,
									AvdFrame* const* frames);
			void				_HevcScaling(const HevcScaling& scaling);
			void				_HevcQuantDeblock(const HevcState& state,
									const AvdHevcSegment& segment);
			void				_HevcWeights(const HevcState& state,
									const HevcSlice& slice);
			void				_HevcMotion(const HevcState& state,
									const AvdHevcSegment& segment,
									bool dependent, AvdFrame* const* frames);
			void				_HevcSegment(const HevcState& state,
									const AvdHevcSegment& segment,
									bool firstOfPicture, bool last,
									AvdFrame* const* frames);

			AvdDevice&			fDevice;
			bool				fConfigured;
			uint32				fWidth;		// coded, luma samples
			uint32				fHeight;
			uint32				fChromaFormat;
			uint32				fChromaStride;
			uint32				fBitDepth;	// of the output and references
			uint32				fStride;
			size_t				fLumaSize;
			size_t				fPictureSize;
			size_t				fReferenceSize;
			uint32				fReferenceOffsets[4];
			size_t				fMotionSize;

			AvdBuffer			fTiles;		// five line buffers
			uint32				fTileOffsets[5];
			AvdBuffer			fSlices;	// the coded slices of a picture
			size_t				fSliceUsed;

			std::vector<uint32>	fWords;
			int32				fDpb[16];	// frames, as the header lists them
			int32				fDpbCount;
			int32				fSliceCount;
			uint32				fLastStatus;

			// HEVC
			bool				fHevc;		// configured for it
			AvdBuffer			fHevcLines;	// the line buffers
			uint32				fHevcLineOffsets[8];
			std::vector<AvdHevcSegment> fHevcSegments;	// kept, reused
			uint32				fHevcSegmentCount;
			// the slice loop's state
			int32				fTilePosition;	// tiles started so far
			int32				fLastTile;		// of the segment before
			uint32				fLastCabac;		// of the last independent
			int32				fContextRow;	// the last slice's tile
			int32				fContextColumn;
			int32				fQ1Row;			// the last row-start tile
			int32				fQ1Column;
			uint32				fColumnBoundary[HEVC_MAX_TILE_COLUMNS + 1];
			uint32				fRowBoundary[HEVC_MAX_TILE_ROWS + 1];
			uint32				fHevcVariant;	// experiments (AvdHevc.cpp)

			// VP9
			bool				fVp9;		// configured for it
			AvdBuffer			fVp9Buffers;	// kept between the frames
			uint32				fVp9Offsets[10];
			uint32				fVp9BuffersWidth;	// made for
			uint32				fVp9BuffersHeight;
			uint32				fVp9Width;		// the frame's
			uint32				fVp9Height;
			uint32				fVp9Variant;	// experiments (AvdVp9.cpp)
			bool				fVp9HaveLast;
			bool				fVp9LastSegmentation;
			bool				fVp9LastIntra;
			char				fError[96];
#ifdef AVD_TEST_HOOKS
			TestHook			fTestHook;
			void*				fTestCookie;
#endif
};


#endif	// AVD_ENGINE_H
