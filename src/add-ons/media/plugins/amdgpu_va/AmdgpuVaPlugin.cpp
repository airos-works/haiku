/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*	H.264, HEVC, VP9 and AV1 decoding on AMD GPUs: libavcodec parses the
	streams and orders the pictures, VA-API (Mesa's radeonsi driver on
	amdgpu_drm, the GPU's UVD/VCN) decodes them. Decoded pictures are read
	into one VA image kept for the stream, as NV12 or P010, and converted to
	what the caller negotiated with the conversions of H264Output and
	HevcOutput. (A new image for every picture, as av_hwframe_transfer_data()
	makes, costs more than the copy: its memory is new each time.)

	It is installed as "amduvd": airTime and Summit load decoders by name,
	NewDecoder(0) for H.264, NewDecoder(1) for HEVC, NewDecoder(2) for VP9
	(profiles 0 and 2), NewDecoder(3) for AV1 (Main), NewDecoder(4) for
	MPEG-2 and NewDecoder(5) for VC-1, and keep their
	software decoders for what this one refuses. Whether the GPU decodes a
	codec at all is the driver's to say: VCN 1 and later decode VP9, VCN 3
	and later AV1; on older GPUs (the WX 5100's UVD 6) Setup() or the first
	picture fails and the caller decodes in software. libavcodec is linked in
	statically, so that it does not clash with the system's (without VA-API)
	that the applications load themselves.

	A caller can ask for pictures half as wide and high as the stream's
	(NV12, I420 or P010 with half the stream's size in line_width and
	line_count, as airTime does when a film is shown at half its size or
	less): the GPU's video processor then scales each picture before it is
	read, which on a small GPU without a shared cache (Gemini Lake) is what
	takes the time. A 4K HDR10 picture took 33 ms to read and copy on a
	Yoga 11e. If the video processor fails, the pictures are halved here
	(2x2 means). AMDGPU_VA_HALF=0 never halves. */


#include <DecoderPlugin.h>
#include <MediaFormats.h>

#include <OS.h>

#include <dirent.h>
#include <mutex>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
#include <libavutil/pixdesc.h>
}
#include <va/va.h>
#include <va/va_vpp.h>

#if defined(__x86_64__)
#include <emmintrin.h>
#endif

#include "H264Output.h"
#include "HevcOutput.h"


static const color_space kNV12 = (color_space)0x4e563132;
static const color_space kI420 = (color_space)0x49343230;
static const color_space kP010 = (color_space)0x50303130;

// libavcodec's codec numbers (AV_CODEC_ID_*), as the media kit's 'ffmp'
// family names formats
static const int kCodecH264 = 27;
static const int kCodecHevc = 173;
static const int kCodecVP9 = 167;
static const int kCodecAV1 = 226;
static const int kCodecMpeg2 = 2;
static const int kCodecVC1 = 70;

enum VaCodec { kH264 = 0, kHevc = 1, kVP9 = 2, kAV1 = 3, kMpeg2 = 4, kVC1 = 5 };

static const struct {
	int			mediaCodec;
	AVCodecID	codecID;
	const char*	shortName;
	const char*	prettyName;
	bool		tenBit;
} kCodecs[] = {
	{ kCodecH264, AV_CODEC_ID_H264, "amduvd h264",
		"AMD H.264 hardware decoder (VA-API)", false },
	{ kCodecHevc, AV_CODEC_ID_HEVC, "amduvd hevc",
		"AMD HEVC hardware decoder (VA-API)", true },
	{ kCodecVP9, AV_CODEC_ID_VP9, "amduvd vp9",
		"AMD VP9 hardware decoder (VA-API)", true },
	{ kCodecAV1, AV_CODEC_ID_AV1, "amduvd av1",
		"AMD AV1 hardware decoder (VA-API)", true },
	{ kCodecMpeg2, AV_CODEC_ID_MPEG2VIDEO, "amduvd mpeg2",
		"MPEG-2 hardware decoder (VA-API)", false },
	{ kCodecVC1, AV_CODEC_ID_VC1, "amduvd vc1",
		"VC-1 hardware decoder (VA-API)", false },
};


/*!	The render node of the first AMD GPU, "" if there is none. */
static const char*
amd_render_node()
{
	static char sPath[64];
	static bool sDone;
	if (sDone)
		return sPath;
	sDone = true;
	const char* env = getenv("AMDGPU_VA_DEVICE");
	if (env != NULL && env[0] != '\0') {
		strlcpy(sPath, env, sizeof(sPath));
		return sPath;
	}
	DIR* dir = opendir("/dev/dri");
	if (dir == NULL)
		return sPath;
	while (dirent* entry = readdir(dir)) {
		if (strncmp(entry->d_name, "renderD", 7) == 0) {
			snprintf(sPath, sizeof(sPath), "/dev/dri/%s", entry->d_name);
			break;
		}
	}
	closedir(dir);
	return sPath;
}


static enum AVPixelFormat
choose_vaapi(AVCodecContext* context, const enum AVPixelFormat* formats)
{
	for (const enum AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE;
			format++) {
		if (*format == AV_PIX_FMT_VAAPI)
			return *format;
	}
	// no hardware path for this stream (the driver has no profile for it):
	// fail rather than decode in software, the caller has its own software
	// decoder; the decoder says so at once (context->opaque)
	if (context->opaque != NULL)
		*(bool*)context->opaque = true;
	return AV_PIX_FMT_NONE;
}


/*!	Packets or pictures the GPU may refuse in a row before the decoder gives
	up and the caller decodes in software: a damaged file, or pictures that
	refer to ones the stream does not have ("Could not find ref with POC",
	which Intel's iHD answers with an internal decoding error), cost the
	pictures up to the next random access point, as libavcodec's own error
	concealment would show them damaged, instead of the whole film's
	hardware decoding. On the X12 Detachable's share such runs were 60 to 104
	pictures long, and a picture can fail twice (its packet, then reading
	it). airTime gives up on an add-on itself after 150 packets without a
	picture. */
static const int32 kMaxErrors = 300;


class VaDecoder : public Decoder {
public:
								VaDecoder(VaCodec codec);
	virtual						~VaDecoder();

	virtual	void				GetCodecInfo(media_codec_info* info);
	virtual	status_t			Setup(media_format* input, const void* info,
									size_t size);
	virtual	status_t			NegotiateOutputFormat(media_format* output);
	virtual	status_t			SeekedTo(int64 frame, bigtime_t time);
	virtual	status_t			Decode(void* buffer, int64* count,
									media_header* header,
									media_decode_info* info);

private:
			status_t			_Fail(status_t status, const char* reason);
			status_t			_ShareDevice(const char* node);
			void				_Close();
			status_t			_Receive();
			bool				_PrepareImage(uint32 fourcc, int width,
									int height);
			bool				_Scale(VASurfaceID source, bool p010,
									const AVFrame* frame);
			void				_StopScaling();
			void				_HalvePlanes(const uint8* data, bool p010,
									uint8* output);
			bool				_CopyPlanes(const uint8* data, bool p010,
									uint8* output);
			void				_NarrowPlanes(const uint8* data,
									uint8* output);
			bool				_Convert(const AVFrame* frame, uint8* output);

			VaCodec				fCodec;
			status_t			fStatus;
			media_format		fInput;
			int					fStreamWidth;
			int					fStreamHeight;
			int					fWidth;		// of the pictures given out
			int					fHeight;
			bool				fHalf;
			bool				fScaleFailed;
			VAConfigID			fScaleConfig;
			VAContextID			fScaleContext;
			VASurfaceID			fScaleSurface;
			uint32				fScaleFourcc;
			color_space			fSpace;
			HevcOutput::Format	fFormat;
			size_t				fRowBytes;
			bool				fEnded;
			bool				fDrained;
			AVBufferRef*		fDevice;
			AVCodecContext*		fContext;
			AVPacket*			fPacket;
			AVFrame*			fFrame;		// from the decoder (a VA surface)
			VADisplay			fDisplay;
			VAImage				fImage;		// read into, kept for the stream
			bool				fHaveImage;
			bool				fHaveFrame;
			int32				fErrors;	// in a row, see kMaxErrors
			bool				fNoHardware;	// set by choose_vaapi()
			HevcFrame			fPixels;
};


VaDecoder::VaDecoder(VaCodec codec)
	:
	fCodec(codec),
	fStatus(B_NO_INIT),
	fStreamWidth(0),
	fStreamHeight(0),
	fWidth(0),
	fHeight(0),
	fHalf(false),
	fScaleFailed(false),
	fScaleConfig(VA_INVALID_ID),
	fScaleContext(VA_INVALID_ID),
	fScaleSurface(VA_INVALID_SURFACE),
	fScaleFourcc(0),
	fSpace(B_RGB32),
	fFormat(HevcOutput::RGB32),
	fRowBytes(0),
	fEnded(false),
	fDrained(false),
	fDevice(NULL),
	fContext(NULL),
	fPacket(NULL),
	fFrame(NULL),
	fDisplay(NULL),
	fHaveImage(false),
	fHaveFrame(false),
	fErrors(0),
	fNoHardware(false)
{
}


VaDecoder::~VaDecoder()
{
	_Close();
}


void
VaDecoder::_Close()
{
	avcodec_free_context(&fContext);
	if (fHaveImage)
		vaDestroyImage(fDisplay, fImage.image_id);
	fHaveImage = false;
	_StopScaling();
	fDisplay = NULL;
	av_buffer_unref(&fDevice);
	av_packet_free(&fPacket);
	av_frame_free(&fFrame);
	fHaveFrame = false;
}


status_t
VaDecoder::_Fail(status_t status, const char* reason)
{
	fprintf(stderr, "amduvd (VA-API): %s\n", reason);
	_Close();
	fStatus = status;
	return status;
}


void
VaDecoder::GetCodecInfo(media_codec_info* info)
{
	memset(info, 0, sizeof(*info));
	strlcpy(info->short_name, kCodecs[fCodec].shortName,
		sizeof(info->short_name));
	strlcpy(info->pretty_name, kCodecs[fCodec].prettyName,
		sizeof(info->pretty_name));
}


/*!	One VA-API device for the whole program, shared by every decoder and
	kept until it ends. Freeing the last device makes libva close the
	driver, and the Mesa driver keeps worker threads ("frame copy") that
	would be left in unmapped code; programs that open films one after
	another (airTime, the Quick Look panel) then crashed. The device also
	saves opening the driver again for each film.
	Intel's media driver (iHD, Gen 11 and later) is different: in airTime
	the second HEVC film decoded on the shared device failed at its first
	picture ("internal decoding error"), each time, on the ThinkPad X12
	Detachable's Tiger Lake; on a device of its own every film decodes.
	There each decoder makes its own, and the shared one stays, keeping the
	driver loaded. */
static std::mutex sDeviceLock;
static AVBufferRef* sDevice = NULL;
static char sDeviceNode[64];
static bool sOwnDevices;


status_t
VaDecoder::_ShareDevice(const char* node)
{
	std::lock_guard<std::mutex> lock(sDeviceLock);
	if (sDevice == NULL || strcmp(sDeviceNode, node) != 0) {
		AVBufferRef* device = NULL;
		if (av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VAAPI, node,
				NULL, 0) < 0)
			return B_DEVICE_NOT_FOUND;
		// The old one, if any, goes once its last decoder does.
		av_buffer_unref(&sDevice);
		sDevice = device;
		VADisplay display = ((AVVAAPIDeviceContext*)
			((AVHWDeviceContext*)device->data)->hwctx)->display;
		const char* vendor = vaQueryVendorString(display);
		sOwnDevices = vendor != NULL && strstr(vendor, "Intel iHD") != NULL;
		strlcpy(sDeviceNode, node, sizeof(sDeviceNode));
	}
	if (sOwnDevices) {
		if (av_hwdevice_ctx_create(&fDevice, AV_HWDEVICE_TYPE_VAAPI, node,
				NULL, 0) < 0)
			return B_DEVICE_NOT_FOUND;
		return B_OK;
	}
	fDevice = av_buffer_ref(sDevice);
	return fDevice != NULL ? B_OK : B_NO_MEMORY;
}


