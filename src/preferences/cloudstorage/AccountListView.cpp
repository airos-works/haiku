/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "AccountListView.h"

#include <string.h>

#include <ControlLook.h>

#include <CloudStorage.h>

#include "Providers.h"
#include "Utilities.h"


static void
draw_background(BView* owner, BListItem* item, BRect frame)
{
	rgb_color background = ui_color(B_LIST_BACKGROUND_COLOR);
	if (item->IsSelected())
		background = ui_color(B_LIST_SELECTED_BACKGROUND_COLOR);
	owner->SetLowColor(background);
	owner->FillRect(frame, B_SOLID_LOW);
}


// #pragma mark - AccountItem


AccountItem::AccountItem(const BMessage& account)
	:
	fAccount(account),
	fStatus(AccountStatusText(account)),
	fBaseline(0),
	fLineHeight(0)
{
}


const char*
AccountItem::ID() const
{
	return fAccount.GetString("id", "");
}


bool
AccountItem::SetAccount(const BMessage& account)
{
	BString status = AccountStatusText(account);
	bool changed = status != fStatus
		|| strcmp(account.GetString("name", ""),
			fAccount.GetString("name", "")) != 0
		|| account.GetInt32("state", 0) != fAccount.GetInt32("state", 0)
		|| account.GetInt64("last_sync", 0)
			!= fAccount.GetInt64("last_sync", 0);
	fAccount = account;
	fStatus = status;
	return changed;
}


void
AccountItem::Update(BView* owner, const BFont* font)
{
	BListItem::Update(owner, font);
	font_height height;
	font->GetHeight(&height);
	fLineHeight = ceilf(height.ascent + height.descent + height.leading);
	fBaseline = ceilf(height.ascent);
	float padding = be_control_look->DefaultLabelSpacing();
	SetHeight(2 * fLineHeight + 2 * padding);
}


void
AccountItem::DrawItem(BView* owner, BRect frame, bool complete)
{
	draw_background(owner, this, frame);

	float padding = be_control_look->DefaultLabelSpacing();
	BRect badge(frame.left + padding, frame.top + padding,
		frame.left + padding + 2 * fLineHeight, frame.bottom - padding);
	DrawProviderBadge(owner, badge,
		FindCloudProvider(fAccount.GetString("provider", "")));

	rgb_color text = ui_color(IsSelected()
		? B_LIST_SELECTED_ITEM_TEXT_COLOR : B_LIST_ITEM_TEXT_COLOR);
	float left = badge.left + badge.Height() + 1.5f * padding;
	float width = frame.right - padding - left;

	BFont bold(be_bold_font);
	BFont plain;
	owner->GetFont(&plain);
	bold.SetSize(plain.Size());
	owner->SetFont(&bold);
	owner->SetHighColor(text);
	BString name(fAccount.GetString("name", ""));
	owner->TruncateString(&name, B_TRUNCATE_END, width);
	owner->DrawString(name, BPoint(left, frame.top + padding + fBaseline));
	owner->SetFont(&plain);

	// a dot in the state's color, then what the state is
	float dot = floorf(fLineHeight * 0.45f);
	BRect circle(left, 0, left + dot, 0);
	circle.top = frame.top + padding + fLineHeight
		+ floorf((fLineHeight - dot) / 2);
	circle.bottom = circle.top + dot;
	owner->SetHighColor(AccountStatusColor(fAccount));
	owner->FillEllipse(circle);

	owner->SetHighColor(tint_color(text, IsSelected() ? B_NO_TINT : 0.75f));
	if (!IsSelected()) {
		rgb_color soft = mix_color(ui_color(B_LIST_ITEM_TEXT_COLOR),
			ui_color(B_LIST_BACKGROUND_COLOR), 90);
		owner->SetHighColor(soft);
	}
	BString status(fStatus);
	owner->TruncateString(&status, B_TRUNCATE_END, width - dot - padding);
	owner->DrawString(status, BPoint(circle.right + padding,
		frame.top + padding + fLineHeight + fBaseline));
}


// #pragma mark - ProviderItem


ProviderItem::ProviderItem(int32 index)
	:
	fIndex(index),
	fBaseline(0)
{
}


void
ProviderItem::Update(BView* owner, const BFont* font)
{
	BListItem::Update(owner, font);
	font_height height;
	font->GetHeight(&height);
	float line = ceilf(height.ascent + height.descent + height.leading);
	float padding = be_control_look->DefaultLabelSpacing();
	SetHeight(line + 2 * padding);
	fBaseline = padding + ceilf(height.ascent);
}


void
ProviderItem::DrawItem(BView* owner, BRect frame, bool complete)
{
	draw_background(owner, this, frame);
	const cloud_provider* provider = CloudProviderAt(fIndex);
	if (provider == NULL)
		return;
	float padding = be_control_look->DefaultLabelSpacing();
	BRect badge(frame.left + padding, frame.top + padding / 2,
		frame.left + padding + frame.Height() - padding,
		frame.bottom - padding / 2);
	DrawProviderBadge(owner, badge, provider);
	owner->SetHighColor(ui_color(IsSelected()
		? B_LIST_SELECTED_ITEM_TEXT_COLOR : B_LIST_ITEM_TEXT_COLOR));
	owner->DrawString(provider->name,
		BPoint(badge.left + badge.Height() + 1.5f * padding,
			frame.top + fBaseline));
}


// #pragma mark - AccountListView


AccountListView::AccountListView(const char* name)
	:
	BListView(name, B_SINGLE_SELECTION_LIST)
{
}


BSize
AccountListView::MinSize()
{
	return BSize(be_plain_font->StringWidth("M") * 17,
		be_plain_font->Size() * 14);
}


const char*
AccountListView::SelectedID() const
{
	AccountItem* item = dynamic_cast<AccountItem*>(
		ItemAt(CurrentSelection()));
	return item != NULL ? item->ID() : NULL;
}


void
AccountListView::SelectID(const char* id)
{
	for (int32 i = 0; i < CountItems(); i++) {
		AccountItem* item = dynamic_cast<AccountItem*>(ItemAt(i));
		if (item != NULL && id != NULL && strcmp(item->ID(), id) == 0) {
			Select(i);
			ScrollToSelection();
			return;
		}
	}
}


void
AccountListView::SetAccounts(const BMessage& state)
{
	// Items stay for the accounts that stay: the selection and the scroll
	// position are the user's.
	BMessage account;
	int32 index = 0;
	for (; state.FindMessage("account", index, &account) == B_OK; index++) {
		const char* id = account.GetString("id", "");
		AccountItem* item = dynamic_cast<AccountItem*>(ItemAt(index));
		if (item != NULL && strcmp(item->ID(), id) == 0) {
			if (item->SetAccount(account))
				InvalidateItem(index);
			continue;
		}
		// somewhere further down, or new
		int32 found = -1;
		for (int32 i = index + 1; i < CountItems(); i++) {
			AccountItem* other = dynamic_cast<AccountItem*>(ItemAt(i));
			if (other != NULL && strcmp(other->ID(), id) == 0) {
				found = i;
				break;
			}
		}
		if (found >= 0) {
			MoveItem(found, index);
			((AccountItem*)ItemAt(index))->SetAccount(account);
			InvalidateItem(index);
		} else
			AddItem(new AccountItem(account), index);
	}
	while (CountItems() > index)
		delete RemoveItem(CountItems() - 1);
}
