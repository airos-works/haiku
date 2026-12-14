/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */


#include "ActionDrawer.h"

#include "QuickSettings.h"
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


#define kTileTop (_Compact() ? S(8) : S(196))
#define kTileHeight (_Short() ? S(60) : _Compact() ? S(104) : S(132))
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


ActionDrawerView::~ActionDrawerView()
{
	_StopSettings();
}


void
ActionDrawerView::Open()
{
	TabletModeSettings settings;
	settings.Load();
	fRotationLocked = settings.lockedRotation >= 0;
	fScroll = 0;
	fStatus.Refresh();
	fLevels[kBrightness] = fLevels[kVolume] = -1;
	fOutputs.clear();
	fOutputName = "Loading…";
	fOutputFailed = false;
	fRevision = 0;
	QuickSettings* worker = new QuickSettings(BMessenger(this));
	fSettings = BMessenger(worker);
	worker->Run();
	fSettings.SendMessage(QuickSettings::kRefresh);
	static_cast<OverlayWindow*>(Window())->Open(this);
	StartAnimation(true);
}


void
ActionDrawerView::Close()
{
	StartAnimation(false);
}


void
ActionDrawerView::AnimationDone(bool opened)
{
	if (!opened)
		_StopSettings();
	OverlayView::AnimationDone(opened);
}


void
ActionDrawerView::_StopSettings()
{
	fTracking = false;
	fPressed = fControl = -1;
	fSheet.SendMessage(B_QUIT_REQUESTED);
	fSheet = BMessenger();
	fSettings.SendMessage(B_QUIT_REQUESTED);
	fSettings = BMessenger();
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
	fControl = _ControlAt(where);
	fStartScroll = fScroll;
	fPressedNotice = _NoticeAt(where);
	fClearPressed = !fRows.empty() && _ClearFrame().Contains(where);
	fListDrag = false;
	fSwipe = 0;
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
	if (fControl == kBrightness || fControl == kVolume)
		_SetLevel(where.x);
	Render();
}


