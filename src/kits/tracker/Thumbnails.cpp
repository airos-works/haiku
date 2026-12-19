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

#include <Application.h>
#include <Autolock.h>
#include <BitmapStream.h>
#include <Entry.h>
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


enum ThumbnailWorkers {
	SMALLER_FILES_WORKER = 0,
	LARGER_FILES_WORKER,

	TOTAL_THUMBNAIL_WORKERS
};
using BSupportKit::BPrivate::JobQueue;
static JobQueue* sThumbnailWorkers[TOTAL_THUMBNAIL_WORKERS];

static std::list<GenerateThumbnailJob*> sActiveJobs;
static BLocker sActiveJobsLock;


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


static BBitmap*
ThumbnailFromQuickLook(const entry_ref& ref, const char* mimeType, int32 size)
{
	// videos, documents and the like: the Quick Look add-ons draw them, in
	// the quick_look server, so their code never runs in Tracker
	BMessenger server(B_QUICK_LOOK_SIGNATURE);
	if (!server.IsValid()) {
		// started on demand; give it a moment to be there
		be_roster->Launch(B_QUICK_LOOK_SIGNATURE);
		for (int32 i = 0; i < 20 && !server.IsValid(); i++) {
			snooze(100000);
			server = BMessenger(B_QUICK_LOOK_SIGNATURE);
		}
		if (!server.IsValid())
			return NULL;
	}

	BMessage request(kMsgQuickLookThumbnail);
	request.AddRef("ref", &ref);
	request.AddInt32("size", size);
	BMessage reply;
	if (server.SendMessage(&request, &reply, 5000000, 60000000) != B_OK)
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

	BFile file(&fRef, B_READ_ONLY);
	node_ref node;
	status_t status = file.InitCheck();
	if (status == B_OK)
		status = file.GetNodeRef(&node);
	if (status != B_OK)
		return status;
	if (node != fNodeRef) {
		// moved away, or replaced by another file of the name
		return B_ENTRY_NOT_FOUND;
	}

	BBitmap* image = NULL;
	bool isImage = IsImageType(fMimeType);
	if (isImage) {
		BBitmapStream imageStream;
		status = BTranslatorRoster::Default()->Translate(&file, NULL, NULL,
			&imageStream, B_TRANSLATOR_BITMAP, 0, fMimeType);
		if (status != B_OK) {
			// not a picture after all, or a damaged one: do not read it
			// again for every redraw
			RememberFailure(file, fNodeRef);
			return status;
		}

		status = imageStream.DetachBitmap(&image);
		if (status != B_OK)
			return status;
	} else {
		image = ThumbnailFromQuickLook(fRef, fMimeType, B_XXL_ICON);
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
		const int32 width = image->Bounds().IntegerWidth() + 1;
		const size_t written = file.WriteAttr("Media:Width", B_INT32_TYPE,
			0, &width, sizeof(int32));
		canWrite = written == sizeof(int32);
		if (canWrite) {
			const int32 height = image->Bounds().IntegerHeight() + 1;
			file.WriteAttr("Media:Height", B_INT32_TYPE, 0, &height,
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
		status_t translated = BTranslatorRoster::Default()->Translate(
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
thumbnail_worker(void* castToJobQueue)
{
	JobQueue* queue = (JobQueue*)castToJobQueue;
	while (true) {
		BSupportKit::BJob* job;
		status_t status = queue->Pop(B_INFINITE_TIMEOUT, false, &job);
		if (status == B_INTERRUPTED)
			continue;
		if (status != B_OK)
			break;

		job->Run();
		delete job;
	}

	return B_OK;
}


static status_t
GenerateThumbnail(Model* model, color_space colorSpace, BSize size,
	BView* view, BPoint where)
{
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

	JobQueue** jobQueue;
	if (st.st_size >= (128 * kKBSize)) {
		jobQueue = &sThumbnailWorkers[LARGER_FILES_WORKER];
	} else {
		jobQueue = &sThumbnailWorkers[SMALLER_FILES_WORKER];
	}

	if ((*jobQueue) == NULL) {
		// We need to create the worker.
		*jobQueue = new(std::nothrow) JobQueue();
		if ((*jobQueue) == NULL)
			return B_NO_MEMORY;
		if ((*jobQueue)->InitCheck() != B_OK)
			return (*jobQueue)->InitCheck();
		thread_id thread = spawn_thread(thumbnail_worker, "thumbnail worker",
			B_NORMAL_PRIORITY, *jobQueue);
		if (thread < B_OK)
			return thread;
		resume_thread(thread);
	}

	jobDeleter.Detach();
	status = (*jobQueue)->AddJob(job);
	if (status == B_OK)
		return B_BUSY;

	return status;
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


} // namespace BPrivate
