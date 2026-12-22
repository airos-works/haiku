/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ImageExport.h"

#include <string.h>
#include <sys/stat.h>

#include <algorithm>

#include <Bitmap.h>
#include <BitmapStream.h>
#include <Clipboard.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <fs_attr.h>
#include <Message.h>
#include <Mime.h>
#include <NodeInfo.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>

#include "ImageLoader.h"
#include "PhotoInfo.h"


BString
ExportFormat::Extension() const
{
	if (mimeType == "image/jpeg")
		return "jpg";
	if (mimeType == "image/tiff")
		return "tiff";
	BMimeType type(mimeType.String());
	BMessage extensions;
	const char* extension;
	if (type.GetFileExtensions(&extensions) == B_OK
		&& extensions.FindString("extensions", &extension) == B_OK)
		return BString(extension);
	return BString();
}


std::vector<ExportFormat>
export_formats()
{
	std::vector<ExportFormat> formats;
	std::vector<float> qualities;
	BTranslatorRoster* roster = BTranslatorRoster::Default();
	translator_id* translators;
	int32 count;
	if (roster == NULL
		|| roster->GetAllTranslators(&translators, &count) != B_OK)
		return formats;

	for (int32 i = 0; i < count; i++) {
		const translation_format* inputs;
		int32 inputCount;
		if (roster->GetInputFormats(translators[i], &inputs, &inputCount)
				!= B_OK)
			continue;
		bool takesBitmaps = false;
		for (int32 j = 0; j < inputCount; j++)
			takesBitmaps |= inputs[j].type == B_TRANSLATOR_BITMAP;
		const translation_format* outputs;
		int32 outputCount;
		if (!takesBitmaps || roster->GetOutputFormats(translators[i],
				&outputs, &outputCount) != B_OK)
			continue;

		for (int32 j = 0; j < outputCount; j++) {
			if (outputs[j].group != B_TRANSLATOR_BITMAP
				|| outputs[j].type == B_TRANSLATOR_BITMAP
				|| strncmp(outputs[j].MIME, "image/", 6) != 0)
				continue;
			ExportFormat format;
			format.translator = translators[i];
			format.type = outputs[j].type;
			format.name = outputs[j].name;
			format.mimeType = outputs[j].MIME;
			float quality = outputs[j].quality * outputs[j].capability;

			size_t known = 0;
			while (known < formats.size()
				&& formats[known].mimeType != format.mimeType)
				known++;
			if (known == formats.size()) {
				formats.push_back(format);
				qualities.push_back(quality);
			} else if (quality > qualities[known]) {
				formats[known] = format;
				qualities[known] = quality;
			}
		}
	}
	delete[] translators;
	std::sort(formats.begin(), formats.end(),
		[](const ExportFormat& a, const ExportFormat& b) {
			return a.name.ICompare(b.name) < 0;
		});
	return formats;
}


bool
find_export_format(const char* mimeType, ExportFormat& _format)
{
	for (const ExportFormat& format : export_formats()) {
		if (format.mimeType == mimeType) {
			_format = format;
			return true;
		}
	}
	return false;
}


static bool
format_has_alpha(const ExportFormat& format)
{
	static const char* const kOpaque[] = { "image/jpeg", "image/x-ms-bmp",
		"image/bmp", "image/x-bmp", "image/pcx", "image/x-pcx",
		"image/x-portable-pixmap", "image/x-portable-anymap" };
	for (const char* type : kOpaque) {
		if (format.mimeType == type)
			return false;
	}
	return true;
}


status_t
write_image(const Raster& image, const ExportFormat& format,
	BPositionIO& target, const std::vector<uint8_t>& exif)
{
	BBitmap* bitmap = NULL;
	if (image.HasAlpha() && !format_has_alpha(format)) {
		// What can be seen through becomes white, not whatever color is
		// hidden there.
		MutableRasterRef opaque = create_raster(image.Width(), image.Height(),
			false);
		if (opaque == NULL)
			return B_NO_MEMORY;
		for (int y = 0; y < image.Height(); y++) {
			for (int x = 0; x < image.Width(); x++) {
				opaque->Row(y)[x] = over_premultiplied(
					premultiply(image.Row(y)[x]), 0xffffffff);
			}
		}
		bitmap = bitmap_from_raster(*opaque);
	} else
		bitmap = bitmap_from_raster(image);
	if (bitmap == NULL)
		return B_NO_MEMORY;

	BBitmapStream stream(bitmap);
		// deletes it
	return BTranslatorRoster::Default()->Translate(format.translator, &stream,
		NULL, &target, format.type);
}


static void
copy_attributes(BNode& from, BNode& to)
{
	char name[B_ATTR_NAME_LENGTH];
	from.RewindAttrs();
	while (from.GetNextAttrName(name) == B_OK) {
		// the type is set anew, and thumbnails show the old picture
		if (strcmp(name, "BEOS:TYPE") == 0 || strstr(name, "humbnail") != NULL)
			continue;
		attr_info info;
		if (from.GetAttrInfo(name, &info) != B_OK || info.size < 0
			|| info.size > 16 * 1024 * 1024)
			continue;
		std::vector<uint8> data(info.size);
		if (from.ReadAttr(name, info.type, 0, data.data(), info.size)
				== info.size)
			to.WriteAttr(name, info.type, 0, data.data(), info.size);
	}
}


