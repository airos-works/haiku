/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef AVD_DECODER_H
#define AVD_DECODER_H


#include <deque>
#include <vector>

#include <GraphicsDefs.h>
#include <OS.h>

#include "AvdDevice.h"
#include "AvdEngine.h"
#include "h264_parse.h"
#include "hevc_parse.h"


/*!	H.264, HEVC and VP9 on the M1's video decoder, through
	/dev/video/apple_avd/0.

	The decoder makes NV12 pictures (P010 for HEVC Main 10) from a
	picture's instruction words;
	what a decoder does around that is here: the parameter sets and slice
	headers, the picture order, which pictures are references and when one
	goes out (the same as sunxi_cedar's CedarDecoder, whose H.264, HEVC
	and VP9 parsers this uses). NAL units go in one at a time; a picture is
	decoded when the first slice of the next one arrives, or with
	EndAccessUnit(). VP9 comes in chunks (PutVp9()), each decoded at once.
	Pictures come out in output order.
*/
class AvdDecoder {
public:
	enum Codec {
		H264,
		HEVC,
		VP9
	};

	struct Picture {
		int32		frame;		// for ReleasePicture()
		int64		pts;
		int32		poc;
		uint32		width;		// what is to be shown
		uint32		height;
		uint32		bitDepth;	// 8, 10 or 12 (P010, P012 in the decoder)
		uint32		chromaFormat;	// 1 (4:2:0), 2 (4:2:2: H.264, HEVC)
									// or 3 (4:4:4: HEVC)
		bool		corrupt;
	};

								AvdDecoder(Codec codec = H264);
								~AvdDecoder();

			Codec				GetCodec() const { return fCodec; }

			//!	\a fake: no device; the words are kept (AvdDevice).
			status_t			Open(bool fake = false);
			void				Close();

			/*!	One NAL unit, without start code or length. Returns an
				error only for what the decoder cannot go on with (a stream
				the hardware does not decode, no memory); a picture that does
				not decode is corrupt and not shown. */
			status_t			PutNal(const uint8* nal, size_t size,
									int64 pts);
			status_t			EndAccessUnit();
			/*!	VP9: a chunk of the stream (a frame, or a superframe of
				several); it shows one picture at most. */
			status_t			PutVp9(const uint8* chunk, size_t size,
									int64 pts);
			//!	The end of the stream: every picture goes out.
			void				Drain();
			//!	Forgets all pictures; decoding starts again at the next
			//	random access point.
			void				Reset();
			void				SetSkipBefore(int64 pts) { fSkipBefore = pts; }

			bool				NextPicture(Picture& picture);
			void				ReleasePicture(const Picture& picture);

			/*!	The picture as planes: luma, then Cb and Cr planes of half
				the stride (\a interleaved false) or one plane of pairs
				(NV12). The chroma follows the last luma row. Eight bits
				(ten and twelve bit pictures rounded); 4:2:0 (4:2:2 and
				4:4:4 pictures: every other chroma row, of 4:4:4 every
				other pair), or with \a keep422 and \a interleaved the
				chroma as it is: NV16, or NV24 with chroma rows twice the
				stride apart. */
			void				CopyPlanes(const Picture& picture,
									uint8* target, uint32 stride,
									bool interleaved, bool keep422 = false);
			/*!	As P010: luma, then the chroma pairs, two bytes a sample,
				the sample in the top bits (eight bit pictures shifted,
				twelve bit ones as P012); 4:2:2 and 4:4:4 pictures as for
				CopyPlanes() (P210, P410 with \a keep422). */
			void				CopyPlanes16(const Picture& picture,
									uint8* target, uint32 stride,
									bool keep422 = false);
			/*!	As B_YCbCr422 (Y0 Cb Y1 Cr) or B_RGB32 (BT.601 below 720
				rows, else BT.709; studio range). */
			void				CopyPacked(const Picture& picture,
									uint8* target, uint32 stride,
									color_space space);

			const char*			Error() const { return fError; }
			uint32				PicturesDecoded() const { return fDecoded; }
			uint32				PicturesFailed() const { return fFailed; }
			bigtime_t			PipeTime() const
									{ return fDevice.PipeTime(); }
			const AvdDevice&	Device() const { return fDevice; }
#ifdef AVD_TEST_HOOKS
			AvdEngine&			Engine() { return fEngine; }
			const AvdFrame*		Frame(const Picture& picture) const
									{ return picture.frame >= 0
										&& (size_t)picture.frame
											< fFrames.size()
										? fFrames[picture.frame] : NULL; }
#endif

private:
			const uint8*		_Row8(const AvdFrame& frame, int plane,
									uint32 row, uint8* scratch,
									bool full = false) const;
			status_t			_Fail(status_t status, const char* format,
									...);
			status_t			_Slice(const uint8* nal, size_t size,
									int64 pts);
			status_t			_StartPicture(const H264Slice& slice,
									int64 pts);
			void				_FinishPicture();
			void				_FinishH264Picture();

			status_t			_PutHevc(const uint8* nal, size_t size,
									int64 pts);
			status_t			_HevcSlice(const uint8* nal, size_t size,
									int64 pts);
			status_t			_StartHevcPicture(const HevcSlice& slice,
									int64 pts);
			void				_FinishHevcPicture();
			status_t			_Vp9Frame(const uint8* data, size_t size,
									int64 pts);
			status_t			_NewFrame(uint32 width, uint32 height,
									uint32 cropLeft, uint32 cropTop,
									int64 pts);
			bool				_IsReference(int32 index) const;
			bool				_IsFree(int32 index) const;
			uint32				_CountWaiting() const;
			uint32				_CountHeld() const;
			bool				_Bump();
			void				_BumpAll();
			void				_DropWaiting();
			void				_Output(int32 index, int64 pts);

			const Codec			fCodec;
			AvdDevice			fDevice;
			AvdEngine			fEngine;
			char				fError[192];
			char				fParseError[160];

			H264State*			fH264;
			H264Slice*			fSlice;		// the slice at hand
			H264Slice*			fFirst;		// of the current picture
			H264Slice*			fPrevious;	// the last one seen
			bool				fHavePrevious;

			HevcState*			fHevc;
			HevcSlice*			fHevcSlice;	// the slice at hand
			HevcSlice*			fHevcFirst;	// of the current picture
			bool				fNoRaslOutput;	// of the last random access
												// point: its RASL pictures
												// cannot be decoded

			Vp9State*			fVp9;
			Vp9Frame*			fVp9Frame;	// the frame at hand
			Vp9Counts*			fVp9Counts;
			int32				fVp9Slots[VP9_REF_SLOTS];	// frames
			int32				fVp9Previous;	// the last frame decoded
			uint32				fVp9FailedInARow;

			std::vector<AvdFrame*> fFrames;
			int32				fCurrent;
			bool				fSkipping;
			bool				fAwaitRandomAccess;
			int64				fSkipBefore;
			uint32				fReorder;
			uint32				fDpbSize;
			struct OutputEntry {
				int32			frame;
				int64			pts;
			};
			std::deque<OutputEntry> fOutput;
			uint32				fDecoded;
			uint32				fFailed;
			std::vector<uint8>	fScratch;	// rows narrowed to eight bits
	mutable	std::vector<uint8>	fChromaRow;	// a 4:4:4 row's every other pair
};


#endif	// AVD_DECODER_H