status_t
VaDecoder::Setup(media_format* input, const void* info, size_t size)
{
	_Close();
	fStatus = B_NO_INIT;
	if (input == NULL || input->type != B_MEDIA_ENCODED_VIDEO)
		return B_NOT_SUPPORTED;
	media_format_description description;
	if (BMediaFormats().GetCodeFor(*input, B_MISC_FORMAT_FAMILY, &description)
			!= B_OK
		|| description.u.misc.file_format != 'ffmp'
		|| description.u.misc.codec != (uint32)kCodecs[fCodec].mediaCodec)
		return B_NOT_SUPPORTED;
	const media_video_display_info& display
		= input->u.encoded_video.output.display;
	if (display.line_width == 0 || display.line_count == 0)
		return B_NOT_SUPPORTED;

	const char* node = amd_render_node();
	if (node[0] == '\0')
		return B_DEVICE_NOT_FOUND;
	if (_ShareDevice(node) != B_OK)
		return _Fail(B_DEVICE_NOT_FOUND, "no VA-API device");
	fDisplay = ((AVVAAPIDeviceContext*)
		((AVHWDeviceContext*)fDevice->data)->hwctx)->display;

	const AVCodec* codec = avcodec_find_decoder(kCodecs[fCodec].codecID);
	fContext = codec != NULL ? avcodec_alloc_context3(codec) : NULL;
	fPacket = av_packet_alloc();
	fFrame = av_frame_alloc();
	if (fContext == NULL || fPacket == NULL || fFrame == NULL)
		return _Fail(B_NO_MEMORY, "no decoder");
	if (info != NULL && size > 0) {
		fContext->extradata = (uint8_t*)av_mallocz(size
			+ AV_INPUT_BUFFER_PADDING_SIZE);
		if (fContext->extradata == NULL)
			return _Fail(B_NO_MEMORY, "no memory for the stream header");
		memcpy(fContext->extradata, info, size);
		fContext->extradata_size = size;
	}
	fContext->width = display.line_width;
	fContext->height = display.line_count;
	fContext->pkt_timebase = (AVRational){ 1, 1000000 };
	fContext->hw_device_ctx = av_buffer_ref(fDevice);
	fContext->get_format = choose_vaapi;
	fNoHardware = false;
	fContext->opaque = &fNoHardware;
	// H.264 Baseline (not Constrained Baseline) has no VA-API profile on
	// Intel's iHD: its streams almost never use what only Baseline has (FMO,
	// ASO, redundant slices), and decode as Constrained Baseline or Main, as
	// mpv and the web browsers decode them
	if (kCodecs[fCodec].codecID == AV_CODEC_ID_H264)
		fContext->hwaccel_flags |= AV_HWACCEL_FLAG_ALLOW_PROFILE_MISMATCH;
	fContext->thread_count = 1;
	if (avcodec_open2(fContext, codec, NULL) < 0)
		return _Fail(B_ERROR, "cannot open the decoder");

	fInput = *input;
	fStreamWidth = fWidth = display.line_width;
	fStreamHeight = fHeight = display.line_count;
	fHalf = fScaleFailed = false;
	fRowBytes = 0;
	fEnded = fDrained = false;
	fErrors = 0;
	fStatus = B_OK;
	return B_OK;
}


