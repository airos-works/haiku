/*
 * Copyright 2021-2022, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Augustin Cavalier <waddlesplash>
 *		John Scipione <jscipione@gmail.com>
 */
#include "Thumbnails.h"

#include <list>
#include <map>
#include <set>
#include <vector>
#include <fs_attr.h>
#include <pthread.h>

#include <Application.h>
#include <Autolock.h>
#include <BitmapStream.h>
#include <Entry.h>
#include <Looper.h>
#include <Messenger.h>
#include <Mime.h>
#include <Node.h>
#include <NodeInfo.h>
#include <Roster.h>
#include <Window.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>
#include <TranslationUtils.h>
#include <TypeConstants.h>
#include <View.h>
#include <Volume.h>

#include <AutoDeleter.h>
#include <JobQueue.h>
#include <QuickLookDefs.h>
#include <TranslatorSizeHint.h>

#include "Attributes.h"
#include "Commands.h"
#include "FolderSizes.h"
#include "FSUtils.h"
#include "TrackerSettings.h"


#ifdef B_XXL_ICON
#	undef B_XXL_ICON
#endif
#define B_XXL_ICON 128


namespace BPrivate {


//	#pragma mark - thumbnail generation


// Each kind of file has its own workers, so that a few large pictures or slow
// documents don't hold up everything else.
enum ThumbnailWorkers {
	SMALLER_FILES_WORKER = 0,
	LARGER_FILES_WORKER,
	QUICK_LOOK_WORKER,

	TOTAL_THUMBNAIL_WORKERS
};
using BSupportKit::BPrivate::JobQueue;

struct ThumbnailQueue {
	JobQueue*	jobs;
	int32		workerCount;
	int32		idleCount;
		// workers that wait for a job
};
static ThumbnailQueue sThumbnailQueues[TOTAL_THUMBNAIL_WORKERS];
static BLocker sThumbnailQueuesLock("thumbnail queues");

static const int32 kMaxImageWorkers = 8;
static const int32 kMaxQuickLookWorkers = 2;
	// they only wait for the quick_look server

// what the workers reading images may use together, and how much that is now
static int64 sImageMemoryLimit;
static int64 sImageMemoryUsed;
static pthread_mutex_t sImageMemoryLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sImageMemoryFreed = PTHREAD_COND_INITIALIZER;

static std::list<GenerateThumbnailJob*> sActiveJobs;
static BLocker sActiveJobsLock;


//	#pragma mark - quitting


// When the program quits, the application object and the connection to the
// app_server go, and then all static objects, while the workers are still
// there. StopThumbnails() ends their work before. Most of it is over soon, but
// decoding a very large picture can take ten seconds. So a worker says when it
// does something for which it needs nothing but the heap (LeavableSection). It
// is not waited for then, and must not come back from there any more.

enum {
	WORKING = 0,
	STOPPING,
		// what is being made is not wanted any more
	LEFT_BEHIND
		// nobody waits for the workers in a LeavableSection any more
};

static const bigtime_t kStopTime = 1000000;
	// for all workers to end
static const bigtime_t kLongestStopTime = 10000000;
	// for those outside of a LeavableSection

static int32 sWorkState = WORKING;
static int32 sWorkingCount;
	// workers that have a job
static int32 sLeavableCount;
	// of them, those in a LeavableSection
static pthread_mutex_t sWorkLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sWorkChanged = PTHREAD_COND_INITIALIZER;
	// these, and the ones for the memory, are never destroyed


static inline bool
IsStopping()
{
	return atomic_get(&sWorkState) != WORKING;
}


/*!	For a worker that was left behind: it ends together with the team. */
static void
WaitForTheEnd()
{
	while (true)
		snooze(B_INFINITE_TIMEOUT);
}


static bool
BeginWork()
{
	pthread_mutex_lock(&sWorkLock);
	const bool working = sWorkState == WORKING;
	if (working)
		sWorkingCount++;
	pthread_mutex_unlock(&sWorkLock);
	return working;
}


static void
EndWork()
{
	pthread_mutex_lock(&sWorkLock);
	sWorkingCount--;
	pthread_cond_broadcast(&sWorkChanged);
	pthread_mutex_unlock(&sWorkLock);
}


static void
EnterLeavableSection()
{
	pthread_mutex_lock(&sWorkLock);
	sLeavableCount++;
	pthread_cond_broadcast(&sWorkChanged);
	pthread_mutex_unlock(&sWorkLock);
}


static void
ExitLeavableSection()
{
	pthread_mutex_lock(&sWorkLock);
	const bool leftBehind = sWorkState == LEFT_BEHIND;
	if (!leftBehind)
		sLeavableCount--;
	pthread_mutex_unlock(&sWorkLock);

	if (leftBehind)
		WaitForTheEnd();
}


class LeavableSection {
public:
	LeavableSection()	{ EnterLeavableSection(); }
	~LeavableSection()	{ ExitLeavableSection(); }
};


/*!	The file a picture is read from. It ends early when the program quits, and
	the translator with it.

	Looking for the translator is quick. It needs the lock of the translator
	roster and static objects of all translators, like their catalogs. So it is
	waited for. The leavable section starts when the chosen translator reads for
	the first time: from then on, it needs only what it has.
*/
class PictureFile : public BFile {
public:
	PictureFile()
		:
		fIsIdentified(false),
		fIsLeavable(false)
	{
	}

	void SetIdentified()
	{
		fIsIdentified = true;
	}

