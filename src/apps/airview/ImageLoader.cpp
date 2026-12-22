/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ImageLoader.h"

#include <string.h>
#include <sys/stat.h>

#include <algorithm>
#include <new>

#include <Autolock.h>
#include <Bitmap.h>
#include <BitmapStream.h>
#include <Catalog.h>
#include <File.h>
#include <IconUtils.h>
#include <Message.h>
#include <OS.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>

#include "Constants.h"
#include "Filters.h"
#include "Parallel.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "ImageLoader"


static const size_t kMaxImages = 12;
static const int32 kIconSize = 512;


class FileSource : public DataSource {
public:
	FileSource(BFile& file)
		:
		fFile(file)
	{
	}

	virtual bool ReadAt(uint64_t offset, void* buffer, size_t size)
	{
		return fFile.ReadAt(offset, buffer, size) == (ssize_t)size;
	}

	virtual uint64_t Size()
	{
		off_t size;
		return fFile.GetSize(&size) == B_OK ? size : 0;
	}

private:
	BFile&	fFile;
};


// #pragma mark - bitmaps


static bool
uses_alpha(const Raster& raster)
{
	for (int y = 0; y < raster.Height(); y++) {
		const uint32_t* row = raster.Row(y);
		uint32_t all = 0xff000000;
		for (int x = 0; x < raster.Width(); x++)
			all &= row[x];
		if (all != 0xff000000)
			return true;
	}
	return false;
}


RasterRef
raster_from_bitmap(BBitmap* bitmap)
{
	std::shared_ptr<BBitmap> owner(bitmap);
	if (bitmap == NULL || bitmap->InitCheck() != B_OK)
		return RasterRef();
	const int width = bitmap->Bounds().IntegerWidth() + 1;
	const int height = bitmap->Bounds().IntegerHeight() + 1;
	const color_space space = bitmap->ColorSpace();

	if (space == B_RGB32 || space == B_RGBA32) {
		// as it is
		std::shared_ptr<Raster> raster(new(std::nothrow) Raster(width, height,
			bitmap->BytesPerRow() / 4, (uint32_t*)bitmap->Bits(),
			space == B_RGBA32, owner));
		if (raster != NULL && raster->HasAlpha() && !uses_alpha(*raster))
			raster->SetHasAlpha(false);
		return raster;
	}

	MutableRasterRef raster = create_raster(width, height, false);
	if (raster == NULL)
		return raster;
	if (space == B_RGB24 || space == B_RGB24_BIG || space == B_GRAY8) {
		const uint8* bits = (const uint8*)bitmap->Bits();
		const int32 bytesPerRow = bitmap->BytesPerRow();
		parallel_for(height, 32, [&](int from, int to) {
			for (int y = from; y < to; y++) {
				const uint8* in = bits + (size_t)y * bytesPerRow;
				uint32_t* out = raster->Row(y);
				if (space == B_GRAY8) {
					for (int x = 0; x < width; x++)
						out[x] = make_pixel(in[x], in[x], in[x]);
				} else if (space == B_RGB24) {
					for (int x = 0; x < width; x++, in += 3)
						out[x] = make_pixel(in[2], in[1], in[0]);
				} else {
					for (int x = 0; x < width; x++, in += 3)
						out[x] = make_pixel(in[0], in[1], in[2]);
				}
			}
		});
		return raster;
	}

	BBitmap converted(bitmap->Bounds(), B_BITMAP_NO_SERVER_LINK, B_RGBA32);
	if (converted.InitCheck() != B_OK
		|| converted.ImportBits(bitmap) != B_OK)
		return RasterRef();
	raster->SetHasAlpha(true);
	for (int y = 0; y < height; y++) {
		memcpy(raster->Row(y), (const uint8*)converted.Bits()
			+ (size_t)y * converted.BytesPerRow(), (size_t)width * 4);
	}
	if (!uses_alpha(*raster))
		raster->SetHasAlpha(false);
	return raster;
}


BBitmap*
bitmap_from_raster(const Raster& raster)
{
	BBitmap* bitmap = new(std::nothrow) BBitmap(
		BRect(0, 0, raster.Width() - 1, raster.Height() - 1),
		B_BITMAP_NO_SERVER_LINK, raster.HasAlpha() ? B_RGBA32 : B_RGB32);
	if (bitmap == NULL || bitmap->InitCheck() != B_OK) {
		delete bitmap;
		return NULL;
	}
	for (int y = 0; y < raster.Height(); y++) {
		uint32_t* out = (uint32_t*)((uint8*)bitmap->Bits()
			+ (size_t)y * bitmap->BytesPerRow());
		memcpy(out, raster.Row(y), (size_t)raster.Width() * 4);
		if (!raster.HasAlpha()) {
			// some translators look at it all the same
			for (int x = 0; x < raster.Width(); x++)
				out[x] |= 0xff000000;
		}
	}
	return bitmap;
}


