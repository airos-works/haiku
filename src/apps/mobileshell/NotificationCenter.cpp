/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#include "NotificationCenter.h"

#include "Theme.h"

#include <Application.h>
#include <NotificationActions.h>
#include <MobileKit.h>
#include <Window.h>

#include <algorithm>


void
NoticeRow::Draw(BView* view, BRect frame) const
{
	frame.InsetBy(Theme::S(14), 0);
	BFont font(be_bold_font);
	font.SetSize(Theme::F(18));
	BString text(title);
	font.TruncateString(&text, B_TRUNCATE_END, frame.Width());
	view->SetFont(&font);
	view->SetHighColor(Theme::kText);
	view->DrawString(text.String(), BPoint(frame.left, frame.top + Theme::S(25)));
	font = *be_plain_font;
	font.SetSize(Theme::F(16));
	text = detail;
	text.ReplaceAll("\n", " ");
	font.TruncateString(&text, B_TRUNCATE_END, frame.Width());
	view->SetFont(&font);
	view->SetHighColor(Theme::kTextDim);
	view->DrawString(text.String(), BPoint(frame.left, frame.top + Theme::S(49)));
}


const MobileNotice*
NotificationCenter::Find(int64 serial) const
{
	for (const MobileNotice& n : fNotices) {
		if (n.row.serial == serial)
			return &n;
	}
	return NULL;
}


const MobileNotice&
NotificationCenter::Add(const BMessage& archive)
{
	BString id = archive.GetString("_messageID", "");
	if (!id.IsEmpty()) {
		auto old = std::find_if(fNotices.begin(), fNotices.end(),
			[&](const MobileNotice& notice) {
				return id == notice.archive.GetString("_messageID", "")
					&& strcmp(archive.GetString("_signature", ""),
						notice.archive.GetString("_signature", "")) == 0
					&& strcmp(archive.GetString("_group", ""),
						notice.archive.GetString("_group", "")) == 0;
			});
		if (old != fNotices.end())
			fNotices.erase(old);
	}
	if (fNotices.size() >= 50)
		Remove(fNotices.back().row.serial, -1, false);

	NoticeRow row = { ++fSerial, archive.GetString("_title",
		archive.GetString("_appname", "")), archive.GetString("_content", "") };
	if (archive.GetInt32("_type", -1) == B_PROGRESS_NOTIFICATION) {
		row.detail << "  " << (int32)roundf(archive.GetFloat("_progress", 0) * 100) << "%";
	}
	fNotices.insert(fNotices.begin(), { row, archive });
	return fNotices.front();
}


void
NotificationCenter::Remove(int64 serial, int32 button, bool byUser)
{
	auto it = std::find_if(fNotices.begin(), fNotices.end(),
		[serial](const MobileNotice& n) { return n.row.serial == serial; });
	if (it == fNotices.end())
		return;
	BMessage archive(it->archive);
	fNotices.erase(it);

	BMessenger target;
	archive.FindMessenger("_reply:target", &target);
	BMessage reply;
	if (button >= 0) {
		if (archive.FindMessage("_reply:activated", &reply) == B_OK) {
			reply.SetInt32("button", button);
			target.SendMessage(&reply, (BHandler*)NULL, 100000);
		} else if (button == 0) {
			BNotification notification(&archive);
			LaunchNotification(notification, true);
		}
	}
	if (archive.FindMessage("_reply:closed", &reply) == B_OK) {
		reply.SetBool("by_user", byUser);
		target.SendMessage(&reply, (BHandler*)NULL, 100000);
	}
}


void
NotificationCenter::Clear(bool byUser)
{
	fPending = -1;
	while (!fNotices.empty())
		Remove(fNotices.back().row.serial, -1, byUser);
}


void
NotificationCenter::CommitDismissal()
{
	if (fPending >= 0)
		Remove(fPending, -1, true);
	fPending = -1;
}


