/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */

#include <Alert.h>
#include <Autolock.h>
#include <BitmapStream.h>
#include <Catalog.h>
#include <MediaRecorder.h>
#include <MediaRoster.h>
#include <MobileKit.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>

#include <memory>
#include <time.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "CameraPicker"


class Preview : public BView {
public:
	Preview()
		:
		BView("preview", B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE)
	{
		SetViewColor(0, 0, 0);
		SetExplicitMinSize(BSize(120, 90));
	}

	static void Frame(void* cookie, bigtime_t, void* data, size_t size,
		const media_format& format)
	{
		Preview* view = (Preview*)cookie;
		const media_video_display_info& video = format.u.raw_video.display;
		uint32 width = video.line_width;
		uint32 height = video.line_count;
		if (video.format != B_RGB32 || width == 0 || height == 0
			|| (uint64)width * 4 > video.bytes_per_row
			|| (uint64)video.bytes_per_row * height > size)
			return;

		BAutolock lock(view->fLock);
		BRect bounds(0, 0, width - 1, height - 1);
		if (!view->fImage || view->fImage->Bounds() != bounds)
			view->fImage.reset(new BBitmap(bounds, B_RGB32));
		BBitmap& image = *view->fImage;
		if (image.InitCheck() != B_OK)
			return;
		for (uint32 y = 0; y < height; y++) {
			uint32 sourceY = format.u.raw_video.orientation == B_VIDEO_BOTTOM_LEFT_RIGHT
				? height - 1 - y : y;
			memcpy((uint8*)image.Bits() + y * image.BytesPerRow(),
				(const uint8*)data + sourceY * video.bytes_per_row, width * 4);
		}
		view->fLastFrame = system_time();
	}

	bool HasPicture()
	{
		BAutolock lock(fLock);
		return fLastFrame != 0 && system_time() - fLastFrame < 2000000;
	}

	void Draw(BRect)
	{
		BAutolock lock(fLock);
		if (fLastFrame == 0)
			return;
		BRect src = fImage->Bounds();
		BRect bounds = Bounds();
		float ratio = std::min((bounds.Width() + 1) / (src.Width() + 1),
			(bounds.Height() + 1) / (src.Height() + 1));
		BRect dest(0, 0, (src.Width() + 1) * ratio - 1, (src.Height() + 1) * ratio - 1);
		dest.OffsetTo(floorf((bounds.Width() - dest.Width()) / 2),
			floorf((bounds.Height() - dest.Height()) / 2));
		DrawBitmap(fImage.get(), src, dest);
	}

	status_t Save(entry_ref& ref)
	{
		std::unique_ptr<BBitmap> picture;
		{
			BAutolock lock(fLock);
			if (!HasPicture())
				return B_NOT_INITIALIZED;
			picture.reset(new BBitmap(fImage.get()));
		}
		if (picture->InitCheck() != B_OK)
			return picture->InitCheck();
		BPath folder;
		status_t status = find_directory(B_USER_DIRECTORY, &folder);
		if (status == B_OK)
			status = folder.Append("Pictures");
		if (status == B_OK)
			status = create_directory(folder.Path(), 0755);
		if (status != B_OK)
			return status;

		time_t now = time(NULL);
		struct tm date;
		localtime_r(&now, &date);
		char stamp[32];
		strftime(stamp, sizeof(stamp), "%Y-%m-%d %H-%M-%S", &date);
		BDirectory directory(folder.Path());
		BFile file;
		BString name;
		for (int32 i = 0; ; i++) {
			name.SetToFormat("Photo %s", stamp);
			if (i > 0)
				name << " (" << i << ")";
			name << ".png";
			status = file.SetTo(&directory, name.String(),
				B_WRITE_ONLY | B_CREATE_FILE | B_FAIL_IF_EXISTS);
			if (status != B_FILE_EXISTS)
				break;
		}
		if (status != B_OK)
			return status;
		BEntry entry(&directory, name.String());
		BBitmapStream stream(picture.release());
		status = BTranslatorRoster::Default()->Translate(&stream, NULL, NULL, &file,
			B_PNG_FORMAT);
		if (status == B_OK)
			status = BNodeInfo(&file).SetType("image/png");
		if (status == B_OK)
			status = entry.GetRef(&ref);
		if (status != B_OK)
			entry.Remove();
		return status;
	}

private:
	BLocker fLock;
	std::unique_ptr<BBitmap> fImage;
	bigtime_t fLastFrame = 0;
};