	void EnterSection()
	{
		if (!fIsLeavable) {
			EnterLeavableSection();
			fIsLeavable = true;
		}
	}

	void ExitSection()
	{
		if (fIsLeavable) {
			ExitLeavableSection();
			fIsLeavable = false;
		}
	}

	virtual ssize_t Read(void* buffer, size_t size)
	{
		const ssize_t bytesRead = _GoOn() ? BFile::Read(buffer, size) : 0;
		// from a slow disk or the network, it may have taken long
		return _GoOn() ? bytesRead : 0;
	}

	virtual ssize_t ReadAt(off_t position, void* buffer, size_t size)
	{
		const ssize_t bytesRead
			= _GoOn() ? BFile::ReadAt(position, buffer, size) : 0;
		return _GoOn() ? bytesRead : 0;
	}

private:
	bool _GoOn()
	{
		if (fIsIdentified)
			EnterSection();

		const int32 state = atomic_get(&sWorkState);
		if (state == LEFT_BEHIND && fIsLeavable)
			WaitForTheEnd();
		return state == WORKING;
	}

private:
	bool	fIsIdentified;
	bool	fIsLeavable;
};


/*!	The bitmap a picture is decoded to. */
class PictureStream : public BBitmapStream {
public:
	PictureStream(PictureFile& file)
		:
		fFile(file)
	{
	}

	virtual ssize_t WriteAt(off_t position, const void* data, size_t size)
	{
		if (position >= (off_t)sizeof(TranslatorBitmap) && !IsStopping())
			return BBitmapStream::WriteAt(position, data, size);

		// With the header, the bitmap is made. That needs the app_server.
		fFile.ExitSection();
		const ssize_t written = IsStopping()
			? B_CANCELED : BBitmapStream::WriteAt(position, data, size);
		fFile.EnterSection();
		return written;
	}

private:
	PictureFile&	fFile;
};


/*!	Calls StopThumbnails() when the application object is deleted, after the
	windows are gone.
*/
class ThumbnailStopper : public BLooper {
public:
	ThumbnailStopper()
		:
		BLooper("thumbnail stopper")
	{
	}

	virtual void Quit()
	{
		StopThumbnails();
		BLooper::Quit();
	}
};


/*!	With \a leaveBehind, does not give those in a LeavableSection a moment to
	end what they do.
*/
static void
StopWorkers(bool leaveBehind)
{
	pthread_mutex_lock(&sWorkLock);
	const bool wasWorking = sWorkState == WORKING;
	if (wasWorking)
		atomic_set(&sWorkState, leaveBehind ? LEFT_BEHIND : STOPPING);
	pthread_mutex_unlock(&sWorkLock);
	if (!wasWorking)
		return;

	{
		// Deletes the jobs that wait, and lets the workers that do go
		BAutolock locker(sThumbnailQueuesLock);
		for (int32 i = 0; i < TOTAL_THUMBNAIL_WORKERS; i++) {
			if (sThumbnailQueues[i].jobs != NULL)
				sThumbnailQueues[i].jobs->Close();
		}
	}

	// those that wait for memory
	pthread_mutex_lock(&sImageMemoryLock);
	pthread_cond_broadcast(&sImageMemoryFreed);
	pthread_mutex_unlock(&sImageMemoryLock);

	const bigtime_t start = system_time();
	pthread_mutex_lock(&sWorkLock);
	while (sWorkingCount > 0) {
		const bigtime_t passed = system_time() - start;
		if (passed >= kStopTime)
			atomic_set(&sWorkState, LEFT_BEHIND);
		if ((sWorkState == LEFT_BEHIND && sWorkingCount == sLeavableCount)
			|| passed >= kLongestStopTime)
			break;

		timespec until;
		clock_gettime(CLOCK_REALTIME, &until);
		until.tv_nsec += 50 * 1000 * 1000;
		if (until.tv_nsec >= 1000 * 1000 * 1000) {
			until.tv_nsec -= 1000 * 1000 * 1000;
			until.tv_sec++;
		}
		pthread_cond_timedwait(&sWorkChanged, &sWorkLock, &until);
	}
	pthread_mutex_unlock(&sWorkLock);
}


void
StopThumbnails()
{
	StopWorkers(false);
}


/*!	For programs that end without deleting the application object. No translator
	may go on then, not even to say that its file ended early.
*/
struct StopThumbnailsAtExit {
	~StopThumbnailsAtExit()
	{
		StopWorkers(true);
	}
};


/*!	The translators, that also have static objects, like their catalogs. They
	are deleted before those that existed already when they were loaded. So the
	workers have to be stopped even before that.
*/
static BTranslatorRoster*
LoadedTranslators()
{
	BTranslatorRoster* roster;
	{
		// Once the program calls exit(), the runtime loader does not let any
		// other thread go on that loads an add-on.
		LeavableSection section;
		roster = BTranslatorRoster::Default();
	}
	static StopThumbnailsAtExit sStopThumbnailsAtExit;
	return roster;
}


//	#pragma mark -


static BRect
ThumbBounds(BBitmap* icon, float aspectRatio)
{
	BRect thumbBounds;

	if ((icon->Bounds().Width() / icon->Bounds().Height()) == aspectRatio)
		return icon->Bounds();

	if (aspectRatio > 1) {
		// wide
		thumbBounds = BRect(0, 0, icon->Bounds().IntegerWidth() - 1,
			floorf((icon->Bounds().IntegerHeight() - 1) / aspectRatio));
		thumbBounds.OffsetBySelf(0, floorf((icon->Bounds().IntegerHeight()
			- thumbBounds.IntegerHeight()) / 2.0f));
	} else if (aspectRatio < 1) {
		// tall
		thumbBounds = BRect(0, 0, floorf((icon->Bounds().IntegerWidth() - 1)
			* aspectRatio), icon->Bounds().IntegerHeight() - 1);
		thumbBounds.OffsetBySelf(floorf((icon->Bounds().IntegerWidth()
			- thumbBounds.IntegerWidth()) / 2.0f), 0);
	} else {
		// square
		thumbBounds = icon->Bounds();
	}

	return thumbBounds;
}


static status_t
ScaleBitmap(BBitmap* source, BBitmap& dest, BRect bounds, color_space colorSpace)
{
	dest = BBitmap(bounds, colorSpace, true);
	BView view(dest.Bounds(), "", B_FOLLOW_NONE, B_WILL_DRAW);
	dest.AddChild(&view);
	if (view.LockLooper()) {
		// fill with transparent
		view.SetLowColor(B_TRANSPARENT_COLOR);
		view.FillRect(view.Bounds(), B_SOLID_LOW);
		// draw bitmap
		view.SetDrawingMode(B_OP_ALPHA);
		view.SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
		view.DrawBitmap(source, source->Bounds(),
			ThumbBounds(&dest, source->Bounds().Width()
				/ source->Bounds().Height()),
			B_FILTER_BITMAP_BILINEAR);
		view.Sync();
		view.UnlockLooper();
	}
	dest.RemoveChild(&view);
	return B_OK;
}


static status_t
ScaleBitmap(BBitmap* source, BBitmap& dest, BSize size, color_space colorSpace)
{
	return ScaleBitmap(source, dest, BRect(BPoint(0, 0), size), colorSpace);
}


// Where an icon that waits for its thumbnail is drawn.
struct ThumbnailPlace {
	BMessenger	view;
	BRect		frame;
};


class GenerateThumbnailJob : public BSupportKit::BJob {
public:
	GenerateThumbnailJob(Model* model, BSize requestedSize,
			color_space colorSpace)
		: BJob("GenerateThumbnail"),
		  fMimeType(model->MimeType()),
		  fRef(*model->EntryRef()),
		  fNodeRef(*model->NodeRef()),
		  fRequestedSize(requestedSize),
		  fColorSpace(colorSpace),
		  fPlacesChanged(0),
		  fDropped(false)
	{
		// The file is opened when the job runs, not here: jobs wait in the
		// queue, a folder full of documents queues hundreds of them, and
		// each would hold one of Tracker's 512 file descriptors.
		BAutolock lock(sActiveJobsLock);
		sActiveJobs.push_back(this);
	}
	virtual ~GenerateThumbnailJob()
	{
		BAutolock lock(sActiveJobsLock);
		sActiveJobs.remove(this);
	}