status_t
VaDecoder::NegotiateOutputFormat(media_format* output)
{
	if (fStatus != B_OK)
		return fStatus;
	if (output == NULL)
		return B_BAD_VALUE;
	color_space space = output->u.raw_video.display.format;
	HevcOutput::Format format;
	size_t bytesPerPixel;
	if (space == kNV12) {
		format = HevcOutput::NV12;
		bytesPerPixel = 1;
	} else if (space == kI420) {
		format = HevcOutput::I420;
		bytesPerPixel = 1;
	} else if (space == kP010 && kCodecs[fCodec].tenBit) {
		format = HevcOutput::P010;
		bytesPerPixel = 2;
	} else if (space == B_YCbCr422) {
		format = HevcOutput::YCbCr422;
		bytesPerPixel = 2;
	} else if (space == B_RGB32 || space == B_NO_COLOR_SPACE) {
		space = B_RGB32;
		format = HevcOutput::RGB32;
		bytesPerPixel = 4;
	} else
		return B_NOT_SUPPORTED;
	// half the stream's size, if that is what is asked for
	static const bool sNoHalf = getenv("AMDGPU_VA_HALF") != NULL
		&& strcmp(getenv("AMDGPU_VA_HALF"), "0") == 0;
	const media_video_display_info& asked = output->u.raw_video.display;
	int halfWidth = fStreamWidth / 2, halfHeight = fStreamHeight / 2;
	fHalf = !sNoHalf && (format == HevcOutput::NV12
			|| format == HevcOutput::I420 || format == HevcOutput::P010)
		&& halfWidth > 0 && halfHeight > 0
		&& (halfWidth & 1) == 0 && (halfHeight & 1) == 0
		&& asked.line_width == (uint32)halfWidth
		&& asked.line_count == (uint32)halfHeight;
	fWidth = fHalf ? halfWidth : fStreamWidth;
	fHeight = fHalf ? halfHeight : fStreamHeight;
	fSpace = space;
	fFormat = format;
	fRowBytes = fWidth * bytesPerPixel;

	output->Clear();
	output->type = B_MEDIA_RAW_VIDEO;
	output->u.raw_video = fInput.u.encoded_video.output;
	media_raw_video_format& raw = output->u.raw_video;
	raw.interlace = 1;
	raw.first_active = 0;
	raw.last_active = fHeight - 1;
	raw.orientation = B_VIDEO_TOP_LEFT_RIGHT;
	raw.display.format = space;
	raw.display.line_width = fWidth;
	raw.display.line_count = fHeight;
	raw.display.bytes_per_row = fRowBytes;
	raw.display.pixel_offset = 0;
	raw.display.line_offset = 0;
	raw.display.flags = 0;
	return B_OK;
}


