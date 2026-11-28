/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Clipboard.h"

#include <new>

#include <Autolock.h>

#include <Bitmap.h>
#include <BitmapStream.h>
#include <Clipboard.h>
#include <TranslationUtils.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>

#include <PromisedFiles.h>


static const char* kFromHostField = "vm_agent:from-host";
static const char* kTextType = "text/plain";
static const char* kPNGType = "image/png";
static const char* kBitmapType = "image/bitmap";


class ClipboardLocker {
public:
	ClipboardLocker() : fLocked(be_clipboard->Lock()) {}
	~ClipboardLocker() { if (fLocked) be_clipboard->Unlock(); }
	bool IsLocked() const { return fLocked; }
private:
	bool fLocked;
};


HostClipboard::HostClipboard()
	:
	hasText(false),
	hasImage(false),
	imageType("image/png"),
	hasFiles(false),
	token(0)
{
}


namespace GuestClipboard {


bool
IsFromHost()
{
	ClipboardLocker locker;
	BMessage* data = be_clipboard->Data();
	return data != NULL && data->GetBool(kFromHostField, false);
}


bool
HasText()
{
	ClipboardLocker locker;
	BMessage* data = be_clipboard->Data();
	const void* text;
	ssize_t size;
	return data != NULL && data->FindData(kTextType, B_MIME_TYPE, &text,
		&size) == B_OK && size > 0;
}


status_t
GetText(BString& text)
{
	ClipboardLocker locker;
	BMessage* data = be_clipboard->Data();
	if (data == NULL)
		return B_ERROR;

	const char* string;
	ssize_t size;
	status_t status = data->FindData(kTextType, B_MIME_TYPE,
		(const void**)&string, &size);
	if (status != B_OK)
		return status;

	// some programs include the terminating 0
	while (size > 0 && string[size - 1] == '\0')
		size--;
	text.SetTo(string, size);
	return B_OK;
}


bool
HasImage()
{
	ClipboardLocker locker;
	BMessage* data = be_clipboard->Data();
	return data != NULL && (data->HasData(kPNGType, B_MIME_TYPE)
		|| data->HasMessage(kBitmapType));
}


status_t
GetPNG(BMallocIO& png)
{
	BMessage archive;
	{
		ClipboardLocker locker;
		BMessage* data = be_clipboard->Data();
		if (data == NULL)
			return B_ERROR;

		const void* bytes;
		ssize_t size;
		if (data->FindData(kPNGType, B_MIME_TYPE, &bytes, &size) == B_OK) {
			png.SetSize(0);
			png.Seek(0, SEEK_SET);
			png.Write(bytes, size);
			return B_OK;
		}

		status_t status = data->FindMessage(kBitmapType, &archive);
		if (status != B_OK)
			return status;
	}

	BBitmap* bitmap = new(std::nothrow) BBitmap(&archive);
	if (bitmap == NULL || bitmap->InitCheck() != B_OK) {
		delete bitmap;
		return B_BAD_DATA;
	}

	BBitmapStream stream(bitmap);
	png.SetSize(0);
	png.Seek(0, SEEK_SET);
	status_t status = BTranslatorRoster::Default()->Translate(&stream, NULL,
		NULL, &png, B_PNG_FORMAT);
	// the stream deletes the bitmap
	return status;
}


status_t
Put(const HostClipboard& host)
{
	BMessage archive;
	if (host.hasImage) {
		BMemoryIO input(host.png.Buffer(), host.png.BufferLength());
		BBitmap* bitmap = BTranslationUtils::GetBitmap(&input);
		if (bitmap != NULL) {
			bitmap->Archive(&archive);
			delete bitmap;
		}
	}

	ClipboardLocker locker;
	if (!locker.IsLocked())
		return B_ERROR;

	be_clipboard->Clear();
	BMessage* data = be_clipboard->Data();
	data->AddBool(kFromHostField, true);

	if (host.hasText) {
		data->AddData(kTextType, B_MIME_TYPE, host.text.String(),
			host.text.Length());
	}

	if (host.hasImage) {
		data->AddData(host.imageType.String(), B_MIME_TYPE, host.png.Buffer(),
			host.png.BufferLength());
		if (!archive.IsEmpty())
			data->AddMessage(kBitmapType, &archive);
	}

	if (host.hasFiles) {
		data->AddMessenger(B_PROMISED_FILES_ORIGINATOR, host.originator);
		data->AddInt64(B_PROMISED_FILES_TOKEN, host.token);
		for (int32 i = 0; i < host.fileNames.CountStrings(); i++) {
			data->AddString(B_PROMISED_FILES_NAME, host.fileNames.StringAt(i));
			data->AddBool(B_PROMISED_FILES_FOLDER, false);
		}
	}

	return be_clipboard->Commit();
}


}	// namespace GuestClipboard
