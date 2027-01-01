/*
 * Copyright 2010-2011, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Philippe Houdoin
 */


#include "WebPTranslator.h"

#include <BufferIO.h>
#include <Catalog.h>
#include <Messenger.h>
#include <TranslatorRoster.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <AutoDeleter.h>
#include <TranslatorSizeHint.h>

#include "webp/encode.h"
#include "webp/decode.h"

#include "ConfigView.h"
#include "ImageOrientation.h"
#include "TranslatorSettings.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "WebPTranslator"


class FreeAllocation {
	public:
		FreeAllocation(void* buffer)
			:
			fBuffer(buffer)
		{
		}

		~FreeAllocation()
		{
			free(fBuffer);
		}

	private:
		void*	fBuffer;
};


/*!	The orientation in the EXIF \a data, or 1 (upright) if there is none, or
	if anything is wrong with it.
*/
static int32
exif_orientation(const uint8* data, size_t size)
{
	// as in a JPEG file; it does not belong here, but some programs write it
	if (size >= 6 && memcmp(data, "Exif\0\0", 6) == 0) {
		data += 6;
		size -= 6;
	}
	if (size < 8)
		return 1;

	// a TIFF header, and the directory of the image it leads to
	const bool bigEndian = memcmp(data, "MM\0*", 4) == 0;
	if (!bigEndian && memcmp(data, "II*\0", 4) != 0)
		return 1;

	struct Reader {
		const uint8*	data;
		bool			bigEndian;

		uint32 Short(size_t at) const
		{
			return bigEndian ? data[at] << 8 | data[at + 1]
				: data[at + 1] << 8 | data[at];
		}

		uint32 Long(size_t at) const
		{
			return bigEndian ? Short(at) << 16 | Short(at + 2)
				: Short(at + 2) << 16 | Short(at);
		}
	};
	const Reader reader = { data, bigEndian };

	const uint32 directory = reader.Long(4);
	if (directory > size - 2)
		return 1;
	const uint32 count = min_c(reader.Short(directory),
		(size - 2 - directory) / 12);
	for (uint32 i = 0; i < count; i++) {
		const size_t tag = directory + 2 + i * 12;
		if (reader.Short(tag) != 0x112)
			continue;

		const uint32 type = reader.Short(tag + 2);
		const uint32 orientation = type == 3 ? reader.Short(tag + 8)
			: type == 4 ? reader.Long(tag + 8) : 1;
		return orientation >= 1 && orientation <= 8 ? orientation : 1;
	}
	return 1;
}


/*!	How the picture is stored: libwebp leaves turning it to its user. */
static int32
webp_orientation(const uint8* data, size_t size)
{
	size_t offset = 12;
		// "RIFF", size, "WEBP"
	while (offset < size && size - offset >= 8) {
		const uint8* chunk = data + offset;
		const uint32 chunkSize = chunk[4] | chunk[5] << 8 | chunk[6] << 16
			| (uint32)chunk[7] << 24;
		offset += 8;
		if (memcmp(chunk, "EXIF", 4) == 0) {
			return exif_orientation(data + offset,
				min_c(chunkSize, size - offset));
		}
		if (chunkSize >= size - offset)
			break;
		offset += (size_t)chunkSize + (chunkSize & 1);
	}
	return 1;
}


// The input formats that this translator knows how to read
static const translation_format sInputFormats[] = {
	{
		WEBP_IMAGE_FORMAT,
		B_TRANSLATOR_BITMAP,
		WEBP_IN_QUALITY,
		WEBP_IN_CAPABILITY,
		"image/webp",
		"WebP image"
	},
	{
		B_TRANSLATOR_BITMAP,
		B_TRANSLATOR_BITMAP,
		BITS_IN_QUALITY,
		BITS_IN_CAPABILITY,
		"image/x-be-bitmap",
		"Be Bitmap Format (WebPTranslator)"
	},
};