class CameraWindow : public BWindow {
public:
	CameraWindow(const BMessenger& target, const BMessage& result)
		:
		BWindow(BRect(60, 60, 699, 569), B_TRANSLATE("Take a picture"),
			B_TITLED_WINDOW, B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
		fTarget(target), fResult(result), fRecorder("Camera picker", B_MEDIA_RAW_VIDEO)
	{
		fPreview = new Preview();
		fStatus = new BStringView("status", B_TRANSLATE("Starting camera…"));
		fCapture = new BButton("capture", B_TRANSLATE("Take picture"), new BMessage('snap'));
		fCapture->SetEnabled(false);
		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.Add(fPreview)
			.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING, 0)
				.SetInsets(B_USE_WINDOW_SPACING)
				.Add(fStatus).AddGlue()
				.Add(new BButton("cancel", B_TRANSLATE("Cancel"), new BMessage(B_QUIT_REQUESTED)))
				.Add(fCapture);
		BMobileKit::PrepareWindow(this, [](bool) {});
		CenterOnScreen();
		PostMessage('open');
	}

	~CameraWindow()
	{
		delete fTimer;
		if (fRecorder.IsRunning())
			fRecorder.Stop();
		if (fRecorder.IsConnected()) {
			BMediaRoster::CurrentRoster()->StopNode(fProducer, 0, true);
			fRecorder.Disconnect();
			BMediaRoster::CurrentRoster()->ReleaseNode(fProducer);
		}
		if (fTarget.IsValid() && !fDelivered) {
			BMessage canceled(B_CANCEL);
			canceled.AddMessage("original", &fResult);
			fTarget.SendMessage(&canceled);
		}
	}

	void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case 'open':
				if (_Open() != B_OK) {
					fStatus->SetText(B_TRANSLATE("No camera available"));
					return;
				}
				{
					BMessage tick('tick');
					fTimer = new BMessageRunner(BMessenger(this), &tick, 80000);
				}
				break;
			case 'tick':
			{
				bool ready = fPreview->HasPicture();
				fCapture->SetEnabled(ready);
				fStatus->SetText(ready ? "" : B_TRANSLATE("Waiting for camera…"));
				if (ready)
					fPreview->Invalidate();
				break;
			}
			case 'snap':
			{
				entry_ref ref;
				status_t error = fPreview->Save(ref);
				if (error == B_OK) {
					fResult.AddRef("refs", &ref);
					fTarget.SendMessage(&fResult);
					fDelivered = true;
					PostMessage(B_QUIT_REQUESTED);
				} else {
					BString text(B_TRANSLATE("Could not save picture"));
					text << "\n" << strerror(error);
					(new BAlert("camera", text.String(), B_TRANSLATE("OK")))->Go(NULL);
				}
				break;
			}
			default:
				BWindow::MessageReceived(message);
		}
	}

private:
	status_t _Open()
	{
		status_t status = fRecorder.InitCheck();
		if (status != B_OK)
			return status;
		BMediaRoster* roster = BMediaRoster::Roster();
		media_node node;
		status = roster->GetVideoInput(&node);
		media_format format;
		format.type = B_MEDIA_RAW_VIDEO;
		format.u.raw_video = media_raw_video_format::wildcard;
		if (status != B_OK) {
			live_node_info input;
			int32 count = 1;
			status = roster->GetLiveNodes(&input, &count, NULL, &format, NULL,
				B_PHYSICAL_INPUT | B_BUFFER_PRODUCER);
			if (status != B_OK || count == 0)
				return B_ENTRY_NOT_FOUND;
			status = roster->GetNodeFor(input.node.node, &node);
			if (status != B_OK)
				return status;
		}
		format.u.raw_video.display.format = B_RGB32;
		fRecorder.SetHooks(Preview::Frame, NULL, fPreview);
		media_output output;
		int32 count = 0;
		status = roster->GetFreeOutputsFor(node, &output, 1, &count, B_MEDIA_RAW_VIDEO);
		if (status == B_OK && count == 0)
			status = B_BUSY;
		if (status == B_OK)
			status = fRecorder.Connect(node, &output, &format);
		if (status == B_OK) {
			fProducer = node;
			status = fRecorder.Start();
		} else
			roster->ReleaseNode(node);
		return status;
	}

	BMessenger fTarget;
	BMessage fResult;
	BMediaRecorder fRecorder;
	media_node fProducer = media_node::null;
	Preview* fPreview;
	BStringView* fStatus;
	BButton* fCapture;
	BMessageRunner* fTimer = NULL;
	bool fDelivered = false;
};


class CameraPicker : public BApplication {
public:
	CameraPicker() : BApplication("application/x-vnd.airOS-CameraPicker") {}

	void MessageReceived(BMessage* message)
	{
		if (message->what != 'mCam') {
			BApplication::MessageReceived(message);
			return;
		}
		BMessenger target;
		BMessage result;
		if (message->FindMessenger("target", &target) != B_OK
			|| message->FindMessage("result", &result) != B_OK) {
			PostMessage(B_QUIT_REQUESTED);
			return;
		}
		(new CameraWindow(target, result))->Show();
	}

	void ReadyToRun()
	{
		if (CountWindows() == 0)
			PostMessage(B_QUIT_REQUESTED);
	}
};


int
main()
{
	CameraPicker app;
	app.Run();
	return 0;
}