std::vector<NoticeRow>
NotificationCenter::Rows() const
{
	std::vector<NoticeRow> rows;
	for (const MobileNotice& notice : fNotices)
		if (notice.row.serial != fPending)
			rows.push_back(notice.row);
	return rows;
}


std::map<BString, int32>
NotificationCenter::Counts() const
{
	std::map<BString, int32> counts;
	for (const MobileNotice& n : fNotices) {
		if (n.row.serial == fPending)
			continue;
		BString signature(n.archive.GetString("_signature", ""));
		if (!signature.IsEmpty())
			counts[signature.ToLower()]++;
	}
	return counts;
}


NotificationBanner::NotificationBanner(BRect frame)
	:
	BView(frame, "notification banner", B_FOLLOW_ALL, B_WILL_DRAW)
{
	SetViewColor(Theme::kSurfaceRaised);
}


void
NotificationBanner::SetNotice(const MobileNotice& notice, bool undo)
{
	fRow = notice.row;
	fExpanded = false;
	fPressed = -1;
	fOffset = 0;
	fUndo = undo;
	fActions.clear();
	if (undo) {
		fRow.title = "Notification dismissed";
		fRow.detail = notice.row.title;
		fActions.push_back(BMobileKit::Detail::KitString("Undo"));
	} else {
		const char* label;
		for (int i = 0; i < 3 && notice.archive.FindString("_buttons", i, &label) == B_OK; i++)
			fActions.push_back(label);
	}
	Window()->ResizeTo(Bounds().Width(), Height(Bounds().Width()));
	Invalidate();
}


// Measure and draw with the same wrapping, keeping the first line clear
// of the disclosure button. Recalculate at the new width on rotation.
int32
NotificationBanner::_DetailLines(float width, BView* view) const
{
	BString remaining(fRow.detail);
	remaining.ReplaceAll("\n", " ");
	BFont font(be_plain_font);
	font.SetSize(Theme::F(16));
	if (view != NULL) {
		view->SetFont(&font);
		view->SetHighColor(Theme::kText);
	}
	int32 i = 0;
	for (; i < 4 && remaining.Length(); i++) {
		BString line(remaining);
		font.TruncateString(&line, B_TRUNCATE_END, width - Theme::S(i == 0 ? 96 : 28));
		if (i != 3 && line.Length() < remaining.Length()) {
			line.ReplaceLast("…", "");
			int32 space = line.FindLast(' ');
			if (space > 0)
				line.Truncate(space);
		}
		if (view != NULL)
			view->DrawString(line.String(), BPoint(Theme::S(14), Theme::S(50 + i * 24)));
		remaining.Remove(0, line.Length()).Trim();
	}
	return i;
}


float
NotificationBanner::Height(float width) const
{
	if (!fExpanded)
		return Theme::S(68) - 1;
	int32 lines = std::max<int32>(1, _DetailLines(width, NULL));
	return Theme::S(40 + lines * 24 + (fActions.empty() ? 0 : 68)) - 1;
}


BRect
NotificationBanner::_ActionFrame(int32 index) const
{
	BRect frame = Bounds();
	if (!fExpanded) {
		frame.left = frame.right - Theme::S(fUndo ? 114 : 68);
		return frame;
	}
	float width = frame.Width() / fActions.size();
	frame.left += floorf(index * width);
	frame.right = frame.left + floorf(width) - 1;
	frame.top = frame.bottom - Theme::S(65);
	return frame;
}


int32
NotificationBanner::_Hit(BPoint where) const
{
	if (!Bounds().Contains(where))
		return -1;
	if (fExpanded) {
		for (size_t i = 0; i < fActions.size(); i++) {
			if (_ActionFrame(i).Contains(where))
				return i + 1;
		}
	}
	if (where.x >= Bounds().right - Theme::S(fUndo ? 114 : 68))
		return fUndo ? 1 : -2;
	return 0;
}


