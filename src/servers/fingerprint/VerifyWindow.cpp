/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "VerifyWindow.h"

#include <Application.h>
#include <Bitmap.h>
#include <Entry.h>
#include <Button.h>
#include <Catalog.h>
#include <ControlLook.h>
#include <IconUtils.h>
#include <LayoutBuilder.h>
#include <NodeInfo.h>
#include <Roster.h>
#include <Screen.h>
#include <StringView.h>
#include <TextView.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "VerifyWindow"


static const uint32 kMsgCancel = 'cncl';


class AppIconView : public BView {
public:
	AppIconView(team_id team, float size)
		:
		BView("app icon", B_WILL_DRAW),
		fIcon(NULL),
		fSize(size)
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		SetExplicitSize(BSize(size, size));

		fIcon = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
		if (_GetIcon(team, size) != B_OK) {
			delete fIcon;
			fIcon = NULL;
		}
	}

	~AppIconView()
	{
		delete fIcon;
	}

	virtual void Draw(BRect updateRect)
	{
		if (fIcon == NULL)
			return;
		SetDrawingMode(B_OP_ALPHA);
		SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
		DrawBitmap(fIcon, BPoint(0, 0));
	}

private:
	status_t _GetIcon(team_id team, float size)
	{
		icon_size iconSize = (icon_size)(int32)size;

		// a registered application, else the team's executable (a command
		// line program gets the generic one), else our own
		entry_ref ref;
		app_info info;
		if (be_roster->GetRunningAppInfo(team, &info) == B_OK)
			ref = info.ref;
		else {
			image_info image;
			int32 cookie = 0;
			while (get_next_image_info(team, &cookie, &image) == B_OK) {
				if (image.type == B_APP_IMAGE) {
					get_ref_for_path(image.name, &ref);
					break;
				}
			}
		}
		if (ref.name != NULL
			&& BNodeInfo::GetTrackerIcon(&ref, fIcon, iconSize) == B_OK) {
			return B_OK;
		}

		if (be_app->GetAppInfo(&info) != B_OK)
			return B_ERROR;
		return BNodeInfo::GetTrackerIcon(&info.ref, fIcon, iconSize);
	}

private:
	BBitmap*	fIcon;
	float		fSize;
};


VerifyWindow::VerifyWindow(int32 request, team_id team, const char* appName,
	const char* reason)
	:
	BWindow(BRect(0, 0, 100, 100), B_TRANSLATE("Fingerprint"),
		B_TITLED_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
		B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE
			| B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS
			| B_CLOSE_ON_ESCAPE, B_ALL_WORKSPACES),
	fRequest(request)
{
	float iconSize = be_control_look->ComposeIconSize(32).Width() + 1;
	AppIconView* appIcon = new AppIconView(team, iconSize);

	BStringView* title = new BStringView("app", appName);
	BFont bold(be_bold_font);
	title->SetFont(&bold);

	BString text;
	if (reason != NULL && reason[0] != '\0') {
		text = B_TRANSLATE("%app% wants to %reason%.");
		text.ReplaceFirst("%reason%", reason);
	} else
		text = B_TRANSLATE("%app% wants to make sure that it is you.");
	text.ReplaceFirst("%app%", appName);
	// the reason may end with its own full stop
	text.ReplaceAll("..", ".");

	BTextView* message = new BTextView("message");
	message->SetText(text.String());
	message->MakeEditable(false);
	message->MakeSelectable(false);
	message->SetWordWrap(true);
	message->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	rgb_color textColor = ui_color(B_PANEL_TEXT_COLOR);
	message->SetFontAndColor(be_plain_font, B_FONT_ALL, &textColor);
	float width = be_plain_font->StringWidth(
		"0123456789012345678901234567890123456789");
	message->SetExplicitMinSize(BSize(width, B_SIZE_UNSET));
	message->SetExplicitMaxSize(BSize(width, B_SIZE_UNSET));

	float glyphSize = be_control_look->ComposeIconSize(64).Width() + 1;
	fFingerprint = new FingerprintView(glyphSize);
	fFingerprint->SetState(FingerprintView::kWaiting);

	fStatus = new BStringView("status",
		B_TRANSLATE("Touch the fingerprint reader."));
	fStatus->SetAlignment(B_ALIGN_CENTER);
	fStatus->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

	fCancelButton = new BButton(B_TRANSLATE("Cancel"),
		new BMessage(kMsgCancel));

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_WINDOW_SPACING)
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.AddGroup(B_VERTICAL, 0)
				.Add(appIcon)
				.AddGlue()
			.End()
			.AddGroup(B_VERTICAL, B_USE_HALF_ITEM_SPACING)
				.Add(title)
				.Add(message)
			.End()
		.End()
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(fFingerprint)
			.AddGlue()
		.End()
		.Add(fStatus)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(fCancelButton)
		.End()
	.End();

	ResizeToPreferred();
	CenterOnScreen();
}


bool
VerifyWindow::QuitRequested()
{
	BMessage cancel(kMsgPromptCancel);
	cancel.AddInt32("request", fRequest);
	be_app->PostMessage(&cancel);
	return false;
		// the server closes it
}


void
VerifyWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgCancel:
			QuitRequested();
			break;

		case kMsgPromptStatus:
		{
			const char* text;
			if (message->FindString("text", &text) == B_OK)
				fStatus->SetText(text);
			int32 state;
			if (message->FindInt32("state", &state) == B_OK) {
				fFingerprint->SetState((FingerprintView::state)state);
				fCancelButton->SetEnabled(state != FingerprintView::kMatched);
			}
			break;
		}

		case kMsgPromptClose:
			Quit();
			break;

		default:
			BWindow::MessageReceived(message);
	}
}


void
VerifyWindow::SetStatus(const char* text, FingerprintView::state state)
{
	BMessage message(kMsgPromptStatus);
	message.AddString("text", text);
	message.AddInt32("state", state);
	PostMessage(&message);
}