// The output formats that this translator knows how to write
static const translation_format sOutputFormats[] = {
	{
		WEBP_IMAGE_FORMAT,
		B_TRANSLATOR_BITMAP,
		WEBP_OUT_QUALITY,
		WEBP_OUT_CAPABILITY,
		"image/webp",
		"WebP image"
	},
	{
		B_TRANSLATOR_BITMAP,
		B_TRANSLATOR_BITMAP,
		BITS_OUT_QUALITY,
		BITS_OUT_CAPABILITY,
		"image/x-be-bitmap",
		"Be Bitmap Format (WebPTranslator)"
	},
};

// Default settings for the Translator
static const TranSetting sDefaultSettings[] = {
	{ B_TRANSLATOR_EXT_HEADER_ONLY, TRAN_SETTING_BOOL, false },
	{ B_TRANSLATOR_EXT_DATA_ONLY, TRAN_SETTING_BOOL, false },
	{ WEBP_SETTING_QUALITY, TRAN_SETTING_INT32, 60 },
	{ WEBP_SETTING_PRESET, TRAN_SETTING_INT32, 0 },
	{ WEBP_SETTING_METHOD, TRAN_SETTING_INT32, 2 },
	{ WEBP_SETTING_PREPROCESSING, TRAN_SETTING_BOOL, false },
};

const uint32 kNumInputFormats = sizeof(sInputFormats) /
	sizeof(translation_format);
const uint32 kNumOutputFormats = sizeof(sOutputFormats) /
	sizeof(translation_format);
const uint32 kNumDefaultSettings = sizeof(sDefaultSettings) /
	sizeof(TranSetting);


//	#pragma mark -


WebPTranslator::WebPTranslator()
	:
	BaseTranslator(B_TRANSLATE("WebP images"),
	B_TRANSLATE("WebP image translator"),
	WEBP_TRANSLATOR_VERSION,
	sInputFormats, kNumInputFormats,
	sOutputFormats, kNumOutputFormats,
	"WebPTranslator_Settings", sDefaultSettings, kNumDefaultSettings,
	B_TRANSLATOR_BITMAP, WEBP_IMAGE_FORMAT)
{
}


WebPTranslator::~WebPTranslator()
{
}


status_t
WebPTranslator::DerivedIdentify(BPositionIO* stream,
	const translation_format* format, BMessage* settings,
	translator_info* info, uint32 outType)
{
	if (!outType)
		outType = B_TRANSLATOR_BITMAP;
	if (outType != B_TRANSLATOR_BITMAP)
		return B_NO_TRANSLATOR;

	// Read header and first chunck bytes...
	uint32 buf[64];
	ssize_t size = sizeof(buf);
	size = stream->Read(buf, size);
		// small images are shorter than that
	if (size < 0)
		return size;

	// Check it's a valid WebP format
	if (!WebPGetInfo((const uint8_t*)buf, size, NULL, NULL))
		return B_ILLEGAL_DATA;

	info->type = WEBP_IMAGE_FORMAT;
	info->group = B_TRANSLATOR_BITMAP;
	info->quality = WEBP_IN_QUALITY;
	info->capability = WEBP_IN_CAPABILITY;
	strlcpy(info->name, B_TRANSLATE("WebP image"), sizeof(info->name));
	strcpy(info->MIME, "image/webp");

	return B_OK;
}


status_t
WebPTranslator::DerivedTranslate(BPositionIO* stream,
	const translator_info* info, BMessage* ioExtension, uint32 outType,
	BPositionIO* target, int32 baseType)
{
	if (baseType == 1)
		// if stream is in bits format
		return _TranslateFromBits(stream, ioExtension, outType, target);
	else if (baseType == 0)
		// if stream is NOT in bits format
		return _TranslateFromWebP(stream, ioExtension, outType, target);
	else
		// if BaseTranslator dit not properly identify the data as
		// bits or not bits
		return B_NO_TRANSLATOR;
}


BView*
WebPTranslator::NewConfigView(TranslatorSettings* settings)
{
	return new ConfigView(settings);
}