// #pragma mark - ImageLoader


ImageLoader::ImageLoader()
	:
	fLock("image loader"),
	fIdleThreads(0),
	fWork(create_sem(0, "image loader work")),
	fStopping(false)
{
	system_info info;
	get_system_info(&info);
	fMaxBytes = info.max_pages * B_PAGE_SIZE / 5;
	fMaxThreads = std::min((int32)info.cpu_count, (int32)3);
}


/*static*/ ImageLoader&
ImageLoader::Default()
{
	static ImageLoader* sLoader = new ImageLoader();
		// never deleted; Stop() ends its threads
	return *sLoader;
}


void
ImageLoader::Load(const entry_ref& ref, int32 page, const BMessenger& target)
{
	_Enqueue(ref, page, &target);
}


void
ImageLoader::Preload(const entry_ref& ref)
{
	_Enqueue(ref, 1, NULL);
}


LoadedImageRef
ImageLoader::Find(const entry_ref& ref, int32 page)
{
	BAutolock _(fLock);
	return _Find(ref, page);
}


void
ImageLoader::Forget(const entry_ref& ref)
{
	BAutolock _(fLock);
	fImages.remove_if([&](const LoadedImageRef& image) {
		return image->ref == ref;
	});
}


void
ImageLoader::Stop()
{
	std::vector<thread_id> threads;
	{
		BAutolock _(fLock);
		fStopping = true;
		fQueue.clear();
		threads = fThreads;
	}
	delete_sem(fWork);
	for (thread_id thread : threads) {
		status_t result;
		wait_for_thread(thread, &result);
	}
}


LoadedImageRef
ImageLoader::_Find(const entry_ref& ref, int32 page)
{
	for (std::list<LoadedImageRef>::iterator i = fImages.begin();
			i != fImages.end(); i++) {
		if ((*i)->page == page && (*i)->ref == ref) {
			fImages.splice(fImages.begin(), fImages, i);
			return fImages.front();
		}
	}
	return LoadedImageRef();
}


void
ImageLoader::_Enqueue(const entry_ref& ref, int32 page,
	const BMessenger* target)
{
	BAutolock _(fLock);
	if (fStopping)
		return;

	LoadedImageRef image = _Find(ref, page);
	if (image != NULL && !image->isPreview) {
		// unless somebody changed the file since
		struct stat stat;
		BEntry entry(&ref);
		if (entry.GetStat(&stat) == B_OK && stat.st_mtime == image->modified
			&& stat.st_size == image->size) {
			if (target != NULL)
				_Notify(ref, page, *target, B_OK, false);
			return;
		}
		fImages.remove(image);
	}

	// somebody else may have asked for it already
	for (const RequestRef& request : fRunning) {
		if (request->page == page && request->ref == ref) {
			if (target != NULL) {
				request->targets.push_back(*target);
				if (image != NULL) {
					// there is a preview by now
					_Notify(ref, page, *target, B_OK, true);
				}
			}
			return;
		}
	}
	RequestRef request;
	for (std::deque<RequestRef>::iterator i = fQueue.begin();
			i != fQueue.end(); i++) {
		if ((*i)->page == page && (*i)->ref == ref) {
			request = *i;
			fQueue.erase(i);
			break;
		}
	}
	if (request == NULL) {
		request.reset(new Request);
		request->ref = ref;
		request->page = page;
	}
	if (target != NULL) {
		// What is wanted now goes first, and what was to be loaded ahead for
		// another image is given up.
		request->targets.push_back(*target);
		fQueue.erase(std::remove_if(fQueue.begin(), fQueue.end(),
			[](const RequestRef& other) { return other->targets.empty(); }),
			fQueue.end());
		fQueue.push_front(request);
	} else
		fQueue.push_back(request);

	if (fIdleThreads == 0 && (int32)fThreads.size() < fMaxThreads) {
		thread_id thread = spawn_thread(&_LoaderEntry, "image loader",
			B_NORMAL_PRIORITY, this);
		if (thread >= 0) {
			fThreads.push_back(thread);
			resume_thread(thread);
		}
	}
	release_sem(fWork);
}


/*static*/ int32
ImageLoader::_LoaderEntry(void* self)
{
	((ImageLoader*)self)->_Work();
	return 0;
}