void
ActionDrawerView::MouseMoved(BPoint where, uint32 transit,
	const BMessage* dragMessage)
{
	if (fTracking && (fControl == kBrightness || fControl == kVolume)) {
		if (_SetLevel(where.x))
			Render();
		return;
	}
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
	if (tap && fControl >= 0) {
		if (fControl != kOutput) {
			_SetLevel(where.x);
			fSettings.SendMessage(QuickSettings::kRefresh);
		} else if (_ControlAt(where) == kOutput)
			_ShowOutputs();
		fControl = -1;
		Render();
		return;
	}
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

	BRect panel(0, offset - Theme::Corner(), bounds.right, offset + height);
	view->SetHighColor(Theme::kPanel);
	view->FillRoundRect(panel, Theme::Corner(), Theme::Corner());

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

		float glyph = _Compact() ? S(32) : S(36);
		BRect icon(0, 0, glyph, glyph);
		icon.OffsetTo(frame.left + floorf((frame.Width() - glyph) / 2),
			frame.top + (_Short() ? S(14) : _Compact() ? S(8) : S(24)));
		draw_glyph(view, kTiles[i].glyph, icon, Theme::kText);
		if (_Short())
			continue;

		font.SetSize(F(15));
		view->SetFont(&font);
		BString label(kTiles[i].label);
		font.TruncateString(&label, B_TRUNCATE_END, frame.Width() - S(6));
		float width = font.StringWidth(label.String());
		view->SetHighColor(Theme::kText);
		view->DrawString(label.String(),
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

	_DrawControls(view, offset);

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


bool
ActionDrawerView::_Compact() const
{
	return Bounds().Height() < (fRows.empty() ? S(600) : S(728));
}


// Leave a notification row reachable even on a scaled landscape display.
bool
ActionDrawerView::_Short() const
{
	return Bounds().Height() < S(465);
}


BRect
ActionDrawerView::_ControlFrame(int32 control) const
{
	float height = std::max(S(60), BMobileKit::TargetSize());
	float top = kTileTop + kTileHeight + (_Short() ? S(8) : S(16));
	float left = _ContentLeft();
	float width = _ContentWidth();
	if (_Short()) {
		if (control == kOutput)
			top += height;
		else {
			width = floorf(width / 2);
			if (control == kVolume)
				left += width;
		}
	} else
		top += control * height;
	return BRect(left, top, left + width, top + height - 1);
}


BRect
ActionDrawerView::_TrackFrame(int32 control) const
{
	BRect row = _ControlFrame(control);
	float y = floorf((row.top + row.bottom) / 2);
	float inset = row.Width() < S(400) ? S(60) : S(168);
	return BRect(row.left + inset, y - S(4), row.right - S(84), y + S(4));
}


int32
ActionDrawerView::_ControlAt(BPoint point) const
{
	for (int32 i = 0; i < kControlCount; i++) {
		BRect row = _ControlFrame(i);
		if (i == kOutput)
			return !fOutputs.empty() && row.Contains(point) ? kOutput : -1;
		BRect track = _TrackFrame(i);
		row.left = track.left - S(16);
		row.right = track.right + S(16);
		if (fLevels[i] >= 0 && track.Width() > 0 && row.Contains(point))
			return i;
	}
	return -1;
}


bool
ActionDrawerView::_SetLevel(float x)
{
	BRect track = _TrackFrame(fControl);
	float fraction = (x - track.left) / track.Width();
	int32 value = lroundf(100 * std::clamp(fraction, 0.0f, 1.0f));
	if (value == fLevels[fControl])
		return false;
	fLevels[fControl] = value;
	BMessage set(fControl == kBrightness
		? QuickSettings::kBrightness : QuickSettings::kVolume);
	set.SetInt32("value", value);
	set.SetInt64("revision", ++fRevision);
	fSettings.SendMessage(&set);
	return true;
}


void
ActionDrawerView::_ShowOutputs()
{
	auto* sheet = new BMobileKit::ActionSheet(Window(), "Audio output");
	// The drawer floats above all applications, including normal subset windows.
	sheet->SetFeel(B_MODAL_ALL_WINDOW_FEEL);
	BMobileKit::SetWindowSkin(sheet, BMobileKit::B_GRAPHITE_SKIN);
	sheet->SetTarget(BMessenger(this));
	for (const auto& output : fOutputs) {
		sheet->AddCheckedAction(output.GetString("name", ""), output,
			output.GetBool("current", false));
	}
	fSheet = BMessenger(sheet);
	sheet->Open();
}


void
ActionDrawerView::_DrawControls(BView* view, float offset) const
{
	BFont font(be_plain_font);
	font.SetSize(F(17));
	view->SetFont(&font);
	font_height metrics;
	font.GetHeight(&metrics);

	BRect card = _ControlFrame(kBrightness) | _ControlFrame(kOutput);
	card.OffsetBy(0, offset);
	view->SetHighColor(Theme::kSurface);
	view->FillRoundRect(card, Theme::Corner(), Theme::Corner());

	const char* labels[] = { "Brightness", "Volume", "Audio output" };
	for (int32 i = 0; i < kControlCount; i++) {
		BRect row = _ControlFrame(i).OffsetByCopy(0, offset);
		float y = floorf((row.top + row.bottom) / 2);
		float baseline = roundf(y + (metrics.ascent - metrics.descent) / 2);
		bool enabled = i == kOutput ? !fOutputs.empty() : fLevels[i] >= 0;
		rgb_color ink = enabled ? Theme::kText : Theme::kTextDim;
		if (i == kOutput && fControl == kOutput) {
			view->SetHighColor(Theme::kSurfaceRaised);
			view->FillRoundRect(row, Theme::Corner(), Theme::Corner());
		}

		BRect icon(row.left + S(16), y - S(13), row.left + S(42), y + S(13));
		if (i == kBrightness)
			draw_glyph(view, kGlyphBrightness, icon, ink);
		else {
			BMobileKit::DrawGlyph(view, i == kOutput ? BMobileKit::B_GLYPH_NOTE
				: BMobileKit::B_GLYPH_SPEAKER_LOUD, icon, ink);
		}
		float left = row.left + S(56);
		if (row.Width() >= S(400) || i == kOutput) {
			view->SetHighColor(ink);
			view->DrawString(labels[i], BPoint(left, baseline));
		}

		BString text;
		float right = row.right - S(20);
		if (i == kOutput) {
			if (enabled) {
				BMobileKit::DrawGlyph(view, BMobileKit::B_GLYPH_CHEVRON_DOWN,
					icon.OffsetToCopy(row.right - S(42), icon.top), ink);
				right -= S(32);
			}
			text = fOutputName;
		} else if (!enabled)
			text = "Unavailable";
		else {
			BRect track = _TrackFrame(i).OffsetByCopy(0, offset);
			float x = roundf(track.left + track.Width() * fLevels[i] / 100);
			view->SetHighColor(Theme::kDisabled);
			view->FillRoundRect(track, S(4), S(4));
			track.right = x;
			view->SetHighColor(Theme::kAccent);
			view->FillRoundRect(track, S(4), S(4));
			view->SetHighColor(Theme::kText);
			float radius = fControl == i ? S(15) : S(12);
			view->FillEllipse(BPoint(x, y), radius, radius);
			text << fLevels[i] << "%";
		}
		if (i == kOutput || (!enabled && row.Width() >= S(400))) {
			font.TruncateString(&text, B_TRUNCATE_MIDDLE,
				right - left - font.StringWidth(labels[i]) - S(12));
		}
		view->SetHighColor(i == kOutput && fOutputFailed ? Theme::kWarning : ink);
		view->DrawString(text.String(),
			BPoint(right - font.StringWidth(text.String()), baseline));
	}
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
	float gap = _ContentWidth() < S(560) ? S(8) : S(16);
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
		return std::min(Bounds().Height(), _ControlFrame(kOutput).bottom + S(56));
	return std::min(Bounds().Height(), _ClearFrame().bottom + 1
		+ kNoticeHeight * fRows.size() + S(36));
}


BRect
ActionDrawerView::_ClearFrame() const
{
	float right = _ContentLeft() + _ContentWidth();
	float top = _ControlFrame(kOutput).bottom + 1;
	return BRect(right - S(96), top, right, top + (_Short() ? S(48) : S(56)));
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
	if (message->what == QuickSettings::kState) {
		// Ignore a previous drawer session or a sample taken before a drag.
		if (message->ReturnAddress() != fSettings
			|| message->GetInt64("revision", -1) != fRevision
			|| fControl == kBrightness || fControl == kVolume) {
			return;
		}
		int32 brightness = message->GetInt32("brightness", -1);
		int32 volume = message->GetInt32("volume", -1);
		BString previous = fOutputName;
		bool wasEmpty = fOutputs.empty();
		fOutputs.clear();
		fOutputName = "Select device";
		BMessage output;
		for (int32 i = 0; message->FindMessage("output", i, &output) == B_OK; i++) {
			fOutputs.push_back(output);
			if (output.GetBool("current", false))
				fOutputName = output.GetString("name", "");
		}
		fOutputFailed = message->GetBool("failed", false);
		if (fOutputFailed)
			fOutputName = "Could not switch output";
		else if (fOutputs.empty())
			fOutputName = "Unavailable";
		if (brightness != fLevels[kBrightness] || volume != fLevels[kVolume]
			|| previous != fOutputName || wasEmpty != fOutputs.empty()) {
			fLevels[kBrightness] = brightness;
			fLevels[kVolume] = volume;
			Render();
		}
		return;
	}
	if (message->what == QuickSettings::kOutput) {
		// A device can disappear or become the default while the sheet is open.
		auto choice = std::find_if(fOutputs.begin(), fOutputs.end(),
			[message](const BMessage& output) {
				return output.GetInt32("node", -1) == message->GetInt32("node", -1)
					&& output.GetInt32("input", -1) == message->GetInt32("input", -1);
			});
		if (!fSettings.IsValid() || choice == fOutputs.end()
			|| choice->GetBool("current", false)) {
			return;
		}
		fOutputs.clear();
		fOutputName = "Switching…";
		fOutputFailed = false;
		fLevels[kVolume] = -1;
		message->SetInt64("revision", ++fRevision);
		fSettings.SendMessage(message);
		Render();
		return;
	}
	if (message->what == B_MOUSE_WHEEL_CHANGED) {
		_Scroll(fScroll + message->GetFloat("be:wheel_delta_y", 0) * kNoticeHeight);
		return;
	}
	OverlayView::MessageReceived(message);
}