	virtual status_t Execute();

			// with sActiveJobsLock held
			void AddPlace(BView* view, BPoint where);
			bool IsDropped() const { return fDropped; }
private:
			bool IsWanted();

public:
	const BString fMimeType;
	const entry_ref fRef;
	const node_ref fNodeRef;
	const BSize fRequestedSize;
	const color_space fColorSpace;

private:
	// guarded by sActiveJobsLock
	std::vector<ThumbnailPlace> fPlaces;
		// empty when it was only asked for without a place (to preload an
		// icon, a hit test)
	uint32 fPlacesChanged;
	bool fDropped;
		// found not to be wanted; a new request makes a new job
};


// Types nothing makes a thumbnail of, as the quick_look server said; not
// asked again until Tracker restarts.
static std::set<BString> sNoThumbnailTypes;
static BLocker sNoThumbnailTypesLock("no thumbnail types");

// Files whose thumbnail could not be made, with their modification time
// then: until they change, their type's icon is shown instead of asking
// again at every redraw.
struct FailedThumbnail {
	time_t	modified;
	bool	ownIcon;
		// the file has an icon of its own, drawn instead
};
static std::map<std::pair<dev_t, ino_t>, FailedThumbnail> sFailedNodes;


static bool
ThumbnailFailedBefore(const node_ref& node, time_t modified,
	bool* _ownIcon = NULL)
{
	BAutolock locker(sNoThumbnailTypesLock);
	std::map<std::pair<dev_t, ino_t>, FailedThumbnail>::iterator found
		= sFailedNodes.find(std::make_pair(node.device, node.node));
	if (found == sFailedNodes.end())
		return false;
	if (found->second.modified != modified) {
		// changed since: worth another try
		sFailedNodes.erase(found);
		return false;
	}
	if (_ownIcon != NULL)
		*_ownIcon = found->second.ownIcon;
	return true;
}


static void
RememberFailure(BNode& node, const node_ref& nodeRef)
{
	FailedThumbnail failed;
	failed.modified = 0;
	node.GetModificationTime(&failed.modified);
	attr_info info;
	failed.ownIcon = node.GetAttrInfo(kAttrIcon, &info) == B_OK
		|| node.GetAttrInfo(kAttrMiniIcon, &info) == B_OK
		|| node.GetAttrInfo(kAttrLargeIcon, &info) == B_OK;

	BAutolock locker(sNoThumbnailTypesLock);
	sFailedNodes[std::make_pair(nodeRef.device, nodeRef.node)] = failed;
}


void
GenerateThumbnailJob::AddPlace(BView* view, BPoint where)
{
	if (view == NULL)
		return;

	fPlacesChanged++;
	ThumbnailPlace place;
	place.view = BMessenger(view);
	place.frame = BRect(where, where + BPoint(fRequestedSize.width,
		fRequestedSize.height));
	for (size_t i = 0; i < fPlaces.size(); i++) {
		if (fPlaces[i].view == place.view) {
			// drawn there again, maybe somewhere else
			fPlaces[i].frame = place.frame;
			return;
		}
	}
	fPlaces.push_back(place);
}


bool
GenerateThumbnailJob::IsWanted()
{
	// A folder paged through quickly queues a job for every icon that was
	// on screen for a moment; only those still in view are worth the time
	// (a document waits for the quick_look server, a picture is read
	// whole). One that is dropped is asked for again when it is drawn.
	std::vector<ThumbnailPlace> places;
	uint32 placesChanged;
	{
		BAutolock locker(sActiveJobsLock);
		if (fPlaces.empty())
			return true;
		places = fPlaces;
		placesChanged = fPlacesChanged;
	}

	for (size_t i = 0; i < places.size(); i++) {
		status_t status = places[i].view.LockTargetWithTimeout(50000);
		if (status == B_TIMED_OUT || status == B_WOULD_BLOCK) {
			// the window is busy: do not hold the job up to find out
			return true;
		}
		if (status != B_OK)
			continue;

		BLooper* looper = NULL;
		BView* view = dynamic_cast<BView*>(places[i].view.Target(&looper));
		bool visible = view != NULL && view->Window() != NULL
			&& view->Bounds().Intersects(places[i].frame);
		looper->Unlock();
		if (visible)
			return true;
	}

	BAutolock locker(sActiveJobsLock);
	if (fPlacesChanged != placesChanged) {
		// drawn again meanwhile
		return true;
	}
	fDropped = true;
	return false;
}


static bool
IsImageType(const char* type)
{
	return type != NULL && BString(type).IStartsWith("image");
}


/*!	The memory libjpeg needs for the coefficients of the whole picture, if it
	comes in several scans (progressive), or 0. Otherwise it reads the picture
	row by row.
*/
static uint64
JPEGCoefficientMemory(BFile& file)
{
	off_t offset = 2;
	uint64 samples = 0;
	uint8 componentCount = 0;
	bool progressive = false;

	// the segments up to the first scan; photos have a few dozen at most
	for (int32 i = 0; i < 256; i++) {
		uint8 data[32];
		const ssize_t size = file.ReadAt(offset, data, sizeof(data));
		if (size < 10 || data[0] != 0xff)
			return 0;

		const uint8 marker = data[1];
		if (marker == 0xff) {
			// fill byte
			offset++;
			continue;
		}
		if (marker == 0xda) {
			// start of scan
			return progressive || data[4] < componentCount
				? samples * sizeof(int16) : 0;
		}
		if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4
			&& marker != 0xc8 && marker != 0xcc) {
			// start of frame
			progressive = (marker & 3) == 2;
			componentCount = data[9];
			uint32 maxX = 1;
			uint32 maxY = 1;
			uint32 sum = 0;
			for (int32 c = 0; c < componentCount && 11 + 3 * c < size; c++) {
				const uint32 samplingX = data[11 + 3 * c] >> 4;
				const uint32 samplingY = data[11 + 3 * c] & 0xf;
				maxX = max_c(maxX, samplingX);
				maxY = max_c(maxY, samplingY);
				sum += samplingX * samplingY;
			}
			samples = (uint64)(data[5] << 8 | data[6])
				* (data[7] << 8 | data[8]) * sum / (maxX * maxY);
		}
		offset += 2 + (data[2] << 8 | data[3]);
	}
	return 0;
}