status_t
VaDecoder::SeekedTo(int64 frame, bigtime_t time)
{
	if (fStatus != B_OK)
		return fStatus;
	avcodec_flush_buffers(fContext);
	fHaveFrame = false;
	fEnded = fDrained = false;
	fErrors = 0;
	return B_OK;
}


/*!	Takes the next decoded picture, if there is one. */
status_t
VaDecoder::_Receive()
{
	int result = avcodec_receive_frame(fContext, fFrame);
	if (result == AVERROR(EAGAIN))
		return B_OK;
	if (result == AVERROR_EOF) {
		fDrained = true;
		return B_OK;
	}
	if (result < 0) {
		if (fNoHardware)
			return _Fail(B_NOT_SUPPORTED, "the GPU does not decode this stream");
		if (++fErrors > kMaxErrors)
			return _Fail(B_ERROR, "decoding failed");
		return B_OK;
	}
	if (fFrame->format != AV_PIX_FMT_VAAPI) {
		av_frame_unref(fFrame);
		return _Fail(B_NOT_SUPPORTED, "not decoded by the GPU");
	}
	fHaveFrame = true;
	return B_OK;
}


/*!	Separates a row of interleaved chroma (U V U V ...) into its U and V
	samples. */
static void
split_chroma_row(const uint8* source, uint8* u, uint8* v, uint32 pairs)
{
	uint32 i = 0;
#if defined(__x86_64__)
	const __m128i low = _mm_set1_epi16(0x00ff);
	for (; i + 16 <= pairs; i += 16) {
		__m128i a = _mm_loadu_si128((const __m128i*)(source + 2 * i));
		__m128i b = _mm_loadu_si128((const __m128i*)(source + 2 * i + 16));
		_mm_storeu_si128((__m128i*)(u + i), _mm_packus_epi16(
			_mm_and_si128(a, low), _mm_and_si128(b, low)));
		_mm_storeu_si128((__m128i*)(v + i), _mm_packus_epi16(
			_mm_srli_epi16(a, 8), _mm_srli_epi16(b, 8)));
	}
#endif
	for (; i < pairs; i++) {
		u[i] = source[2 * i];
		v[i] = source[2 * i + 1];
	}
}


/*!	Rounds a row of ten-bit samples, in the top bits of 16-bit words (P010),
	to the nearest eight-bit codes, as HevcOutput does (it clamps 1023 to
	255). */
static void
narrow_row(const uint8* source, uint8* target, uint32 count)
{
	uint32 i = 0;
#if defined(__x86_64__)
	const __m128i two = _mm_set1_epi16(2);
	for (; i + 16 <= count; i += 16) {
		__m128i a = _mm_loadu_si128((const __m128i*)(source + 2 * i));
		__m128i b = _mm_loadu_si128((const __m128i*)(source + 2 * i + 16));
		a = _mm_srli_epi16(_mm_add_epi16(_mm_srli_epi16(a, 6), two), 2);
		b = _mm_srli_epi16(_mm_add_epi16(_mm_srli_epi16(b, 6), two), 2);
		_mm_storeu_si128((__m128i*)(target + i), _mm_packus_epi16(a, b));
	}
#endif
	for (; i < count; i++) {
		uint32 sample = (((source[2 * i] | source[2 * i + 1] << 8) >> 6) + 2)
			>> 2;
		target[i] = sample > 255 ? 255 : sample;
	}
}


