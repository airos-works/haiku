/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */


#include "Panels.h"

#include "Glyphs.h"
#include "Theme.h"

#include "../../preferences/wifi/WiFiGlyphs.h"

#include <Application.h>
#include <Font.h>
#include <MessageRunner.h>

#include <algorithm>
#include <math.h>
#include <stdio.h>
#include <time.h>


using Theme::S;
using Theme::F;


// A drag at least this long counts as a swipe rather than a tap.
static float
swipe_distance()
{
	return S(24);
}


PanelWindow::PanelWindow(BRect frame, const char* name)
	:
	BWindow(frame, name, B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
		B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE
			| B_NOT_CLOSABLE | B_AVOID_FOCUS | B_ASYNCHRONOUS_CONTROLS,
		B_ALL_WORKSPACES)
{
}


// #pragma mark - StatusBarView


StatusBarView::StatusBarView(BRect frame)
	:
	BView(frame, "status bar", B_FOLLOW_ALL,
		B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fTracking(false),
	fRefreshCountdown(0)
{
	SetViewColor(B_TRANSPARENT_COLOR);
	fStatus.Refresh();
}


void
StatusBarView::AttachedToWindow()
{
	SetFont(be_bold_font);
	SetFontSize(F(17));
}


void
StatusBarView::Draw(BRect updateRect)
{
	BRect bounds = Bounds();
	rgb_color panel = Theme::kPanel;
	rgb_color textColor = Theme::kText;
	if (fStyle == 1) {
		panel = make_color(244, 244, 246);
		textColor = make_color(20, 20, 24);
	} else if (fStyle == 2) {
		panel = make_color(0, 0, 0);
		textColor = make_color(255, 255, 255);
	}
	SetHighColor(panel);
	FillRect(bounds);

	font_height height;
	GetFontHeight(&height);
	float baseline = floorf((bounds.Height() + height.ascent - height.descent)
		/ 2) + 1;
	SetHighColor(textColor);
	SetLowColor(panel);

	// Indicators, right to left.
	float size = S(26);
	BRect icon(0, 0, size, size);
	icon.OffsetTo(bounds.right - S(18) - size,
		floorf((bounds.Height() - size) / 2));

	if (fStatus.hasBattery) {
		char percent[8];
		snprintf(percent, sizeof(percent), "%d%%",
			(int)(fStatus.batteryLevel * 100 + 0.5f));
		float width = StringWidth(percent);
		DrawString(percent, BPoint(icon.right - width, baseline));
		icon.OffsetBy(-ceilf(width) - S(3), 0);
		draw_glyph(this, fStatus.charging ? kGlyphCharging : kGlyphBattery,
			icon, textColor,
			fStatus.batteryLevel);
	} else
		draw_glyph(this, kGlyphPlug, icon, textColor);
	icon.OffsetBy(-size - S(12), 0);

	if (updateRect.Intersects(icon)) {
		if (fStatus.network == kNetworkWired)
			draw_glyph(this, kGlyphWired, icon, textColor);
		else {
			// Deskbar's icon uses shapes relative to the pen position.
			MovePenTo(0, 0);
			DrawWiFiTrayIcon(this, icon, fStatus.wirelessBars,
				fStatus.network == kNetworkWireless
					? TRAY_GLYPH_CONNECTED : TRAY_GLYPH_DISCONNECTED, panel);
		}
	}

	// Reserve the activity wheel even when idle so the date stays put.
	icon.OffsetBy(-size - S(12), 0);
	if (updateRect.left < icon.left)
		_DrawClock(baseline, icon.left - S(12));

	if (fNetwork) {
		// the network activity wheel: twelve spokes, one bright
		fSpinnerFrame = icon;
		BPoint center((icon.left + icon.right) / 2,
			(icon.top + icon.bottom) / 2);
		float outer = icon.Width() * 0.45f;
		float inner = icon.Width() * 0.2f;
		PushState();
		SetDrawingMode(B_OP_ALPHA);
		SetPenSize(std::max(1.5f, S(3)));
		SetLineMode(B_ROUND_CAP, B_ROUND_JOIN);
		for (int32 i = 0; i < 12; i++) {
			float angle = (i - fSpin) * M_PI / 6;
			rgb_color spoke = textColor;
			spoke.alpha = (uint8)(255 - ((i + 12) % 12) * 16);
			SetHighColor(spoke);
			BPoint direction(sinf(angle), -cosf(angle));
			StrokeLine(center + BPoint(direction.x * inner,
					direction.y * inner),
				center + BPoint(direction.x * outer, direction.y * outer));
		}
		PopState();
	}
}


void
StatusBarView::_DrawClock(float baseline, float right)
{
	time_t now = time(NULL);
	BString clock = clock_text(now);
	float left = S(20);
	DrawString(clock.String(), BPoint(left, baseline));
	left += ceilf(StringWidth(clock.String())) + S(16);

	// Omit the date if even the short form would crowd the indicators.
	PushState();
	SetFont(be_plain_font);
	SetFontSize(F(17));
	for (BDateFormatStyle style : { B_FULL_DATE_FORMAT, B_MEDIUM_DATE_FORMAT,
			B_SHORT_DATE_FORMAT }) {
		BString date = date_text(now, style);
		if (StringWidth(date.String()) <= right - left) {
			DrawString(date.String(), BPoint(left, baseline));
			break;
		}
	}
	PopState();
}


void
StatusBarView::SetStyle(int32 style)
{
	if (style == fStyle)
		return;
	fStyle = style;
	Invalidate();
}


void
StatusBarView::SetNetworkActivity(bool active)
{
	if (active == fNetwork)
		return;
	fNetwork = active;
	delete fSpinner;
	fSpinner = NULL;
	if (active) {
		BMessage spin(kMsgAnimate);
		fSpinner = new BMessageRunner(BMessenger(this), &spin, 83333);
	}
	Invalidate();
}


void
StatusBarView::MouseDown(BPoint where)
{
	fTracking = true;
	fDownPoint = where;
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
}


void
StatusBarView::MouseMoved(BPoint where, uint32 transit,
	const BMessage* dragMessage)
{
	if (fTracking && where.y - fDownPoint.y > swipe_distance()) {
		fTracking = false;
		be_app->PostMessage(kMsgShowDrawer);
	}
}


void
StatusBarView::MouseUp(BPoint where)
{
	// A tap in the middle scrolls the application in front to its top, as
	// on a phone; elsewhere it opens the drawer as well (a swipe already
	// has).
	if (fTracking) {
		BRect bounds = Bounds();
		float third = bounds.Width() / 3;
		if (where.x > bounds.left + third && where.x < bounds.right - third)
			be_app->PostMessage(kMsgScrollToTop);
		else
			be_app->PostMessage(kMsgShowDrawer);
	}
	fTracking = false;
}


void
StatusBarView::MessageReceived(BMessage* message)
{
	if (message->what == kMsgAnimate) {
		fSpin = (fSpin + 1) % 12;
		Invalidate(fSpinnerFrame);
		return;
	}
	if (message->what == kMsgPulse) {
		if (--fRefreshCountdown <= 0) {
			fStatus.Refresh();
			fRefreshCountdown = 5;
		}
		Invalidate();
		return;
	}
	BView::MessageReceived(message);
}


// #pragma mark - NavBarView


NavBarView::NavBarView(BRect frame, bool gestures)
	:
	BView(frame, "navigation", B_FOLLOW_ALL,
		B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fGestures(gestures),
	fPressed(kNone)
{
	SetViewColor(B_TRANSPARENT_COLOR);
}


void
NavBarView::SetGestures(bool enabled)
{
	fGestures = enabled;
	fTracking = false;
	fPressed = kNone;
	Invalidate();
}


void
NavBarView::Draw(BRect updateRect)
{
	SetHighColor(Theme::kPanel);
	FillRect(Bounds());

	static const Glyph kGlyphs[] = {
		kGlyphTasks, kGlyphHome, kGlyphClose, kGlyphKeyboard
	};

	if (fGestures) {
		float x = floorf(Bounds().Width() / 2);
		float y = floorf(Bounds().Height() / 2);
		SetHighColor(Theme::kText);
		FillRoundRect(BRect(x - S(56), y - S(3), x + S(56), y + S(3)),
			S(3), S(3));
	}
	for (int32 i = fGestures ? kKeyboard : 0; i < kButtonCount; i++) {
		BRect frame = _ButtonFrame(i);
		if (i == fPressed) {
			SetHighColor(Theme::kSurfaceRaised);
			float radius = std::min(frame.Width(), frame.Height()) / 2 - S(4);
			FillEllipse(BPoint((frame.left + frame.right) / 2,
				(frame.top + frame.bottom) / 2), radius * 1.3f, radius);
		}
		float glyph = S(i == kKeyboard ? 26 : 30);
		BRect icon(0, 0, glyph, glyph);
		icon.OffsetTo(frame.left + (frame.Width() - glyph) / 2,
			frame.top + (frame.Height() - glyph) / 2);
		draw_glyph(this, kGlyphs[i], icon,
			i == kKeyboard ? Theme::kTextDim : Theme::kText);
	}
}


void
NavBarView::MouseDown(BPoint where)
{
	fPressed = _ButtonAt(where);
	fTracking = true;
	fRaisedAt = 0;
	fDownPoint = where;
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
	Invalidate();
}


void
NavBarView::MouseMoved(BPoint where, uint32 transit,
	const BMessage* dragMessage)
{
	if (fGestures) {
		if (fTracking && fDownPoint.y - where.y >= swipe_distance()) {
			if (fRaisedAt == 0) {
				fRaisedAt = system_time();
				BMessage hold('nHld');
				hold.AddInt64("raised", fRaisedAt);
				BMessageRunner::StartSending(BMessenger(this), &hold, 260000, 1);
			}
		} else
			fRaisedAt = 0;
		return;
	}
	// Swiping up from the panel opens the task switcher.
	if (fPressed != kNone && fDownPoint.y - where.y > swipe_distance()) {
		fPressed = kNone;
		Invalidate();
		be_app->PostMessage(kMsgShowTasks);
	}
}


void
NavBarView::MessageReceived(BMessage* message)
{
	if (message->what == 'nHld') {
		if (fGestures && fTracking && fRaisedAt != 0
			&& message->GetInt64("raised", 0) == fRaisedAt) {
			fTracking = false;
			be_app->PostMessage(kMsgSwipeUp);
		}
		return;
	}
	BView::MessageReceived(message);
}


void
NavBarView::MouseUp(BPoint where)
{
	int32 pressed = fPressed;
	fPressed = kNone;
	Invalidate();
	if (!fTracking)
		return;
	fTracking = false;
	if (fGestures && fDownPoint.y - where.y >= swipe_distance()
		&& fDownPoint.y - where.y > fabsf(where.x - fDownPoint.x)) {
		be_app->PostMessage(kMsgSwipeUp);
		return;
	}
	if (fGestures && fabsf(where.x - fDownPoint.x) > S(72)
		&& fabsf(where.y - fDownPoint.y) < swipe_distance()) {
		BMessage switchApp(kMsgSwitchApp);
		switchApp.SetInt32("direction", where.x < fDownPoint.x ? 1 : -1);
		be_app->PostMessage(&switchApp);
		return;
	}
	if (fGestures && pressed != kKeyboard) {
		if (pressed == kHome && _ButtonAt(where) == kHome)
			be_app->PostMessage(kMsgShowTasks);
		return;
	}
	if (pressed == kNone || _ButtonAt(where) != pressed)
		return;

	switch (pressed) {
		case kTasks:
			be_app->PostMessage(kMsgShowTasks);
			break;
		case kHome:
			be_app->PostMessage(kMsgGoHome);
			break;
		case kClose:
			be_app->PostMessage(kMsgCloseActive);
			break;
		case kKeyboard:
			be_app->PostMessage(kMsgToggleKeyboard);
			break;
	}
}


BRect
NavBarView::_ButtonFrame(int32 button) const
{
	BRect bounds = Bounds();
	// Reserve the keyboard corner before placing the other buttons. On a
	// phone the wide tablet hit area for Close would cover the keyboard.
	float keyboard = bounds.right - S(64) + 1;
	if (button == kKeyboard)
		return BRect(keyboard, bounds.top, bounds.right, bounds.bottom);

	float middle = floorf((bounds.left + bounds.right + 1) / 2);
	float spacing = std::min(S(200), floorf((keyboard - middle) * 2 / 3));
	float width = std::min(S(160), spacing);
	float center = middle + (button - kHome) * spacing;
	float left = center - floorf(width / 2);
	return BRect(left, bounds.top, left + width - 1, bounds.bottom);
}


int32
NavBarView::_ButtonAt(BPoint where) const
{
	for (int32 i = 0; i < kButtonCount; i++) {
		if (_ButtonFrame(i).Contains(where))
			return i;
	}
	return kNone;
}