/*!	The number of pixels in the first image of a TIFF file, or 0. */
static uint64
TIFFPixels(BFile& file, const uint8* header)
{
	const bool bigEndian = header[0] == 'M';
	auto read16 = [=](const uint8* data) -> uint32 {
		return bigEndian ? data[0] << 8 | data[1] : data[1] << 8 | data[0];
	};
	auto read32 = [=](const uint8* data) -> uint32 {
		return bigEndian ? read16(data) << 16 | read16(data + 2)
			: read16(data + 2) << 16 | read16(data);
	};

	// The entries are sorted, and only two may come before the size.
	uint8 directory[2 + 4 * 12];
	if (file.ReadAt(read32(header + 4), directory, sizeof(directory))
			!= (ssize_t)sizeof(directory))
		return 0;

	uint64 width = 0;
	uint64 height = 0;
	for (int32 i = 0; i < 4 && i < (int32)read16(directory); i++) {
		const uint8* entry = directory + 2 + i * 12;
		const uint32 tag = read16(entry);
		const uint32 value = read16(entry + 2) == 3
			? read16(entry + 8) : read32(entry + 8);
		if (tag == 256)
			width = value;
		else if (tag == 257)
			height = value;
	}
	return width * height;
}


/*!	About how much memory reading the image takes.

	Many formats pack an even area so well that the size of the file says
	nothing: a scanned page of 35 megapixels may take 50 kB. Their translators
	need room for all pixels, whose number is near the start of the file.
*/
static int64
ImageMemoryNeeded(BFile& file)
{
	off_t fileSize = 0;
	file.GetSize(&fileSize);
	const int64 kMost = (int64)1 << 40;

	// a JPEG photo takes up to 16 bytes for one in the file
	int64 needed = min_c(max_c((int64)fileSize, 0), kMost) * 16;

	uint8 header[4096];
	const ssize_t size = file.ReadAt(0, header, sizeof(header));
	uint64 pixels = 0;
	uint32 dimensions[2];
	if (size >= 24 && memcmp(header, "\x89PNG\r\n\x1a\n", 8) == 0) {
		// The translator makes it smaller while it reads it, and has neither
		// the file nor the picture in memory. But it can't make it smaller than
		// this, with 16 bytes for each pixel if it is interlaced, and 4 in the
		// bitmap.
		memcpy(dimensions, header + 16, sizeof(dimensions));
		pixels = (uint64)B_BENDIAN_TO_HOST_INT32(dimensions[0])
			* B_BENDIAN_TO_HOST_INT32(dimensions[1]);
		return min_c(pixels / (128 * 128), (uint64)kMost) * 20;
	} else if (size >= 30 && memcmp(header, "RIFF", 4) == 0
		&& memcmp(header + 8, "WEBP", 4) == 0) {
		uint32 width = 0;
		uint32 height = 0;
		if (memcmp(header + 12, "VP8X", 4) == 0) {
			width = (header[24] | header[25] << 8 | header[26] << 16) + 1;
			height = (header[27] | header[28] << 8 | header[29] << 16) + 1;
		} else if (memcmp(header + 12, "VP8L", 4) == 0) {
			width = (header[21] | (header[22] & 0x3f) << 8) + 1;
			height = (header[22] >> 6 | header[23] << 2
				| (header[24] & 0xf) << 10) + 1;
		} else {
			width = header[26] | (header[27] & 0x3f) << 8;
			height = header[28] | (header[29] & 0x3f) << 8;
		}
		pixels = (uint64)width * height;
	} else if (size >= 10 && memcmp(header, "GIF8", 4) == 0) {
		pixels = (uint64)(header[6] | header[7] << 8)
			* (header[8] | header[9] << 8);
	} else if (size >= 26 && memcmp(header, "BM", 2) == 0) {
		memcpy(dimensions, header + 18, sizeof(dimensions));
		pixels = (uint64)B_LENDIAN_TO_HOST_INT32(dimensions[0])
			* llabs((int32)B_LENDIAN_TO_HOST_INT32(dimensions[1]));
			// from bottom to top if negative
	} else if (size >= 8 && (memcmp(header, "II*\0", 4) == 0
			|| memcmp(header, "MM\0*", 4) == 0)) {
		pixels = TIFFPixels(file, header);
	} else if (size >= 4 && memcmp(header, "\xff\xd8\xff", 3) == 0) {
		needed = max_c(needed,
			(int64)min_c(JPEGCoefficientMemory(file), (uint64)kMost));
	} else if (size >= 12 && memcmp(header + 4, "ftyp", 4) == 0) {
		// AVIF, HEIF: the largest of the image size boxes
		for (ssize_t i = 12; i + 16 <= size; i++) {
			if (memcmp(header + i, "ispe", 4) != 0)
				continue;
			memcpy(dimensions, header + i + 8, sizeof(dimensions));
			pixels = max_c(pixels,
				(uint64)B_BENDIAN_TO_HOST_INT32(dimensions[0])
					* B_BENDIAN_TO_HOST_INT32(dimensions[1]));
		}
	}

	// the bitmap, or what the decoder has in its place
	return max_c(needed, (int64)min_c(pixels, (uint64)kMost) * 4);
}


