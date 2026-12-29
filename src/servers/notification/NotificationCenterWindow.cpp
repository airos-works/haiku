/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#include "NotificationCenterWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <DateTimeFormat.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <ScrollView.h>
#include <StringView.h>
#include <TextView.h>

#include <map>

#include "NotificationView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "NotificationCenterWindow"

enum {
	kFilter = 'ncFi',
	kSelect = 'ncSe',
	kOpen = 'ncOp',
	kDismiss = 'ncDi',
	kClear = 'ncCl'
};


class HistoryItem : public BListItem {
public:
	HistoryItem(int64 id, BString title, BString source, BString time)
		:
		serial(id),
		fTitle(title),
		fSource(source),
		fTime(time)
	{
		fTitle.ReplaceAll("\n", " ");
	}

	virtual void Update(BView* owner, const BFont* font)
	{
		BListItem::Update(owner, font);
		fLine = Height();
		SetHeight(3 * fLine);
	}

	virtual void DrawItem(BView* owner, BRect frame, bool complete)
	{
		owner->PushState();
		owner->SetLowUIColor(IsSelected() ? B_LIST_SELECTED_BACKGROUND_COLOR
			: B_LIST_BACKGROUND_COLOR);
		owner->SetHighUIColor(IsSelected() ? B_LIST_SELECTED_ITEM_TEXT_COLOR
			: B_LIST_ITEM_TEXT_COLOR);
		owner->FillRect(frame, B_SOLID_LOW);
		frame.InsetBy(fLine / 2, 0);
		BString title(fTitle);
		be_bold_font->TruncateString(&title, B_TRUNCATE_END, frame.Width());
		owner->SetFont(be_bold_font);
		owner->DrawString(title.String(), BPoint(frame.left, frame.top + 1.2f * fLine));
		owner->SetFont(be_plain_font);
		float x = frame.right - be_plain_font->StringWidth(fTime.String());
		float y = frame.top + 2.4f * fLine;
		BString source(fSource);
		be_plain_font->TruncateString(&source, B_TRUNCATE_END, x - frame.left - fLine);
		owner->DrawString(source.String(), BPoint(frame.left, y));
		owner->DrawString(fTime.String(), BPoint(x, y));
		owner->PopState();
	}

	int64 serial;

private:
	float fLine;
	BString fTitle;
	BString fSource;
	BString fTime;
};


NotificationCenterWindow::NotificationCenterWindow(BMessenger owner)
	:
	BWindow(BRect(0, 0, 44 * be_plain_font->Size(), 38 * be_plain_font->Size()),
		B_TRANSLATE("Notification Center"), B_TITLED_WINDOW,
		B_AUTO_UPDATE_SIZE_LIMITS | B_ASYNCHRONOUS_CONTROLS | B_CLOSE_ON_ESCAPE),
	fOwner(owner)
{
	fApps = new BPopUpMenu(B_TRANSLATE("All applications"));
	fStatus = new BStringView("status", "");
	fList = new BListView("notifications");
	fList->SetSelectionMessage(new BMessage(kSelect));
	fList->SetInvocationMessage(new BMessage(kOpen));
	fDetail = new BTextView("detail");
	fDetail->MakeEditable(false);
	fDetail->SetInsets(8, 6, 8, 6);
	fClear = new BButton(B_TRANSLATE("Clear all"), new BMessage(kClear));
	fDismiss = new BButton(B_TRANSLATE("Dismiss"), new BMessage(kDismiss));
	fOpen = new BButton(B_TRANSLATE("Open"), new BMessage(kOpen));
	fActions = new BMenuField("", new BPopUpMenu(B_TRANSLATE("Actions"), false, false));

	float unit = be_plain_font->Size();
	fList->SetExplicitMinSize(BSize(30 * unit, 10 * unit));
	fDetail->SetExplicitMinSize(BSize(30 * unit, 5 * unit));
	BLayoutBuilder::Group<>(this, B_VERTICAL)
		.SetInsets(B_USE_WINDOW_SPACING)
		.AddGroup(B_HORIZONTAL)
			.Add(new BMenuField(B_TRANSLATE("Show:"), fApps))
			.AddGlue()
			.Add(fStatus)
		.End()
		.Add(new BScrollView("list scroll", fList, 0, false, true), 3)
		.Add(new BScrollView("detail scroll", fDetail, 0, false, true), 1)
		.AddGroup(B_HORIZONTAL)
			.Add(fClear)
			.AddGlue()
			.Add(fActions)
			.Add(fDismiss)
			.Add(fOpen)
		.End();

	fList->MakeFocus();
	CenterOnScreen();
}


NotificationCenterWindow::~NotificationCenterWindow()
{
	while (BListItem* item = fList->RemoveItem(int32(0)))
		delete item;
}


bool
NotificationCenterWindow::QuitRequested()
{
	if (!IsHidden())
		Hide();
	fFilter.Truncate(0);
	Refresh(NotificationHistory::Entries(), false);
	return false;
}