void
NotificationBanner::Draw(BRect)
{
	using namespace BMobileKit;
	BRect frame = Bounds();
	if (fOffset != 0) {
		SetHighColor(Theme::kPanel);
		FillRect(frame);
		SetOrigin(roundf(fOffset), 0);
	}
	SetHighColor(fPressed >= 0 && fHit == 0 ? Theme::kSurface : Theme::kSurfaceRaised);
	FillRect(frame);
	frame.right -= Theme::S(fUndo ? 114 : 68);
	NoticeRow row(fRow);
	if (fExpanded)
		row.detail.Truncate(0);
	row.Draw(this, frame);
	if (!fUndo) {
		BRect icon(0, 0, Theme::S(28), Theme::S(28));
		icon.OffsetTo(Bounds().right - Theme::S(48), Theme::S(18));
		DrawGlyph(this, fExpanded ? B_GLYPH_REMOVE : B_GLYPH_ADD, icon,
			fPressed >= 0 && fHit == -2 ? Theme::kWarning : Theme::kText);
	}
	if (fExpanded)
		_DetailLines(Bounds().Width(), this);
	if (fUndo || fExpanded) {
		BFont font(be_bold_font);
		font.SetSize(Theme::F(16));
		SetFont(&font);
		for (int32 i = 0; i < (int32)fActions.size(); i++) {
			BRect button = _ActionFrame(i).InsetByCopy(Theme::S(6), Theme::S(8));
			SetHighColor(fPressed >= 0 && fHit == i + 1 ? Theme::kAccent : Theme::kSurface);
			FillRoundRect(button, Theme::Corner(), Theme::Corner());
			DrawCentered(this, fActions[i].String(), button.InsetByCopy(Theme::S(8), 0),
				Theme::kText, make_color(0, 0, 0, 0));
		}
	}
	SetOrigin(0, 0);
}


void
NotificationBanner::MouseDown(BPoint where)
{
	fPressed = fRow.serial;
	fDown = where;
	fHit = _Hit(where);
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
	Invalidate();
}


void
NotificationBanner::MouseMoved(BPoint where, uint32, const BMessage*)
{
	if (fPressed < 0 || fUndo)
		return;
	fOffset = where.x - fDown.x;
	Invalidate();
}


void
NotificationBanner::_Swipe()
{
	if (!fUndo && fabsf(fOffset) > Bounds().Width() * 0.35f) {
		BMessage dismiss(kDismissNotice);
		dismiss.SetInt64("serial", fRow.serial);
		be_app->PostMessage(&dismiss);
	}
	fOffset = 0;
	Invalidate();
}


void
NotificationBanner::MouseUp(BPoint where)
{
	if (fPressed != fRow.serial)
		return;
	fPressed = -1;
	Invalidate();
	if (fabsf(fOffset) > Theme::S(8)) {
		_Swipe();
		return;
	}
	fOffset = 0;
	if (fHit != _Hit(where) || fHit == -1)
		return;
	if (fHit == -2) {
		fExpanded = !fExpanded;
		Window()->ResizeTo(Bounds().Width(), Height(Bounds().Width()));
		BMessage resize(kResizeNotice);
		resize.SetInt64("serial", fRow.serial);
		be_app->PostMessage(&resize);
		return;
	}
	if (fUndo && fHit != 1)
		return;
	BMessage action(fUndo ? kRestoreNotice : fHit > 0 ? kChooseNotice : kOpenNotice);
	action.SetInt64("serial", fRow.serial);
	action.SetInt32("button", fHit);
	action.SetPoint("where", ConvertToScreen(where));
	be_app->PostMessage(&action);
}


void
NotificationBanner::MessageReceived(BMessage* message)
{
	if (message->what == B_MOUSE_WHEEL_CHANGED && !fUndo) {
		if (!message->GetBool("be:wheel_momentum", false))
			fOffset -= message->GetFloat("be:wheel_pixel_delta_x", 0);
		if (message->GetInt32("be:wheel_phase", 0) == BMobileKit::Detail::kWheelPhaseEnded
			|| message->GetBool("be:wheel_momentum", false))
			_Swipe();
		Invalidate();
		return;
	}
	BView::MessageReceived(message);
}