/*!	Waits until there is memory for decoding one more image, as long as the
	object exists. An image that needs more than the limit is read when no
	other is.
*/
class ImageMemoryReservation {
public:
	ImageMemoryReservation(BFile& file)
	{
		int64 needed;
		{
			LeavableSection section;
			needed = ImageMemoryNeeded(file);
		}

		pthread_mutex_lock(&sImageMemoryLock);
		if (sImageMemoryLimit == 0) {
			system_info info;
			get_system_info(&info);
			sImageMemoryLimit = (int64)info.max_pages * B_PAGE_SIZE / 4;
		}

		const int64 kLeast = 32 * 1024 * 1024;
		fSize = min_c(max_c(needed, kLeast), sImageMemoryLimit);
		while (sImageMemoryUsed > 0
			&& sImageMemoryUsed + fSize > sImageMemoryLimit && !IsStopping())
			pthread_cond_wait(&sImageMemoryFreed, &sImageMemoryLock);
		sImageMemoryUsed += fSize;
		pthread_mutex_unlock(&sImageMemoryLock);
	}

	~ImageMemoryReservation()
	{
		pthread_mutex_lock(&sImageMemoryLock);
		sImageMemoryUsed -= fSize;
		pthread_cond_broadcast(&sImageMemoryFreed);
		pthread_mutex_unlock(&sImageMemoryLock);
	}

private:
	int64	fSize;
};


