/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef IMAGE_LOADER_H
#define IMAGE_LOADER_H


#include <deque>
#include <list>
#include <memory>
#include <vector>

#include <Entry.h>
#include <GraphicsDefs.h>
#include <Locker.h>
#include <Messenger.h>
#include <String.h>

#include "PhotoInfo.h"
#include "Raster.h"


class BBitmap;
class BFile;


struct LoadedImage {
	entry_ref				ref;
	int32					page;
	int32					pageCount;
	BString					type;
		// for people, "PNG image"
	BString					mimeType;
	PyramidRef				image;
	PhotoInfo				info;
	std::vector<uint8_t>	exif;
		// of a JPEG file, to be written again
	bool					isPreview;
		// what the camera saw, until the raw data is developed
	time_t					modified;
	off_t					size;
		// of the file
};

typedef std::shared_ptr<const LoadedImage> LoadedImageRef;


// Loads images in threads of its own, and keeps the last ones.
class ImageLoader {
public:
	static	ImageLoader&		Default();

			void				Load(const entry_ref& ref, int32 page,
									const BMessenger& target);
									// Sends kMsgImageLoaded with "ref",
									// "page", and "error" if there is one,
									// and kMsgLoadProgress in between.
			void				Preload(const entry_ref& ref);
			LoadedImageRef		Find(const entry_ref& ref, int32 page);
									// after the message came
			void				Forget(const entry_ref& ref);
			void				Stop();

private:
	struct Request {
		entry_ref				ref;
		int32					page;
		std::vector<BMessenger>	targets;
	};
	typedef std::shared_ptr<Request> RequestRef;

								ImageLoader();

	static	int32				_LoaderEntry(void* self);
			void				_Work();
			void				_Enqueue(const entry_ref& ref, int32 page,
									const BMessenger* target);
			status_t			_LoadImage(const RequestRef& request,
									LoadedImageRef& _image);
			LoadedImageRef		_LoadPreview(const RequestRef& request,
									LoadedImage& image, BFile& file);
			void				_Store(const LoadedImageRef& image);
	static	void				_Notify(const Request& request,
									status_t status, bool isPreview);
	static	void				_Notify(const entry_ref& ref, int32 page,
									const BMessenger& target,
									status_t status, bool isPreview);
			LoadedImageRef		_Find(const entry_ref& ref, int32 page);

			BLocker				fLock;
			std::deque<RequestRef> fQueue;
			std::list<RequestRef> fRunning;
			std::list<LoadedImageRef> fImages;
				// the one used last comes first
			std::vector<thread_id> fThreads;
			int32				fIdleThreads;
			sem_id				fWork;
			bool				fStopping;
			size_t				fMaxBytes;
			int32				fMaxThreads;
};


// Takes over the bitmap. NULL when there is not enough memory.
RasterRef raster_from_bitmap(BBitmap* bitmap);
// A bitmap with a copy of the pixels: B_RGBA32, or B_RGB32 without alpha
BBitmap* bitmap_from_raster(const Raster& raster);


#endif	// IMAGE_LOADER_H