void
ImageLoader::_Work()
{
	while (true) {
		atomic_add(&fIdleThreads, 1);
		status_t status;
		do {
			status = acquire_sem(fWork);
		} while (status == B_INTERRUPTED);
		atomic_add(&fIdleThreads, -1);
		if (status != B_OK)
			return;

		RequestRef request;
		{
			BAutolock _(fLock);
			if (fStopping)
				return;
			if (fQueue.empty())
				continue;
			request = fQueue.front();
			fQueue.pop_front();
			fRunning.push_back(request);
		}

		LoadedImageRef image;
		status = _LoadImage(request, image);

		Request finished;
		{
			// Nobody can join the request once it is off the list.
			BAutolock _(fLock);
			fRunning.remove(request);
			if (status == B_OK)
				_Store(image);
			finished = *request;
		}
		_Notify(finished, status, false);
	}
}


void
ImageLoader::_Store(const LoadedImageRef& image)
{
	BAutolock _(fLock);
	fImages.remove_if([&](const LoadedImageRef& other) {
		return other->page == image->page && other->ref == image->ref;
	});
	fImages.push_front(image);

	size_t bytes = 0;
	size_t count = 0;
	for (std::list<LoadedImageRef>::iterator i = fImages.begin();
			i != fImages.end(); i++) {
		bytes += (*i)->image->Base()->Bytes() / 3 * 4;
		if (++count > 1 && (count > kMaxImages || bytes > fMaxBytes)) {
			fImages.erase(i, fImages.end());
			break;
		}
	}
}


// Not to be called with the lock held by a loader: the window may wait for it
// while its port is full.
void
ImageLoader::_Notify(const Request& request, status_t status, bool isPreview)
{
	for (const BMessenger& target : request.targets)
		_Notify(request.ref, request.page, target, status, isPreview);
}


/*static*/ void
ImageLoader::_Notify(const entry_ref& ref, int32 page,
	const BMessenger& target, status_t status, bool isPreview)
{
	BMessage message(kMsgImageLoaded);
	message.AddRef("ref", &ref);
	message.AddInt32("page", page);
	message.AddBool("preview", isPreview);
	if (status != B_OK)
		message.AddInt32("error", status);
	target.SendMessage(&message, (BHandler*)NULL, 5000000);
}


static status_t
translate(BPositionIO& data, BMessage& extension, translator_info& info,
	RasterRef& _raster)
{
	BTranslatorRoster* roster = BTranslatorRoster::Default();
	BBitmapStream stream;
	status_t status = roster->Identify(&data, &extension, &info, 0, NULL,
		B_TRANSLATOR_BITMAP);
	if (status != B_OK)
		return status;
	status = roster->Translate(&data, &info, &extension, &stream,
		B_TRANSLATOR_BITMAP);
	if (status != B_OK)
		return status;
	BBitmap* bitmap;
	if (stream.DetachBitmap(&bitmap) != B_OK)
		return B_ERROR;
	_raster = raster_from_bitmap(bitmap);
	return _raster != NULL ? B_OK : B_NO_MEMORY;
}


// Icons have no size of their own, and look best when they are drawn large.
static RasterRef
load_icon(BFile& file)
{
	off_t size;
	char magic[4];
	if (file.GetSize(&size) != B_OK || size < 6 || size > 256 * 1024
		|| file.ReadAt(0, magic, 4) != 4 || memcmp(magic, "ncif", 4) != 0)
		return RasterRef();
	std::vector<uint8> data(size);
	if (file.ReadAt(0, data.data(), size) != size)
		return RasterRef();
	BBitmap* bitmap = new BBitmap(BRect(0, 0, kIconSize - 1, kIconSize - 1),
		B_BITMAP_NO_SERVER_LINK, B_RGBA32);
	if (BIconUtils::GetVectorIcon(data.data(), size, bitmap) != B_OK) {
		delete bitmap;
		return RasterRef();
	}
	return raster_from_bitmap(bitmap);
}


// Sensors have a border of covered pixels. It shows in the developed image if
// the translator doesn't know the camera, and then the colors are wrong, too.
static bool
has_sensor_borders(const Raster& developed, const LoadedImage& preview)
{
	int width = preview.image->Width();
	int height = preview.image->Height();
	return developed.Width() > width * 1.02 && developed.Width() < width * 1.12
		&& developed.Height() > height * 1.02
		&& developed.Height() < height * 1.12;
}