static BBitmap*
ThumbnailFromQuickLook(const entry_ref& ref, const char* mimeType, int32 size)
{
	// videos, documents and the like: the Quick Look add-ons draw them, in
	// the quick_look server, so their code never runs in Tracker
	BMessage reply;
	{
		LeavableSection section;

		BMessenger server(B_QUICK_LOOK_SIGNATURE);
		if (!server.IsValid()) {
			// started on demand; give it a moment to be there
			be_roster->Launch(B_QUICK_LOOK_SIGNATURE);
			for (int32 i = 0; i < 20 && !server.IsValid() && !IsStopping();
					i++) {
				snooze(100000);
				server = BMessenger(B_QUICK_LOOK_SIGNATURE);
			}
			if (!server.IsValid())
				return NULL;
		}

		BMessage request(kMsgQuickLookThumbnail);
		request.AddRef("ref", &ref);
		request.AddInt32("size", size);
		if (server.SendMessage(&request, &reply, 5000000, 60000000) != B_OK)
			return NULL;
	}
	if (IsStopping())
		return NULL;

	BMessage archive;
	if (reply.FindMessage("bitmap", &archive) == B_OK) {
		BBitmap* bitmap = new BBitmap(&archive);
		if (bitmap->InitCheck() == B_OK)
			return bitmap;
		delete bitmap;
		return NULL;
	}

	if (reply.GetInt32("error", B_ERROR) == B_NOT_SUPPORTED) {
		BAutolock locker(sNoThumbnailTypesLock);
		sNoThumbnailTypes.insert(BString(mimeType));
	}
	return NULL;
}


status_t
GenerateThumbnailJob::Execute()
{
	if (!IsWanted())
		return B_CANCELED;

	PictureFile file;
	node_ref node;
	status_t status;
	{
		LeavableSection section;
		status = file.SetTo(&fRef, B_READ_ONLY);
		if (status == B_OK)
			status = file.GetNodeRef(&node);
	}
	if (status != B_OK)
		return status;
	if (node != fNodeRef) {
		// moved away, or replaced by another file of the name
		return B_ENTRY_NOT_FOUND;
	}

	BBitmap* image = NULL;
	int32 fullWidth = 0;
	int32 fullHeight = 0;
	bool isImage = IsImageType(fMimeType);
	ObjectDeleter<ImageMemoryReservation> reservationDeleter;
		// until the bitmap is gone, too
	if (isImage) {
		reservationDeleter.SetTo(new ImageMemoryReservation(file));
		if (IsStopping() || !IsWanted()) {
			// the window was closed while other pictures had the memory
			return B_CANCELED;
		}

		// A large photo need not be decoded at its full size. Twice the size of
		// the thumbnail, as scaling a bitmap down by more than that would leave
		// out pixels.
		BMessage options;
		options.AddInt32(B_TRANSLATOR_EXT_SIZE_HINT, 2 * B_XXL_ICON);

		PictureStream imageStream(file);
		BTranslatorRoster* roster = LoadedTranslators();
		translator_info info;
		status = roster->Identify(&file, &options, &info, 0, fMimeType,
			B_TRANSLATOR_BITMAP);
		if (status == B_OK) {
			file.SetIdentified();
			status = roster->Translate(&file, &info, &options, &imageStream,
				B_TRANSLATOR_BITMAP);
			file.ExitSection();
		}
		if (IsStopping()) {
			// the picture may not be complete
			return B_CANCELED;
		}
		if (status != B_OK) {
			// not a picture after all, or a damaged one: do not read it
			// again for every redraw
			RememberFailure(file, fNodeRef);
			return status;
		}

		status = imageStream.DetachBitmap(&image);
		if (status != B_OK)
			return status;

		if (options.FindInt32(B_TRANSLATOR_EXT_FULL_WIDTH, &fullWidth) != B_OK
			|| options.FindInt32(B_TRANSLATOR_EXT_FULL_HEIGHT, &fullHeight)
				!= B_OK) {
			fullWidth = image->Bounds().IntegerWidth() + 1;
			fullHeight = image->Bounds().IntegerHeight() + 1;
		}
	} else {
		image = ThumbnailFromQuickLook(fRef, fMimeType, B_XXL_ICON);
		if (IsStopping()) {
			delete image;
			return B_CANCELED;
		}
		if (image == NULL) {
			RememberFailure(file, fNodeRef);
			// draw the type's icon instead
			BMessage message(kUpdateThumbnail);
			if (message.AddNodeRef("noderef", &fNodeRef) == B_OK)
				be_app->PostMessage(&message);
			return B_NOT_SUPPORTED;
		}
	}

	// we have translated the image file into a BBitmap

	// write values to attributes
	bool thumbnailWritten = false;
	bool canWrite = true;
	if (isImage) {
		// the picture's size, for a column; not for a page or a frame
		const size_t written = file.WriteAttr("Media:Width", B_INT32_TYPE,
			0, &fullWidth, sizeof(int32));
		canWrite = written == sizeof(int32);
		if (canWrite) {
			file.WriteAttr("Media:Height", B_INT32_TYPE, 0, &fullHeight,
				sizeof(int32));
		}
	}
	if (canWrite) {

		// convert image into a 128x128 WebP image and stash it
		BBitmap thumb(NULL, false);
		ScaleBitmap(image, thumb, B_XXL_ICON, fColorSpace);

		BBitmap* thumbPointer = &thumb;
		BBitmapStream thumbStream(thumbPointer);
		BMallocIO stream;
		status_t translated = LoadedTranslators()->Translate(
			&thumbStream, NULL, NULL, &stream, B_WEBP_FORMAT);
		// the stream must never delete the bitmap, which lives on the stack,
		// also when there is no WebP translator
		if (thumbStream.DetachBitmap(&thumbPointer) == B_OK
				&& translated == B_OK) {
			// write thumbnail creation time into an attribute; first: a
			// window redraws the icon when it is told that the thumbnail
			// was written, and the thumbnail counts only with its time
			int64_t created = real_time_clock();
			file.WriteAttr(kAttrThumbnailCreationTime, B_TIME_TYPE,
				0, &created, sizeof(int64_t));

			// write WebP image data into an attribute (WriteAttr() returns
			// the bytes written, not B_OK)
			ssize_t written = file.WriteAttr(kAttrThumbnail, B_RAW_TYPE, 0,
				stream.Buffer(), stream.BufferLength());
			thumbnailWritten = written == (ssize_t)stream.BufferLength();
		}
	}

	// If the attribute was written, node monitoring updates the icon, which
	// is then read from it. Otherwise (a read-only volume) the icon cache
	// keeps the thumbnail, and Tracker is told to update the icon.
	// The cache's entries are by node, and only a pose's model removes its
	// entry, when it goes away. So nothing is put there when the attribute
	// was written (the window may have been closed meanwhile), nor for a
	// file that was deleted or moved meanwhile: a new file that got the
	// same node was drawn with this picture and never got its own.
	if (!thumbnailWritten) {
		BEntry current(&fRef);
		node_ref currentNode;
		if (current.GetNodeRef(&currentNode) == B_OK
			&& currentNode == fNodeRef) {
			BBitmap tmp(NULL, false);
			ScaleBitmap(image, tmp, fRequestedSize, fColorSpace);

			BBitmap* cacheThumb = new BBitmap(tmp.Bounds(), 0,
				tmp.ColorSpace());
			cacheThumb->ImportBits(&tmp);

			NodeIconCache* nodeIconCache = &IconCache::sIconCache->fNodeCache;
			AutoLocker<NodeIconCache> cacheLocker(nodeIconCache);
			NodeCacheEntry* entry = nodeIconCache->FindItem(&fNodeRef);
			if (entry == NULL)
				entry = nodeIconCache->AddItem(&fNodeRef);
			if (entry != NULL)
				entry->SetIcon(cacheThumb, kNormalIcon, fRequestedSize);
			else
				delete cacheThumb;
		}

		BMessage message(kUpdateThumbnail);
		if (message.AddNodeRef("noderef", &fNodeRef) == B_OK)
			be_app->PostMessage(&message);
	}
	delete image;

	return B_OK;
}


