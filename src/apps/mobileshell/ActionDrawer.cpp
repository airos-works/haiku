/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */


#include "ActionDrawer.h"

#include "Theme.h"

#include <Application.h>
#include <Roster.h>
#include <MobileKit.h>
#include <Window.h>

#include <algorithm>
#include <math.h>
#include <Screen.h>
#include <TabletModeSettings.h>
#include <time.h>


using Theme::S;
using Theme::F;


#define kTileTop (Bounds().Height() < S(650) && !fRows.empty() ? S(12) : S(196))
#define kTileHeight (Bounds().Height() < S(650) && !fRows.empty() ? S(96) : S(132))
#define kNoticeHeight S(66)
#define kSwipeClose S(40)


ActionDrawerView::ActionDrawerView(BRect frame)
	:
	OverlayView(frame, "action drawer"),
	fKeyboardShown(false),
	fTracking(false),
	fPressed(-1)
{
}


void
ActionDrawerView::Open()
{
	TabletModeSettings settings;
	settings.Load();
	fRotationLocked = settings.lockedRotation >= 0;
	fScroll = 0;
	fStatus.Refresh();
	static_cast<OverlayWindow*>(Window())->Open(this);
	StartAnimation(true);
}


void
ActionDrawerView::Close()
{
	StartAnimation(false);
}


void
ActionDrawerView::SetKeyboardShown(bool shown)
{
	fKeyboardShown = shown;
	if (!Window()->IsHidden())
		Render();
}


void
ActionDrawerView::MouseDown(BPoint where)
{
	fTracking = true;
	fDownPoint = where;
	fPressed = _TileAt(where);
	fStartScroll = fScroll;
	fPressedNotice = _NoticeAt(where);
	fClearPressed = !fRows.empty() && _ClearFrame().Contains(where);
	fListDrag = false;
	fSwipe = 0;
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
	Render();
}


void
ActionDrawerView::MouseMoved(BPoint where, uint32 transit,
	const BMessage* dragMessage)
{
	if (fTracking && _NoticeArea().Contains(fDownPoint)) {
		float dx = where.x - fDownPoint.x;
		if (!fListDrag && fPressedNotice >= 0
			&& (fSwipe != 0 || fabsf(dx) > std::max(S(8), fabsf(where.y - fDownPoint.y)))) {
			fSwipe = dx;
			Render();
			return;
		}
		if (fabsf(where.y - fDownPoint.y) > S(6))
			fListDrag = true;
		if (fListDrag)
			_Scroll(fStartScroll + fDownPoint.y - where.y);
		return;
	}
	if (fTracking && fDownPoint.y - where.y > kSwipeClose) {
		fTracking = false;
		fPressed = -1;
		Close();
	}
}


void
ActionDrawerView::MouseUp(BPoint where)
{
	int32 pressed = fPressed;
	bool tap = fTracking;
	fTracking = false;
	fPressed = -1;
	if (tap && fSwipe != 0) {
		if (fabsf(fSwipe) > _NoticeArea().Width() * 0.35f) {
			BMessage dismiss(kDismissNotice);
			dismiss.SetInt64("serial", fPressedNotice);
			be_app->PostMessage(&dismiss);
		}
		fSwipe = 0;
		Render();
		return;
	}
	if (!tap || fListDrag)
		return;
	if (fClearPressed && _ClearFrame().Contains(where)) {
		be_app->PostMessage(kClearNotices);
		return;
	}
	if (fPressedNotice >= 0 && fPressedNotice == _NoticeAt(where)) {
		BMessage message(kOpenNotice);
		message.AddInt64("serial", fPressedNotice);
		message.AddPoint("where", ConvertToScreen(where));
		be_app->PostMessage(&message);
		return;
	}

	if (where.y > _PanelHeight()) {
		Close();
		return;
	}
	if (pressed < 0 || _TileAt(where) != pressed) {
		Render();
		return;
	}

	switch (pressed) {
		case kTileNetwork:
		{
			entry_ref ref;
			if (be_roster->FindApp("application/x-vnd.Haiku-Network", &ref) == B_OK
				&& BMobileKit::SupportsMobileView(ref)) {
				BMessage launch(kMsgLaunch);
				launch.AddRef("ref", &ref);
				be_app->PostMessage(&launch);
				Close();
			}
			break;
		}
		case kTileKeyboard:
			be_app->PostMessage(kMsgToggleKeyboard);
			Render();
			break;
		case kTileScreenshot:
			Close();
			be_app->PostMessage(kMsgTakeScreenshot);
			break;
		case kTileRotation:
		{
			int32 lock = fRotationLocked ? -1 : BScreen().Rotation();
			if (TabletModeSettings::SetRotationLock(lock) == B_OK) {
				fRotationLocked = lock >= 0;
				BMessenger(TABLET_SERVER_SIGNATURE).SendMessage(
					BPrivate::kMsgTabletSettingsChanged);
				be_app->PostMessage(BPrivate::kMsgTabletSettingsChanged);
				Render();
			}
			break;
		}
		case kTileSettings:
			Close();
			be_app->PostMessage(kMsgShowSettings);
			break;
	}
}


