/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef MOBILE_NOTIFICATION_CENTER_H
#define MOBILE_NOTIFICATION_CENTER_H

#include "Panels.h"

#include <Message.h>
#include <String.h>
#include <map>
#include <vector>


// The drawer takes a snapshot under its own window lock. Events identify the
// notification by serial, so a replacement cannot receive a stale tap.
struct NoticeRow {
	int64 serial;
	BString title;
	BString detail;

	void Draw(BView* view, BRect frame) const;
};

struct MobileNotice {
	NoticeRow row;
	BMessage archive;
};

class NotificationCenter {
public:
	const MobileNotice* Find(int64 serial) const;
	const MobileNotice& Add(const BMessage& archive);
	void Remove(int64 serial, int32 button, bool byUser);
	void Clear(bool byUser);
	void Defer(int64 serial) { fPending = serial; }
	int64 Pending() const { return fPending; }
	void CommitDismissal();
	std::vector<NoticeRow> Rows() const;
	std::map<BString, int32> Counts() const;

private:
	std::vector<MobileNotice> fNotices;
	int64 fSerial = 0;
	int64 fPending = -1;
};

class NotificationBanner : public BView {
public:
	NotificationBanner(BRect frame);
	void SetNotice(const MobileNotice& notice, bool undo = false);
	float Height(float width) const;
	virtual void MessageReceived(BMessage* message);
	virtual void MouseMoved(BPoint where, uint32 transit, const BMessage* drag);
	virtual void Draw(BRect update);
	virtual void MouseDown(BPoint where);
	virtual void MouseUp(BPoint where);

private:
	int32 _DetailLines(float width, BView* view) const;
	BRect _ActionFrame(int32 index) const;
	int32 _Hit(BPoint where) const;
	void _Swipe();

	NoticeRow fRow = {};
	std::vector<BString> fActions;
	bool fExpanded = false;
	bool fUndo = false;
	BPoint fDown;
	float fOffset = 0;
	int32 fHit = -1;
	int64 fPressed = -1;
};

enum {
	kOpenNotice = 'nOpn',
	kDismissNotice = 'nDis',
	kRestoreNotice = 'nRes',
	kResizeNotice = 'nSiz',
	kChooseNotice = 'nAct',
	kClearNotices = 'nClr'
};

#endif
