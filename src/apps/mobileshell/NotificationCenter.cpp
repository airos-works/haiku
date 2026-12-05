/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#include "NotificationCenter.h"

#include "Theme.h"

#include <Application.h>
#include <NotificationActions.h>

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
	while (!fNotices.empty())
		Remove(fNotices.back().row.serial, -1, byUser);
}


std::vector<NoticeRow>
NotificationCenter::Rows() const
{
	std::vector<NoticeRow> rows;
	for (const MobileNotice& notice : fNotices)
		rows.push_back(notice.row);
	return rows;
}


std::map<BString, int32>
NotificationCenter::Counts() const
{
	std::map<BString, int32> counts;
	for (const MobileNotice& n : fNotices) {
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
NotificationBanner::SetNotice(const NoticeRow& row)
{
	fRow = row;
	Invalidate();
}


void
NotificationBanner::Draw(BRect)
{
	fRow.Draw(this, Bounds());
}


void
NotificationBanner::MouseDown(BPoint)
{
	fPressed = fRow.serial;
	SetMouseEventMask(B_POINTER_EVENTS);
}


void
NotificationBanner::MouseUp(BPoint where)
{
	if (fPressed == fRow.serial && Bounds().Contains(where)) {
		BMessage open(kOpenNotice);
		open.AddInt64("serial", fPressed);
		open.AddPoint("where", ConvertToScreen(where));
		be_app->PostMessage(&open);
	}
	fPressed = -1;
}