static status_t
thumbnail_worker(void* castToQueue)
{
	ThumbnailQueue* queue = (ThumbnailQueue*)castToQueue;
	while (true) {
		BSupportKit::BJob* job;
		atomic_add(&queue->idleCount, 1);
		status_t status = queue->jobs->Pop(B_INFINITE_TIMEOUT, false, &job);
		atomic_add(&queue->idleCount, -1);
		if (status == B_INTERRUPTED)
			continue;
		if (status != B_OK || !BeginWork())
			break;

		job->Run();
		delete job;
		EndWork();
	}

	return B_OK;
}


/*!	Queues the job, and starts one more worker for it if all are busy. */
static status_t
QueueThumbnailJob(GenerateThumbnailJob* job, ThumbnailWorkers kind)
{
	BAutolock locker(sThumbnailQueuesLock);

	if (IsStopping())
		return B_SHUTTING_DOWN;

	static bool sStopperRegistered = false;
	if (!sStopperRegistered && be_app != NULL) {
		ThumbnailStopper* stopper = new ThumbnailStopper;
		stopper->Unlock();
			// a new looper is locked by its thread, and this one may be gone
			// when the application quits
		be_app->RegisterLooper(stopper);
		sStopperRegistered = true;
	}

	ThumbnailQueue& queue = sThumbnailQueues[kind];
	if (queue.jobs == NULL) {
		JobQueue* jobs = new(std::nothrow) JobQueue();
		if (jobs == NULL)
			return B_NO_MEMORY;
		status_t status = jobs->InitCheck();
		if (status != B_OK) {
			delete jobs;
			return status;
		}
		queue.jobs = jobs;
	}

	int32 maxWorkers = kMaxQuickLookWorkers;
	if (kind != QUICK_LOOK_WORKER) {
		system_info info;
		get_system_info(&info);
		maxWorkers = min_c((int32)info.cpu_count, kMaxImageWorkers);
	}

	const bool allBusy
		= (int32)queue.jobs->CountJobs() >= atomic_get(&queue.idleCount);
	if (queue.workerCount == 0
		|| (queue.workerCount < maxWorkers && allBusy)) {
		// Several of them, with much to compute: the windows come first.
		thread_id thread = spawn_thread(thumbnail_worker, "thumbnail worker",
			B_LOW_PRIORITY, &queue);
		if (thread >= 0) {
			queue.workerCount++;
			resume_thread(thread);
		} else if (queue.workerCount == 0)
			return thread;
	}

	return queue.jobs->AddJob(job);
}


static status_t
GenerateThumbnail(Model* model, color_space colorSpace, BSize size,
	BView* view, BPoint where)
{
	if (IsStopping())
		return B_NOT_SUPPORTED;

	// First check we do not have a job queued already.
	BAutolock jobsLock(sActiveJobsLock);
	for (std::list<GenerateThumbnailJob*>::iterator it = sActiveJobs.begin();
			it != sActiveJobs.end(); it++) {
		if ((*it)->fNodeRef == *model->NodeRef() && !(*it)->IsDropped()) {
			(*it)->AddPlace(view, where);
			return B_BUSY;
		}
	}
	jobsLock.Unlock();

	BFile* file = dynamic_cast<BFile*>(model->Node());
	if (file == NULL)
		return B_NOT_SUPPORTED;

	struct stat st;
	status_t status = file->GetStat(&st);
	if (status != B_OK)
		return status;

	GenerateThumbnailJob* job = new(std::nothrow) GenerateThumbnailJob(model,
		size, colorSpace);
	ObjectDeleter<GenerateThumbnailJob> jobDeleter(job);
	if (job == NULL)
		return B_NO_MEMORY;
	if (job->InitCheck() != B_OK)
		return job->InitCheck();
	{
		BAutolock locker(sActiveJobsLock);
		job->AddPlace(view, where);
	}

	ThumbnailWorkers kind = QUICK_LOOK_WORKER;
	if (IsImageType(model->MimeType())) {
		kind = st.st_size >= 128 * kKBSize
			? LARGER_FILES_WORKER : SMALLER_FILES_WORKER;
	}

	status = QueueThumbnailJob(job, kind);
	if (status != B_OK)
		return status;

	jobDeleter.Detach();
	return B_BUSY;
}