status_t
WebPTranslator::_TranslateFromBits(BPositionIO* stream, BMessage* ioExtension,
	uint32 outType, BPositionIO* target)
{
	if (!outType)
		outType = WEBP_IMAGE_FORMAT;
	if (outType != WEBP_IMAGE_FORMAT)
		return B_NO_TRANSLATOR;

	TranslatorBitmap bitsHeader;
	status_t status;

	status = identify_bits_header(stream, NULL, &bitsHeader);
	if (status != B_OK)
		return status;

	if (bitsHeader.colors == B_CMAP8) {
		// TODO: support whatever colospace by intermediate colorspace conversion
		printf("Error! Colorspace not supported\n");
		return B_NO_TRANSLATOR;
	}

	int32 bitsBytesPerPixel = 0;
	switch (bitsHeader.colors) {
		case B_RGB32:
		case B_RGB32_BIG:
		case B_RGBA32:
		case B_RGBA32_BIG:
		case B_CMY32:
		case B_CMYA32:
		case B_CMYK32:
			bitsBytesPerPixel = 4;
			break;

		case B_RGB24:
		case B_RGB24_BIG:
		case B_CMY24:
			bitsBytesPerPixel = 3;
			break;

		case B_RGB16:
		case B_RGB16_BIG:
		case B_RGBA15:
		case B_RGBA15_BIG:
		case B_RGB15:
		case B_RGB15_BIG:
			bitsBytesPerPixel = 2;
			break;

		case B_CMAP8:
		case B_GRAY8:
			bitsBytesPerPixel = 1;
			break;

		default:
			return B_ERROR;
	}

	if (bitsBytesPerPixel < 3) {
		// TODO support
		return B_NO_TRANSLATOR;
	}

	WebPPicture picture;
	WebPConfig config;

	if (!WebPPictureInit(&picture) || !WebPConfigInit(&config)) {
		printf("Error! Version mismatch!\n");
		return B_ERROR;
	}

	WebPPreset preset = (WebPPreset)fSettings->SetGetInt32(WEBP_SETTING_PRESET);
	config.quality = (float)fSettings->SetGetInt32(WEBP_SETTING_QUALITY);

	if (!WebPConfigPreset(&config, (WebPPreset)preset, config.quality)) {
		printf("Error! Could initialize configuration with preset.");
		return B_ERROR;
	}

	config.method = fSettings->SetGetInt32(WEBP_SETTING_METHOD);
	config.preprocessing = fSettings->SetGetBool(WEBP_SETTING_PREPROCESSING);

	if (!WebPValidateConfig(&config)) {
		printf("Error! Invalid configuration.\n");
		return B_ERROR;
	}

	picture.width = bitsHeader.bounds.IntegerWidth() + 1;
	picture.height = bitsHeader.bounds.IntegerHeight() + 1;

	int stride = bitsHeader.rowBytes;
	int bitsSize = picture.height * stride;
	uint8* bits = (uint8*)malloc(bitsSize);
	if (bits == NULL)
		return B_NO_MEMORY;

	if (stream->Read(bits, bitsSize) != bitsSize) {
		free(bits);
		return B_IO_ERROR;
	}

	if (!WebPPictureImportBGRA(&picture, bits, stride)) {
		printf("Error! WebPEncode() failed!\n");
		free(bits);
		return B_ERROR;
	}
	free(bits);

	picture.writer = _EncodedWriter;
	picture.custom_ptr = target;
	picture.stats = NULL;

	if (!WebPEncode(&config, &picture)) {
		printf("Error! WebPEncode() failed!\n");
		status = B_NO_TRANSLATOR;
	} else
		status = B_OK;

	WebPPictureFree(&picture);
	return status;
}