status_t
save_image(const Raster& image, const ExportFormat& format,
	const entry_ref& target, const std::vector<uint8_t>& exif)
{
	// through links, to the file itself
	BEntry entry(&target, true);
	entry_ref ref;
	if (entry.GetRef(&ref) != B_OK)
		ref = target;

	BMallocIO data;
	data.SetBlockSize(1024 * 1024);
		// or it moves everything every 256 bytes
	status_t status = write_image(image, format, data, exif);
	if (status != B_OK)
		return status;
	const uint8_t* bytes = (const uint8_t*)data.Buffer();
	size_t size = data.BufferLength();
	if (size == 0)
		return B_ERROR;
	std::vector<uint8_t> withExif;
	if (format.mimeType == "image/jpeg" && !exif.empty()) {
		// The picture was turned upright when it was loaded.
		std::vector<uint8_t> block(exif);
		reset_exif_orientation(block);
		withExif.assign(bytes, bytes + size);
		if (insert_exif_block(withExif, block)) {
			bytes = withExif.data();
			size = withExif.size();
		}
	}

	BEntry parent;
	BDirectory directory;
	entry.SetTo(&ref);
	status = entry.GetParent(&directory);
	if (status != B_OK)
		return status;
	BString temporary;
	temporary.SetToFormat(".%.200s.airView", ref.name);
	BFile file;
	status = file.SetTo(&directory, temporary.String(),
		B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (status != B_OK)
		return status;

	ssize_t written = file.Write(bytes, size);
	status = written == (ssize_t)size ? B_OK
		: written < 0 ? (status_t)written : B_DEVICE_FULL;
	if (status == B_OK) {
		BNode old(&ref);
		struct stat stat;
		if (old.InitCheck() == B_OK && old.GetStat(&stat) == B_OK) {
			copy_attributes(old, file);
			file.SetPermissions(stat.st_mode & 07777);
		}
		BNodeInfo(&file).SetType(format.mimeType.String());
		status = file.Sync();
	}
	file.Unset();
	BEntry temporaryEntry(&directory, temporary.String());
	if (status == B_OK)
		status = temporaryEntry.Rename(ref.name, true);
	if (status != B_OK)
		temporaryEntry.Remove();
	else
		save_image_size(ref, image.Width(), image.Height());
	return status;
}


void
save_image_size(const entry_ref& ref, int32 width, int32 height)
{
	BNode node(&ref);
	const char* const names[] = { "Media:Width", "Media:Height" };
	const int32 values[] = { width, height };
	for (int i = 0; i < 2; i++) {
		int32 old;
		if (node.ReadAttr(names[i], B_INT32_TYPE, 0, &old, sizeof(old))
				!= (ssize_t)sizeof(old) || old != values[i]) {
			node.WriteAttr(names[i], B_INT32_TYPE, 0, &values[i],
				sizeof(int32));
		}
	}
}


// #pragma mark - drag and drop, clipboard


void
add_export_types(BMessage& drag, const char* preferredType)
{
	std::vector<ExportFormat> formats = export_formats();
	// the format of the file first: it is what a simple drop gets
	std::stable_partition(formats.begin(), formats.end(),
		[&](const ExportFormat& format) {
			return format.mimeType == preferredType;
		});
	for (const ExportFormat& format : formats) {
		drag.AddString("be:types", format.mimeType);
		drag.AddString("be:filetypes", format.mimeType);
		drag.AddString("be:type_descriptions", format.name);
	}
	drag.AddString("be:types", B_FILE_MIME_TYPE);
}


status_t
answer_drop(BMessage* message, const Raster& image)
{
	const std::vector<uint8_t> noExif;
	entry_ref directory;
	const char* type;
	const char* name;
	ExportFormat format;
	if (message->FindString("be:filetypes", &type) == B_OK
		&& message->FindRef("directory", &directory) == B_OK
		&& message->FindString("name", &name) == B_OK) {
		if (!find_export_format(type, format))
			return B_BAD_TYPE;
		BDirectory folder(&directory);
		BEntry entry(&folder, name);
		entry_ref ref;
		status_t status = entry.GetRef(&ref);
		if (status != B_OK)
			return status;
		return save_image(image, format, ref, noExif);
	}
	if (message->FindString("be:types", &type) != B_OK
		|| !find_export_format(type, format))
		return B_BAD_TYPE;
	BMallocIO data;
	status_t status = write_image(image, format, data, noExif);
	if (status != B_OK)
		return status;
	BMessage reply(B_MIME_DATA);
	reply.AddData(format.mimeType.String(), B_MIME_TYPE, data.Buffer(),
		data.BufferLength());
	return message->SendReply(&reply);
}


status_t
copy_to_clipboard(const Raster& image)
{
	BBitmap* bitmap = bitmap_from_raster(image);
	if (bitmap == NULL)
		return B_NO_MEMORY;
	BMessage archive;
	status_t status = bitmap->Archive(&archive);
	delete bitmap;
	if (status != B_OK)
		return status;
	if (!be_clipboard->Lock())
		return B_ERROR;
	be_clipboard->Clear();
	BMessage* data = be_clipboard->Data();
	if (data != NULL) {
		data->AddMessage("image/bitmap", &archive);
		status = be_clipboard->Commit();
	}
	be_clipboard->Unlock();
	return status;
}