//	#pragma mark - thumbnail fetching


status_t
GetThumbnailFromAttr(Model* model, BBitmap* icon, BSize size)
{
	return GetThumbnailFromAttr(model, icon, size, NULL, B_ORIGIN);
}


status_t
GetThumbnailFromAttr(Model* model, BBitmap* icon, BSize size, BView* view,
	BPoint where)
{
	if (model == NULL || icon == NULL)
		return B_BAD_VALUE;

	status_t result = model->InitCheck();
	if (result != B_OK)
		return result;

	result = icon->InitCheck();
	if (result != B_OK)
		return result;

	BNode* node = model->Node();
	if (node == NULL)
		return B_BAD_VALUE;

	if (!ThumbnailAtSize(model->MimeType(), size))
		return B_NOT_SUPPORTED;


	// look for a thumbnail in an attribute
	time_t modtime;
	int64_t thumbnailCreated;
	if (node->GetModificationTime(&modtime) == B_OK
		&& node->ReadAttr(kAttrThumbnailCreationTime, B_TIME_TYPE, 0,
			&thumbnailCreated, sizeof(int64_t)) == sizeof(int64_t)) {
		if (thumbnailCreated > modtime) {
			// file has not changed, try to return an existing thumbnail
			attr_info attrInfo;
			if (node->GetAttrInfo(kAttrThumbnail, &attrInfo) == B_OK) {
				BMallocIO webpData;
				webpData.SetSize(attrInfo.size);
				if (node->ReadAttr(kAttrThumbnail, attrInfo.type, 0,
						(void*)webpData.Buffer(), attrInfo.size) == attrInfo.size) {
					BBitmap thumb(BTranslationUtils::GetBitmap(&webpData));

					// convert thumb to icon size
					if ((size.IntegerWidth() + 1) == B_XXL_ICON) {
						// import icon data from attribute without resizing
						result = icon->ImportBits(&thumb);
					} else {
						// down-scale thumb to icon size
						// TODO don't make a copy, allow icon to accept views?
						BBitmap tmp(NULL, false);
						ScaleBitmap(&thumb, tmp, icon->Bounds(), icon->ColorSpace());

						// copy tmp bitmap into icon
						result = icon->ImportBits(&tmp);
					}
					// we found a thumbnail
					if (result == B_OK)
						return result;
				}
			}
			// else we did not find a thumbnail
		} else {
			// file changed, remove all thumb attrs
			char attrName[B_ATTR_NAME_LENGTH];
			while (node->GetNextAttrName(attrName) == B_OK) {
				if (BString(attrName).StartsWith(kAttrThumbnail))
					node->RemoveAttr(attrName);
			}
		}
	}

	if (ShouldGenerateThumbnail(model->MimeType())) {
		// not over the network: reading a whole video to draw an icon is
		// slow there
		if ((!IsImageType(model->MimeType())
				&& !CanCalculateFolderSizes(model->NodeRef()->device))
			|| ThumbnailFailedBefore(*model->NodeRef(),
				model->StatBuf()->st_mtime)) {
			return B_NOT_SUPPORTED;
		}
		return GenerateThumbnail(model, icon->ColorSpace(), size, view,
			where);
	}

	return B_NOT_SUPPORTED;
}


bool
ThumbnailFailed(const Model* model)
{
	if (!ShouldGenerateThumbnail(model->MimeType()))
		return false;

	bool ownIcon = true;
	return ThumbnailFailedBefore(*model->NodeRef(),
		model->StatBuf()->st_mtime, &ownIcon) && !ownIcon;
}


bool
ThumbnailAtSize(const char* type, BSize size)
{
	return IsImageType(type) || size.IntegerWidth() + 1 >= 32;
}


bool
ShouldGenerateThumbnail(const char* type)
{
	// images through the translators, everything else through the Quick
	// Look add-ons unless they said they cannot
	if (!TrackerSettings().GenerateImageThumbnails() || type == NULL)
		return false;
	if (IsImageType(type))
		return true;

	BString string(type);
	if (string.Length() == 0 || string == B_FILE_MIME_TYPE
		|| string.IStartsWith("application/x-vnd.be")
		|| string.IStartsWith("application/x-vnd.haiku")
		|| string == "application/x-vnd.Be-elfexecutable") {
		// executables, folders, queries, people files: their icons say more
		return false;
	}

	BAutolock locker(sNoThumbnailTypesLock);
	return sNoThumbnailTypes.find(string) == sNoThumbnailTypes.end();
}


//	#pragma mark -


// The threads must stop before any static object goes that they may use. This is
// the last of those in this file, so it is the first of them to go. For the ones
// that did not exist yet, there is another in LoadedTranslators().
static StopThumbnailsAtExit sStopThumbnailsAtExit;


} // namespace BPrivate