status_t
ImageLoader::_LoadImage(const RequestRef& request, LoadedImageRef& _image)
{
	std::shared_ptr<LoadedImage> image(new LoadedImage);
	image->ref = request->ref;
	image->page = request->page;
	image->pageCount = 1;
	image->isPreview = false;

	BFile file;
	status_t status = file.SetTo(&request->ref, B_READ_ONLY);
	if (status != B_OK)
		return status;
	struct stat stat;
	status = file.GetStat(&stat);
	if (status != B_OK)
		return status;
	image->modified = stat.st_mtime;
	image->size = stat.st_size;

	FileSource source(file);
	if (read_photo_info(source, image->info))
		read_exif_block(source, image->exif);
	LoadedImageRef preview;
	if (request->page == 1)
		preview = _LoadPreview(request, *image, file);

	BMessage extension;
	extension.AddInt32(B_TRANSLATOR_EXT_DOCUMENT_INDEX, request->page);
	BMessenger monitor;
	{
		BAutolock _(fLock);
		if (!request->targets.empty())
			monitor = request->targets[0];
	}
	if (monitor.IsValid()) {
		BMessage progress(kMsgLoadProgress);
		progress.AddRef("ref", &request->ref);
		extension.AddMessenger("/progressMonitor", monitor);
		extension.AddMessage("/progressMessage", &progress);
	}

	translator_info info;
	memset(&info, 0, sizeof(info));
	RasterRef raster = load_icon(file);
	if (raster == NULL) {
		file.Seek(0, SEEK_SET);
		status = translate(file, extension, info, raster);
		if (preview != NULL
			&& (status != B_OK || has_sensor_borders(*raster, *preview))) {
			// a camera that is too new for the translator: its own picture
			// is better
			image->type = B_TRANSLATE("Preview of a raw image");
			image->mimeType = "image/x-vnd.photo-raw";
			image->image = preview->image;
			image->pageCount = 1;
			_image = image;
			return B_OK;
		}
		if (status != B_OK)
			return status;
		image->type = info.name;
		image->mimeType = info.MIME;
		int32 pages;
		if (extension.FindInt32(B_TRANSLATOR_EXT_DOCUMENT_COUNT, &pages)
				== B_OK && pages > 0)
			image->pageCount = pages;
	} else {
		image->type = B_TRANSLATE("Vector icon");
		image->mimeType = "application/x-vnd.haiku-icon";
	}

	image->image.reset(new Pyramid(raster));
	if (!image->image->IsValid())
		return B_NO_MEMORY;
	_image = image;
	return B_OK;
}


// Developing the raw data of a camera takes seconds. Meanwhile the picture
// that the camera itself put into the file is shown.
LoadedImageRef
ImageLoader::_LoadPreview(const RequestRef& request, LoadedImage& image,
	BFile& file)
{
	{
		BAutolock _(fLock);
		if (request->targets.empty())
			return LoadedImageRef();
	}
	if (image.info.previewWidth < 400 || image.size < 1024 * 1024
		|| image.info.previewSize > 128 * 1024 * 1024)
		return LoadedImageRef();
	char magic[2];
	if (file.ReadAt(0, magic, 2) != 2 || magic[0] == (char)0xff)
		return LoadedImageRef();
			// a JPEG file is as fast itself

	std::vector<uint8> data(image.info.previewSize);
	if (file.ReadAt(image.info.previewOffset, data.data(), data.size())
			!= (ssize_t)data.size())
		return LoadedImageRef();
	BMemoryIO stream(data.data(), data.size());
	BMessage extension;
	translator_info info;
	memset(&info, 0, sizeof(info));
	RasterRef raster;
	if (translate(stream, extension, info, raster) != B_OK)
		return LoadedImageRef();

	// Turned like the raw file says, unless the preview knows it itself
	PhotoInfo own;
	MemorySource source(data.data(), data.size());
	if (!read_photo_info(source, own) || own.orientation == 1) {
		int orientation = image.info.orientation;
		if (orientation == 6)
			raster = turn_raster(*raster, kTurnRight);
		else if (orientation == 8)
			raster = turn_raster(*raster, kTurnLeft);
		else if (orientation == 3)
			raster = turn_raster(*raster, kTurnAround);
		if (raster == NULL)
			return LoadedImageRef();
	}

	std::shared_ptr<LoadedImage> preview(new LoadedImage(image));
	preview->isPreview = true;
	preview->image.reset(new Pyramid(raster));
	if (!preview->image->IsValid())
		return LoadedImageRef();
	Request current;
	{
		BAutolock _(fLock);
		_Store(preview);
		current = *request;
	}
	_Notify(current, B_OK, true);
	return preview;
}