void
ActionDrawerView::RenderContent(BView* view)
{
	BRect bounds = view->Bounds();
	float height = _PanelHeight();
	float offset = roundf((Progress() - 1) * height);
	float left = _ContentLeft();

	BRect panel(0, offset, bounds.right, offset + height);
	view->SetHighColor(Theme::kPanel);
	view->FillRoundRect(panel.OffsetByCopy(0, -Theme::Corner()),
		Theme::Corner(), Theme::Corner());

	// Date and time
	BString text = clock_text();
	BFont font(be_plain_font);
	font.SetSize(F(48));
	font.SetFace(B_LIGHT_FACE);
	// Subpixel antialiasing fringes in colour at this size.
	font.SetFlags(B_FORCE_ANTIALIASING);
	view->SetFont(&font);
	view->SetHighColor(Theme::kText);
	if (kTileTop > S(100))
		view->DrawString(text.String(), BPoint(left + S(8), offset + S(104)));
	text = date_text();
	font.SetSize(F(19));
	font.SetFace(B_REGULAR_FACE);
	view->SetFont(&font);
	view->SetHighColor(Theme::kTextDim);
	if (kTileTop > S(100))
		view->DrawString(text.String(), BPoint(left + S(10), offset + S(146)));

	// Tiles
	struct { Glyph glyph; const char* label; } const kTiles[] = {
		{ fStatus.network == kNetworkWireless ? kGlyphWifi
			: fStatus.network == kNetworkWired ? kGlyphWired : kGlyphWifiOff,
			"Network" },
		{ kGlyphKeyboard, "Keyboard" },
		{ kGlyphCamera, "Screenshot" },
		{ kGlyphGear, "Settings" },
		{ kGlyphRotationLock, fRotationLocked ? "Locked" : "Rotate" }
	};
	for (int32 i = 0; i < kTileCount; i++) {
		BRect frame = _TileFrame(i).OffsetByCopy(0, offset);
		bool on = (i == kTileNetwork && fStatus.network != kNetworkOffline)
			|| (i == kTileKeyboard && fKeyboardShown)
			|| (i == kTileRotation && fRotationLocked);
		rgb_color fill = on ? Theme::kAccent : Theme::kSurface;
		if (i == fPressed)
			fill = tint_color(fill, B_DARKEN_1_TINT);
		view->SetHighColor(fill);
		view->FillRoundRect(frame, Theme::Corner(), Theme::Corner());

		float glyph = S(36);
		BRect icon(0, 0, glyph, glyph);
		icon.OffsetTo(frame.left + floorf((frame.Width() - glyph) / 2),
			frame.top + (kTileHeight < S(120) ? S(8) : S(24)));
		draw_glyph(view, kTiles[i].glyph, icon, Theme::kText);

		font.SetSize(F(15));
		view->SetFont(&font);
		float width = font.StringWidth(kTiles[i].label);
		view->SetHighColor(Theme::kText);
		view->DrawString(kTiles[i].label,
			BPoint(frame.left + floorf((frame.Width() - width) / 2),
				frame.bottom - S(40)));

		if (i == kTileNetwork) {
			BString detail = fStatus.network == kNetworkOffline ? "Offline"
				: fStatus.networkName.String();
			font.SetSize(F(13));
			font.TruncateString(&detail, B_TRUNCATE_END,
				frame.Width() - S(12));
			view->SetFont(&font);
			width = font.StringWidth(detail.String());
			view->SetHighColor(on ? Theme::kText : Theme::kTextDim);
			view->DrawString(detail.String(),
				BPoint(frame.left + floorf((frame.Width() - width) / 2),
					frame.bottom - S(18)));
		}
	}

	if (!fRows.empty()) {
		BRect clear = _ClearFrame().OffsetByCopy(0, offset);
		font = *be_bold_font;
		font.SetSize(F(18));
		view->SetFont(&font);
		view->SetHighColor(Theme::kText);
		view->DrawString("Notifications", BPoint(left, clear.bottom - S(14)));
		view->DrawString("Clear", BPoint(clear.right - font.StringWidth("Clear"),
			clear.bottom - S(14)));

		BRect area = _NoticeArea().OffsetByCopy(0, offset);
		view->PushState();
		view->ClipToRect(area);
		BRect row(area.left, area.top - fScroll, area.right,
			area.top - fScroll + kNoticeHeight - 1);
		for (const NoticeRow& notice : fRows) {
			if (area.Intersects(row)) {
				bool pressed = fTracking && !fListDrag && notice.serial == fPressedNotice;
				BRect face = row.OffsetByCopy(pressed ? fSwipe : 0, 0);
				view->SetHighColor(pressed ? Theme::kSurfaceRaised : Theme::kSurface);
				view->FillRoundRect(face.InsetByCopy(0, 1), S(8), S(8));
				notice.Draw(view, face);
			}
			row.OffsetBy(0, kNoticeHeight);
		}
		view->PopState();
	}

	// the grabber, to push the drawer back up
	view->SetHighColor(Theme::kTextDim);
	view->FillRoundRect(BRect(floorf(bounds.Width() / 2) - S(32),
		offset + height - S(22), floorf(bounds.Width() / 2) + S(32),
		offset + height - S(17)), 3, 3);
}