/*!	A ten-bit picture as eight-bit NV12, straight from the VA image: what
	a caller that cannot take P010 (Summit's compositor) asks for. Through
	HevcOutput's per-sample conversion, a 2160p picture took 30 ms. */
void
VaDecoder::_NarrowPlanes(const uint8* data, uint8* output)
{
	const uint8* luma = data + fImage.offsets[0];
	const uint8* chroma = data + fImage.offsets[1];
	for (int y = 0; y < fHeight; y++) {
		narrow_row(luma + (size_t)y * fImage.pitches[0],
			output + (size_t)y * fWidth, fWidth);
	}
	uint8* planes = output + (size_t)fWidth * fHeight;
	for (int y = 0; y < fHeight / 2; y++) {
		narrow_row(chroma + (size_t)y * fImage.pitches[1],
			planes + (size_t)y * fWidth, fWidth);
	}
}


/*!	The outputs that only rearrange the samples (NV12, I420, P010 of a P010
	picture) are written straight from the VA image, without the copy the
	conversions take their input in. */
bool
VaDecoder::_CopyPlanes(const uint8* data, bool p010, uint8* output)
{
	if (fFormat != HevcOutput::NV12 && fFormat != HevcOutput::I420
		&& !(fFormat == HevcOutput::P010 && p010))
		return false;
	if (p010 && fFormat == HevcOutput::NV12) {
		_NarrowPlanes(data, output);
		return true;
	}
	// A ten-bit picture asked for as I420 is rounded by HevcOutput: copied
	// here, its two-byte samples would fill twice the caller's buffer.
	if (p010 != (fFormat == HevcOutput::P010))
		return false;
	uint32 sampleBytes = p010 ? 2 : 1;
	uint32 rowBytes = fWidth * sampleBytes;
	const uint8* luma = data + fImage.offsets[0];
	const uint8* chroma = data + fImage.offsets[1];
	for (int y = 0; y < fHeight; y++) {
		memcpy(output + (size_t)y * rowBytes,
			luma + (size_t)y * fImage.pitches[0], rowBytes);
	}
	uint8* planes = output + (size_t)rowBytes * fHeight;
	if (fFormat == HevcOutput::I420) {
		uint32 quarter = (fWidth / 2) * (fHeight / 2);
		for (int y = 0; y < fHeight / 2; y++) {
			split_chroma_row(chroma + (size_t)y * fImage.pitches[1],
				planes + (size_t)y * (fWidth / 2),
				planes + quarter + (size_t)y * (fWidth / 2), fWidth / 2);
		}
	} else {
		for (int y = 0; y < fHeight / 2; y++) {
			memcpy(planes + (size_t)y * rowBytes,
				chroma + (size_t)y * fImage.pitches[1], rowBytes);
		}
	}
	return true;
}


/*!	The image the pictures are read into: made for the first picture, again
	when the format or size changes. */
bool
VaDecoder::_PrepareImage(uint32 fourcc, int width, int height)
{
	if (fHaveImage && fImage.format.fourcc == fourcc
		&& fImage.width >= width && fImage.height >= height)
		return true;
	if (fHaveImage)
		vaDestroyImage(fDisplay, fImage.image_id);
	fHaveImage = false;

	int count = vaMaxNumImageFormats(fDisplay);
	if (count <= 0)
		return false;
	VAImageFormat* formats = new(std::nothrow) VAImageFormat[count];
	if (formats == NULL)
		return false;
	VAImageFormat* format = NULL;
	if (vaQueryImageFormats(fDisplay, formats, &count) == VA_STATUS_SUCCESS) {
		for (int i = 0; i < count; i++) {
			if (formats[i].fourcc == fourcc) {
				format = &formats[i];
				break;
			}
		}
	}
	fHaveImage = format != NULL && vaCreateImage(fDisplay, format, width,
		height, &fImage) == VA_STATUS_SUCCESS;
	delete[] formats;
	return fHaveImage;
}


void
VaDecoder::_StopScaling()
{
	if (fScaleContext != VA_INVALID_ID)
		vaDestroyContext(fDisplay, fScaleContext);
	if (fScaleSurface != VA_INVALID_SURFACE)
		vaDestroySurfaces(fDisplay, &fScaleSurface, 1);
	if (fScaleConfig != VA_INVALID_ID)
		vaDestroyConfig(fDisplay, fScaleConfig);
	fScaleContext = VA_INVALID_ID;
	fScaleSurface = VA_INVALID_SURFACE;
	fScaleConfig = VA_INVALID_ID;
	fScaleFourcc = 0;
}


static VAProcColorStandardType
color_standard(const AVFrame* frame, int height)
{
	switch (frame->colorspace) {
		case AVCOL_SPC_BT2020_NCL:
		case AVCOL_SPC_BT2020_CL:
			return VAProcColorStandardBT2020;
		case AVCOL_SPC_BT709:
			return VAProcColorStandardBT709;
		case AVCOL_SPC_BT470BG:
		case AVCOL_SPC_SMPTE170M:
			return VAProcColorStandardBT601;
		default:
			return height >= 720 ? VAProcColorStandardBT709
				: VAProcColorStandardBT601;
	}
}