void
NotificationCenterWindow::Refresh(const NotificationHistory::Entries& entries, bool quiet)
{
	fStatus->SetText(quiet ? B_TRANSLATE("Do Not Disturb") : "");
	fRows.clear();
	std::map<BString, BString> apps;
	BDateTimeFormat format;
	for (const NotificationEntry& entry : entries) {
		const BMessage& archive = entry.archive;
		Row row;
		row.serial = entry.serial;
		row.signature = archive.GetString("_signature", "");
		row.source = archive.GetString("_appname", row.signature.String());
		if (!row.signature.IsEmpty())
			apps[row.signature] = row.source;
		BString group(archive.GetString("_group", ""));
		if (!group.IsEmpty() && group != row.source)
			row.source << " — " << group;
		row.title = entry.title.IsEmpty() ? row.source : entry.title;
		row.detail = entry.detail;
		format.Format(row.time, entry.received, B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT);
		const char* label;
		for (int32 i = 0; archive.FindString("_buttons", i, &label) == B_OK; i++)
			row.buttons.push_back(label);
		fRows.push_back(row);
	}

	if (apps.find(fFilter) == apps.end())
		fFilter.Truncate(0);
	fApps->RemoveItems(0, fApps->CountItems(), true);
	BMenuItem* all = new BMenuItem(B_TRANSLATE("All applications"), new BMessage(kFilter));
	fApps->AddItem(all);
	all->SetMarked(fFilter.IsEmpty());
	for (const auto& app : apps) {
		BMessage* message = new BMessage(kFilter);
		message->AddString("signature", app.first);
		BMenuItem* item = new BMenuItem(app.second, message);
		fApps->AddItem(item);
		item->SetMarked(fFilter == app.first);
	}
	fApps->SetTargetForItems(this);
	_Filter();
}


void
NotificationCenterWindow::_Filter()
{
	HistoryItem* old = static_cast<HistoryItem*>(fList->ItemAt(fList->CurrentSelection()));
	int64 selected = old != NULL ? old->serial : -1;
	while (BListItem* item = fList->RemoveItem(int32(0)))
		delete item;
	int32 index = 0;
	for (const Row& row : fRows) {
		if (!fFilter.IsEmpty() && fFilter != row.signature)
			continue;
		if (row.serial == selected)
			index = fList->CountItems();
		fList->AddItem(new HistoryItem(row.serial, row.title, row.source, row.time));
	}
	fClear->SetLabel(fFilter.IsEmpty() ? B_TRANSLATE("Clear all") : B_TRANSLATE("Clear app"));
	fClear->SetEnabled(fList->CountItems() > 0);
	if (fList->CountItems() > 0) {
		fList->Select(index);
		fList->ScrollToSelection();
	}
	_Select();
}


const NotificationCenterWindow::Row*
NotificationCenterWindow::_Selected() const
{
	HistoryItem* item = static_cast<HistoryItem*>(fList->ItemAt(fList->CurrentSelection()));
	if (item != NULL) {
		for (const Row& row : fRows) {
			if (row.serial == item->serial)
				return &row;
		}
	}
	return NULL;
}


void
NotificationCenterWindow::_Select()
{
	const Row* row = _Selected();
	fDismiss->SetEnabled(row != NULL);
	fOpen->SetEnabled(row != NULL);
	BMenu* menu = fActions->Menu();
	menu->RemoveItems(0, menu->CountItems(), true);
	if (row != NULL) {
		BString text(row->title);
		if (!row->detail.IsEmpty())
			text << "\n" << row->detail;
		fDetail->SetText(text);
		int32 button = 0;
		for (const BString& label : row->buttons) {
			BMessage* message = new BMessage(kOpen);
			message->AddInt64("serial", row->serial);
			message->AddInt32("button", ++button);
			menu->AddItem(new BMenuItem(label, message));
		}
		menu->SetTargetForItems(this);
	} else
		fDetail->SetText(fRows.empty() ? B_TRANSLATE("No notifications") : "");
	fActions->SetEnabled(menu->CountItems() > 0);
}


void
NotificationCenterWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kFilter:
			fFilter = message->GetString("signature", "");
			_Filter();
			break;
		case kSelect:
			_Select();
			break;
		case kClear:
		case kDismiss:
		case kOpen:
		{
			BMessage finish(kFinishNotice);
			finish.AddBool("center", true);
			if (message->what == kClear) {
				// Clear exactly the entries visible when the user clicked.
				for (const Row& row : fRows) {
					if (fFilter.IsEmpty() || fFilter == row.signature)
						finish.AddInt64("serial", row.serial);
				}
			} else {
				const Row* row = _Selected();
				if (row == NULL)
					break;
				finish.AddInt64("serial", message->GetInt64("serial", row->serial));
				if (message->what == kOpen)
					finish.AddInt32("button", message->GetInt32("button", 0));
			}
			fOwner.SendMessage(&finish, (BHandler*)NULL, 100000);
			break;
		}
		default:
			BWindow::MessageReceived(message);
	}
}