status_t
WebPTranslator::_TranslateFromWebP(BPositionIO* stream, BMessage* ioExtension,
	uint32 outType, BPositionIO* target)
{
	if (!outType)
		outType = B_TRANSLATOR_BITMAP;
	if (outType != B_TRANSLATOR_BITMAP)
		return B_NO_TRANSLATOR;

	off_t streamLength = 0;
	stream->GetSize(&streamLength);

	off_t streamSize = stream->Seek(0, SEEK_END);
	stream->Seek(0, SEEK_SET);

	void* streamData = malloc(streamSize);
	if (streamData == NULL)
		return B_NO_MEMORY;

	if (stream->Read(streamData, streamSize) != streamSize) {
		free(streamData);
		return B_IO_ERROR;
	}

	FreeAllocation _(streamData);

	WebPDecoderConfig config;
	if (!WebPInitDecoderConfig(&config))
		return B_ERROR;
	if (WebPGetFeatures((const uint8*)streamData, streamSize, &config.input)
			!= VP8_STATUS_OK)
		return B_ILLEGAL_DATA;

	int width = config.input.width;
	int height = config.input.height;
	config.output.colorspace = MODE_BGRA;

	const int32 sizeHint = BPrivate::translator_size_hint(ioExtension);
	const int32 longerSide = max_c(width, height);
	const int32 orientation = webp_orientation((const uint8*)streamData,
		streamSize);
	// Let libwebp parallelize the loop filter on full-size pictures.
	// Thumbnail requests already run concurrently in Tracker.
	if (sizeHint <= 0)
		config.options.use_threads = 1;
	else if (longerSide > sizeHint) {
		BPrivate::set_translator_full_size(ioExtension,
			orientation > 4 ? height : width, orientation > 4 ? width : height);
		width = max_c(1, (int32)((int64)width * sizeHint / longerSide));
		height = max_c(1, (int32)((int64)height * sizeHint / longerSide));
		config.options.use_scaling = 1;
		config.options.scaled_width = width;
		config.options.scaled_height = height;
	}

	if (WebPDecode((const uint8*)streamData, streamSize, &config)
			!= VP8_STATUS_OK) {
		WebPFreeDecBuffer(&config.output);
		return B_ILLEGAL_DATA;
	}
	CObjectDeleter<WebPDecBuffer, void, WebPFreeDecBuffer>
		outputDeleter(&config.output);
	const uint8* out = config.output.u.RGBA.rgba;

	uint32 dataSize = width * 4 * height;

	MemoryDeleter turnedDeleter;
	if (orientation != 1) {
		uint8* turned = (uint8*)malloc(dataSize);
		if (turned == NULL)
			return B_NO_MEMORY;
		turnedDeleter.SetTo(turned);

		const OrientedLayout layout(width, height, orientation, 4);
		place_rows<uint32>(out, width * 4, width, height,
			turned + layout.offset, layout.xStep, layout.yStep);
		out = turned;
		width = layout.width;
		height = layout.height;
	}

	TranslatorBitmap bitmapHeader;
	bitmapHeader.magic = B_TRANSLATOR_BITMAP;
	bitmapHeader.bounds.Set(0, 0, width - 1, height - 1);
	bitmapHeader.rowBytes = width * 4;
	bitmapHeader.colors = B_RGBA32;
	bitmapHeader.dataSize = width * 4 * height;

	// write out Be's Bitmap header
	swap_data(B_UINT32_TYPE, &bitmapHeader, sizeof(TranslatorBitmap),
		B_SWAP_HOST_TO_BENDIAN);
	ssize_t bytesWritten = target->Write(&bitmapHeader,
		sizeof(TranslatorBitmap));
	if (bytesWritten < B_OK)
		return bytesWritten;

	if ((size_t)bytesWritten != sizeof(TranslatorBitmap))
		return B_IO_ERROR;

	bool headerOnly = false;
	if (ioExtension != NULL)
		ioExtension->FindBool(B_TRANSLATOR_EXT_HEADER_ONLY, &headerOnly);

	if (headerOnly)
		return B_OK;

	// all at once: large images have millions of pixels
	bytesWritten = target->Write(out, dataSize);
	if (bytesWritten < B_OK)
		return bytesWritten;
	if ((uint32)bytesWritten != dataSize)
		return B_IO_ERROR;

	return B_OK;
}


/* static */ int
WebPTranslator::_EncodedWriter(const uint8_t* data, size_t dataSize,
	const WebPPicture* const picture)
{
	BPositionIO* target = (BPositionIO*)picture->custom_ptr;
	return dataSize ? (target->Write(data, dataSize) == (ssize_t)dataSize) : 1;
}


//	#pragma mark -


BTranslator*
make_nth_translator(int32 n, image_id you, uint32 flags, ...)
{
	if (n != 0)
		return NULL;

	return new WebPTranslator();
}