/*!	Has the GPU's video processor scale the decoded picture to the half size
	given out, into fScaleSurface. The same colour standard and range in and
	out: only the size changes. */
bool
VaDecoder::_Scale(VASurfaceID source, bool p010, const AVFrame* frame)
{
	uint32 fourcc = p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12;
	if (fScaleSurface == VA_INVALID_SURFACE || fScaleFourcc != fourcc) {
		_StopScaling();
		if (vaCreateConfig(fDisplay, VAProfileNone, VAEntrypointVideoProc,
				NULL, 0, &fScaleConfig) != VA_STATUS_SUCCESS) {
			fScaleConfig = VA_INVALID_ID;
			return false;
		}
		VASurfaceAttrib attribute = {};
		attribute.type = VASurfaceAttribPixelFormat;
		attribute.flags = VA_SURFACE_ATTRIB_SETTABLE;
		attribute.value.type = VAGenericValueTypeInteger;
		attribute.value.value.i = fourcc;
		if (vaCreateSurfaces(fDisplay, p010 ? VA_RT_FORMAT_YUV420_10
					: VA_RT_FORMAT_YUV420, fWidth, fHeight, &fScaleSurface, 1,
				&attribute, 1) != VA_STATUS_SUCCESS) {
			fScaleSurface = VA_INVALID_SURFACE;
			return false;
		}
		if (vaCreateContext(fDisplay, fScaleConfig, fWidth, fHeight,
				VA_PROGRESSIVE, &fScaleSurface, 1, &fScaleContext)
					!= VA_STATUS_SUCCESS) {
			fScaleContext = VA_INVALID_ID;
			return false;
		}
		fScaleFourcc = fourcc;
	}

	VARectangle in = { 0, 0, (uint16)fStreamWidth, (uint16)fStreamHeight };
	VARectangle out = { 0, 0, (uint16)fWidth, (uint16)fHeight };
	VAProcPipelineParameterBuffer parameters = {};
	parameters.surface = source;
	parameters.surface_region = &in;
	parameters.output_region = &out;
	parameters.output_background_color = 0xff000000;
	parameters.filter_flags = VA_FRAME_PICTURE | VA_FILTER_SCALING_DEFAULT;
	parameters.surface_color_standard = parameters.output_color_standard
		= color_standard(frame, fStreamHeight);
	uint8 range = frame->color_range == AVCOL_RANGE_JPEG
		? VA_SOURCE_RANGE_FULL : VA_SOURCE_RANGE_REDUCED;
	parameters.input_color_properties.color_range = range;
	parameters.output_color_properties.color_range = range;

	VABufferID buffer;
	if (vaCreateBuffer(fDisplay, fScaleContext,
			VAProcPipelineParameterBufferType, sizeof(parameters), 1,
			&parameters, &buffer) != VA_STATUS_SUCCESS)
		return false;
	bool done = vaBeginPicture(fDisplay, fScaleContext, fScaleSurface)
			== VA_STATUS_SUCCESS
		&& vaRenderPicture(fDisplay, fScaleContext, &buffer, 1)
			== VA_STATUS_SUCCESS
		&& vaEndPicture(fDisplay, fScaleContext) == VA_STATUS_SUCCESS
		&& vaSyncSurface(fDisplay, fScaleSurface) == VA_STATUS_SUCCESS;
	vaDestroyBuffer(fDisplay, buffer);
	return done;
}


/*!	The picture in the VA image, at the stream's size, halved into the
	caller's buffer: each sample the mean of four, as 16 bits (eight-bit
	samples shifted up), then written in the format given out. Only when the
	video processor cannot scale. */
void
VaDecoder::_HalvePlanes(const uint8* data, bool p010, uint8* output)
{
	const bool wideOut = fFormat == HevcOutput::P010;
	const uint32 sampleBytes = wideOut ? 2 : 1;
	auto load = [p010](const uint8* row, int i) -> uint32 {
		return p010 ? ((const uint16*)row)[i] : (uint32)row[i] << 8;
	};
	auto store = [wideOut](uint8* row, int i, uint32 sum) {
		uint32 mean = (sum + 2) >> 2;
		if (wideOut)
			((uint16*)row)[i] = mean & 0xffc0;
		else {
			uint32 narrow = ((mean >> 6) + 2) >> 2;
			row[i] = narrow > 255 ? 255 : narrow;
		}
	};

	const uint8* luma = data + fImage.offsets[0];
	for (int y = 0; y < fHeight; y++) {
		const uint8* a = luma + (size_t)(2 * y) * fImage.pitches[0];
		const uint8* b = a + fImage.pitches[0];
		uint8* row = output + (size_t)y * fWidth * sampleBytes;
		for (int x = 0; x < fWidth; x++) {
			store(row, x, load(a, 2 * x) + load(a, 2 * x + 1)
				+ load(b, 2 * x) + load(b, 2 * x + 1));
		}
	}

	// the chroma rows of the source: fStreamWidth / 2 pairs (U V)
	const uint8* chroma = data + fImage.offsets[1];
	uint8* planes = output + (size_t)fWidth * fHeight * sampleBytes;
	int pairs = fWidth / 2;
	for (int y = 0; y < fHeight / 2; y++) {
		const uint8* a = chroma + (size_t)(2 * y) * fImage.pitches[1];
		const uint8* b = a + fImage.pitches[1];
		for (int x = 0; x < pairs; x++) {
			uint32 u = load(a, 4 * x) + load(a, 4 * x + 2) + load(b, 4 * x)
				+ load(b, 4 * x + 2);
			uint32 v = load(a, 4 * x + 1) + load(a, 4 * x + 3)
				+ load(b, 4 * x + 1) + load(b, 4 * x + 3);
			if (fFormat == HevcOutput::I420) {
				uint8* uPlane = planes + (size_t)y * pairs;
				uint8* vPlane = planes + (size_t)pairs * (fHeight / 2)
					+ (size_t)y * pairs;
				store(uPlane, x, u);
				store(vPlane, x, v);
			} else {
				uint8* row = planes + (size_t)y * fWidth * sampleBytes;
				store(row, 2 * x, u);
				store(row, 2 * x + 1, v);
			}
		}
	}
}