/*!	The drawer's content is a column in the middle of a wide screen. */
float
ActionDrawerView::_ContentWidth() const
{
	return std::min(Bounds().Width() - 2 * S(24), S(672));
}


float
ActionDrawerView::_ContentLeft() const
{
	return floorf((Bounds().Width() - _ContentWidth()) / 2);
}


BRect
ActionDrawerView::_TileFrame(int32 tile) const
{
	float gap = S(16);
	float width = floorf((_ContentWidth() - (kTileCount - 1) * gap) / kTileCount);
	float left = _ContentLeft() + tile * (width + gap);
	return BRect(left, kTileTop, left + width, kTileTop + kTileHeight);
}


int32
ActionDrawerView::_TileAt(BPoint where) const
{
	for (int32 i = 0; i < kTileCount; i++) {
		if (_TileFrame(i).Contains(where))
			return i;
	}
	return -1;
}


float
ActionDrawerView::_PanelHeight() const
{
	if (fRows.empty())
		return kTileTop + kTileHeight + S(56);
	return std::min(Bounds().Height(), _ClearFrame().bottom + 1
		+ kNoticeHeight * fRows.size() + S(36));
}


BRect
ActionDrawerView::_ClearFrame() const
{
	float right = _ContentLeft() + _ContentWidth();
	float top = kTileTop + kTileHeight;
	return BRect(right - S(96), top, right, top + S(56));
}


BRect
ActionDrawerView::_NoticeArea() const
{
	if (fRows.empty())
		return BRect();
	return BRect(_ContentLeft(), _ClearFrame().bottom + 1,
		_ContentLeft() + _ContentWidth(), _PanelHeight() - S(36));
}


int64
ActionDrawerView::_NoticeAt(BPoint point) const
{
	BRect area = _NoticeArea();
	if (!area.Contains(point))
		return -1;
	size_t index = (size_t)((point.y - area.top + fScroll) / kNoticeHeight);
	return index < fRows.size() ? fRows[index].serial : -1;
}


void
ActionDrawerView::_Scroll(float position)
{
	float limit = kNoticeHeight * fRows.size() - (_NoticeArea().Height() + 1);
	fScroll = std::clamp(position, 0.0f, std::max(limit, 0.0f));
	if (!Window()->IsHidden())
		Render();
}


void
ActionDrawerView::SetNotifications(const std::vector<NoticeRow>& rows)
{
	fRows = rows;
	_Scroll(fScroll);
}


void
ActionDrawerView::MessageReceived(BMessage* message)
{
	if (message->what == B_MOUSE_WHEEL_CHANGED) {
		_Scroll(fScroll + message->GetFloat("be:wheel_delta_y", 0) * kNoticeHeight);
		return;
	}
	OverlayView::MessageReceived(message);
}