/*!	Reads the VA surface into the stream's image, then converts it into the
	caller's buffer. */
bool
VaDecoder::_Convert(const AVFrame* frame, uint8* output)
{
	static const bool sTiming = getenv("AMDGPU_VA_TIMING") != NULL;
	bigtime_t start = sTiming ? system_time() : 0;
	if (frame->hw_frames_ctx == NULL)
		return false;
	AVPixelFormat softwareFormat
		= ((AVHWFramesContext*)frame->hw_frames_ctx->data)->sw_format;
	bool p010 = softwareFormat == AV_PIX_FMT_P010;
	if (!p010 && softwareFormat != AV_PIX_FMT_NV12)
		return false;
	if (frame->width < fStreamWidth || frame->height < fStreamHeight)
		return false;
	VASurfaceID surface = (VASurfaceID)(uintptr_t)frame->data[3];
	if (vaSyncSurface(fDisplay, surface) != VA_STATUS_SUCCESS)
		return false;
	// what is read: the decoded picture, or the GPU's half of it
	int imageWidth = frame->width, imageHeight = frame->height;
	bool halved = false;
	if (fHalf && !fScaleFailed) {
		if (_Scale(surface, p010, frame)) {
			surface = fScaleSurface;
			imageWidth = fWidth;
			imageHeight = fHeight;
			halved = true;
		} else {
			fprintf(stderr, "amduvd (VA-API): the video processor does not "
				"scale %s pictures, halving them on the processor\n",
				p010 ? "P010" : "NV12");
			_StopScaling();
			fScaleFailed = true;
		}
	}
	if (!_PrepareImage(p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12,
			imageWidth, imageHeight)
		|| vaGetImage(fDisplay, surface, 0, 0, imageWidth, imageHeight,
			fImage.image_id) != VA_STATUS_SUCCESS)
		return false;
	void* data;
	if (vaMapBuffer(fDisplay, fImage.buf, &data) != VA_STATUS_SUCCESS)
		return false;
	bigtime_t transferred = sTiming ? system_time() : 0;

	if (fHalf && !halved) {
		_HalvePlanes((const uint8*)data, p010, output);
		vaUnmapBuffer(fDisplay, fImage.buf);
		return true;
	}

	if (_CopyPlanes((const uint8*)data, p010, output)) {
		vaUnmapBuffer(fDisplay, fImage.buf);
		if (sTiming) {
			static bigtime_t sTransfer, sCopy;
			static int sCount;
			bigtime_t end = system_time();
			sTransfer += transferred - start;
			sCopy += end - transferred;
			if (++sCount == 120) {
				fprintf(stderr, "amduvd (VA-API): %dx%d %s%s, per picture: "
					"transfer %.2f ms, copy %.2f ms\n", fWidth, fHeight,
					p010 ? "P010" : "NV12", halved ? " (scaled by the GPU)"
						: "", sTransfer / 120000.0, sCopy / 120000.0);
				sTransfer = sCopy = 0;
				sCount = 0;
			}
		}
		return true;
	}

	// the layout the conversions take: luma rows, then the
	// interleaved chroma rows, one pitch
	uint32 sampleBytes = p010 ? 2 : 1;
	uint32 pitch = imageWidth * sampleBytes;
	uint32 height = imageHeight;
	try {
		fPixels.pixels.resize((size_t)pitch * height * 3 / 2);
	} catch (const std::bad_alloc&) {
		vaUnmapBuffer(fDisplay, fImage.buf);
		return false;
	}
	const uint8* luma = (const uint8*)data + fImage.offsets[0];
	for (uint32 y = 0; y < height; y++) {
		memcpy(fPixels.pixels.data() + (size_t)y * pitch,
			luma + (size_t)y * fImage.pitches[0], pitch);
	}
	const uint8* imageChroma = (const uint8*)data + fImage.offsets[1];
	uint8* chroma = fPixels.pixels.data() + (size_t)pitch * height;
	for (uint32 y = 0; y < height / 2; y++) {
		memcpy(chroma + (size_t)y * pitch,
			imageChroma + (size_t)y * fImage.pitches[1], pitch);
	}
	vaUnmapBuffer(fDisplay, fImage.buf);
	fPixels.pitch = pitch;
	fPixels.codedHeight = height;
	fPixels.width = fWidth;
	fPixels.height = fHeight;
	fPixels.cropLeft = fPixels.cropTop = 0;
	fPixels.fullRange = frame->color_range == AVCOL_RANGE_JPEG;
	// both use the matrix coefficients of ITU-T H.273
	fPixels.matrix = frame->colorspace != AVCOL_SPC_UNSPECIFIED
		? frame->colorspace : (fStreamHeight >= 720 ? AVCOL_SPC_BT709
			: AVCOL_SPC_SMPTE170M);
	fPixels.p010 = p010;
	fPixels.bitDepth = p010 ? 10 : 8;
	bigtime_t repacked = sTiming ? system_time() : 0;
	bool converted = HevcOutput::Copy(fPixels, fFormat, output,
		HevcOutput::Bytes(fWidth, fHeight, fFormat));
	if (sTiming) {
		static bigtime_t sTransfer, sRepack, sConvert;
		static int sCount;
		bigtime_t end = system_time();
		sTransfer += transferred - start;
		sRepack += repacked - transferred;
		sConvert += end - repacked;
		if (++sCount == 120) {
			fprintf(stderr, "amduvd (VA-API): %dx%d %s, per picture: "
				"transfer %.2f ms, repack %.2f ms, convert %.2f ms\n",
				fWidth, fHeight, p010 ? "P010" : "NV12",
				sTransfer / 120000.0, sRepack / 120000.0,
				sConvert / 120000.0);
			sTransfer = sRepack = sConvert = 0;
			sCount = 0;
		}
	}
	return converted;
}


status_t
VaDecoder::Decode(void* buffer, int64* count, media_header* header,
	media_decode_info* info)
{
	if (count == NULL || header == NULL || buffer == NULL)
		return B_BAD_VALUE;
	*count = 0;
	if (fStatus != B_OK)
		return fStatus;
	if (fRowBytes == 0)
		return B_NO_INIT;

	for (;;) {
		if (fHaveFrame) {
			bigtime_t time = fFrame->best_effort_timestamp != AV_NOPTS_VALUE
				? fFrame->best_effort_timestamp : fFrame->pts;
			bool skip = info != NULL && info->time_to_decode < 0
				&& info->time_to_decode != INT64_MIN
				&& time < -info->time_to_decode;
			if (!skip && !_Convert(fFrame, (uint8*)buffer)) {
				// (a picture the GPU failed to decode cannot be read)
				av_frame_unref(fFrame);
				fHaveFrame = false;
				if (++fErrors > kMaxErrors)
					return _Fail(B_NOT_SUPPORTED, "cannot convert the picture");
				continue;
			}
			fErrors = 0;
			memset(header, 0, sizeof(*header));
			header->type = B_MEDIA_RAW_VIDEO;
			header->start_time = time;
			header->size_used = HevcOutput::Bytes(fWidth, fHeight, fFormat);
			header->u.raw_video.display_line_width = fWidth;
			header->u.raw_video.display_line_count = fHeight;
			header->u.raw_video.bytes_per_row = fRowBytes;
			header->u.raw_video.line_count = fHeight;
			// a picture of two woven fields (H.264, MPEG-2, VC-1), which
			// the caller deinterlaces: the air/OS add-ons' mark for it
			header->u.raw_video.field_sequence
				= (fFrame->flags & AV_FRAME_FLAG_INTERLACED) != 0 ? 2 : 0;
			av_frame_unref(fFrame);
			fHaveFrame = false;
			*count = 1;
			return B_OK;
		}
		if (fDrained)
			return B_LAST_BUFFER_ERROR;

		status_t status = _Receive();
		if (status != B_OK)
			return status;
		if (fHaveFrame || fDrained)
			continue;
		if (fEnded) {
			// the decoder holds pictures back for reordering: they come now
			status = _Receive();
			if (status != B_OK)
				return status;
			if (!fHaveFrame && !fDrained)
				fDrained = true;
			continue;
		}

		const void* chunk = NULL;
		size_t size = 0;
		media_header input = {};
		status = GetNextChunk(&chunk, &size, &input);
		if (status == B_LAST_BUFFER_ERROR) {
			fEnded = true;
			avcodec_send_packet(fContext, NULL);
			continue;
		}
		// interrupted (a seek): keep what is queued until SeekedTo()
		if (status != B_OK)
			return status;
		av_packet_unref(fPacket);
		if (av_new_packet(fPacket, size) < 0)
			return _Fail(B_NO_MEMORY, "no packet");
		memcpy(fPacket->data, chunk, size);
		fPacket->pts = input.start_time;
		fPacket->dts = AV_NOPTS_VALUE;
		int result = avcodec_send_packet(fContext, fPacket);
		if (fNoHardware)
			return _Fail(B_NOT_SUPPORTED, "the GPU does not decode this stream");
		if (result < 0 && result != AVERROR(EAGAIN)
			&& ++fErrors > kMaxErrors) {
			return _Fail(B_BAD_DATA, "the decoder refused a packet");
		}
	}
}


class AmdgpuVaPlugin : public DecoderPlugin {
public:
	virtual Decoder* NewDecoder(uint index)
	{
		if (index > kVC1)
			return NULL;
		return new(std::nothrow) VaDecoder((VaCodec)index);
	}

	virtual status_t GetSupportedFormats(media_format** formats, size_t* count)
	{
		// applications select this add-on by name and keep their own
		// software decoders for what it refuses
		if (formats != NULL)
			*formats = NULL;
		if (count != NULL)
			*count = 0;
		return B_NOT_SUPPORTED;
	}
};


MediaPlugin*
instantiate_plugin()
{
	return new(std::nothrow) AmdgpuVaPlugin();
}
