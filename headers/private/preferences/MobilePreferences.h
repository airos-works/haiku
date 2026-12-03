/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */
#ifndef _MOBILE_PREFERENCES_H
#define _MOBILE_PREFERENCES_H

/*	The touch layout the preferences panels share in air/OS Mobile, after the
	iPhone's Settings: pages of grouped table rows (switches, values with
	chevrons, check-mark choices) under a metal bar, drilling down with Back.
	On a tablet a panel with sections shows its first page as a column on
	the left and the section on show to its right.

	A panel builds its desktop window as before, puts both its desktop view
	and a Navigator in the window, and switches between them with a
	Presentation from its BMobileKit::PrepareWindow() callback. The rows
	act on the desktop controls or the panel's own settings code, so the
	logic stays in one place; Refresh the pages after a change.
*/

#include <MobileKit.h>

#include <CardLayout.h>
#include <GroupLayout.h>
#include <LayoutBuilder.h>
#include <Menu.h>
#include <MenuItem.h>
#include <SpaceLayoutItem.h>
#include <String.h>
#include <View.h>
#include <Window.h>

#include <algorithm>
#include <functional>


namespace BMobilePreferences {

using namespace BMobileKit;


enum {
	B_MOBILE_PAGE_BACK = 'mpBk'		// "page": pointer to the page
};


// A page: a metal bar with a Back button (named after the page it returns
// to) and the title, over a table, or over other content.
class Page : public BGroupView {
public:
	Page(const char* id, const char* title, BView* content = NULL,
		TableView* table = NULL)
		:
		BGroupView(id, B_VERTICAL, 0),
		fId(id),
		fTable(table),
		fTarget(NULL)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		fBar = new MetalBar("page bar", B_MOBILE_TOP_BAR);
		BMessage* back = new BMessage(B_MOBILE_PAGE_BACK);
		back->AddPointer("page", this);
		fBack = new MetalButton("back", "", back, B_BACK_BUTTON);
		fTitle = new TitleView("title", title);
		fEnd = new BGroupView("end", B_HORIZONTAL, 0);
		fEnd->SetViewColor(B_TRANSPARENT_COLOR);
		fEnd->SetFlags(fEnd->Flags() & ~B_WILL_DRAW);
		BLayoutBuilder::Group<>(fBar->GroupLayout())
			.Add(fBack)
			.Add(fTitle, 1)
			.Add(fEnd);
		fBack->Hide();
		fEnd->Hide();

		if (content == NULL) {
			fTable = new TableView("table");
			content = Scroll("scroll", fTable);
		}
		BLayoutBuilder::Group<>(this)
			.Add(fBar)
			.Add(content, 1);
	}

	const char* Id() const { return fId.String(); }
	bool Is(const char* id) const { return fId == id; }
	TableView* Table() const { return fTable; }
	MetalBar* Bar() const { return fBar; }
	const char* Title() const { return fTitle->Title(); }
	void SetTitle(const char* title) { fTitle->SetTitle(title); }

	// Views at the end of the bar, such as a Done or an Add button.
	void AddBarView(BView* view)
	{
		fEnd->GroupLayout()->AddView(view);
		if (fEnd->IsHidden(fEnd))
			fEnd->Show();
	}

	// The Back button: shown with the previous page's title, or hidden.
	void SetBack(const char* label, BHandler* target)
	{
		fTarget = target;
		if (label == NULL) {
			if (!fBack->IsHidden(fBack))
				fBack->Hide();
			return;
		}
		fBack->SetLabel(label);
		if (fBack->IsHidden(fBack))
			fBack->Show();
		if (Window() != NULL && target != NULL)
			fBack->SetTarget(target);
	}

	virtual void AttachedToWindow()
	{
		BGroupView::AttachedToWindow();
		if (fTarget != NULL)
			fBack->SetTarget(fTarget);
		if (fTable != NULL && fTable->Parent() != NULL)
			fTable->Parent()->SetViewUIColor(B_LIST_BACKGROUND_COLOR);
	}

private:
	BString fId;
	MetalBar* fBar;
	MetalButton* fBack;
	TitleView* fTitle;
	BGroupView* fEnd;
	TableView* fTable;
	BHandler* fTarget;
};


// Rows, after the iPhone's Settings.
inline TableRow*
AddHeader(TableView* table, const char* title)
{
	TableRow* row = new TableRow(title);
	row->SetHeader(true);
	table->AddItem(row);
	return row;
}


inline TableRow*
AddRow(TableView* table, const char* title, const char* detail,
	BMessage* message, RowAccessory accessory = B_ROW_CHEVRON)
{
	TableRow* row = new TableRow(title, detail, message);
	row->SetAccessory(message != NULL ? accessory : B_ROW_NO_ACCESSORY);
	table->AddItem(row);
	return row;
}


// An ON/OFF switch: a tap sends the message, the owner flips the setting.
inline TableRow*
AddSwitch(TableView* table, const char* title, const char* detail, bool on,
	BMessage* message)
{
	TableRow* row = new TableRow(title, detail, message);
	row->SetAccessory(B_ROW_SWITCH);
	row->SetSwitch(on);
	table->AddItem(row);
	return row;
}


// One of a list of choices, with a check mark when it is the chosen one.
inline TableRow*
AddChoice(TableView* table, const char* title, bool chosen, BMessage* message,
	const char* detail = NULL)
{
	TableRow* row = new TableRow(title, detail, message);
	row->SetAccessory(chosen ? B_ROW_CHECK : B_ROW_NO_ACCESSORY);
	table->AddItem(row);
	return row;
}


// The items of a desktop pop-up menu as choices (not the disabled ones,
// nor those that send `skip`, such as an item that opens a dialog). A tap
// sends `what` with "menu" and "item"; hand that to InvokeMenuChoice(),
// which marks the item and invokes it, as choosing it from the menu does.
inline void
AddMenuChoices(TableView* table, BMenu* menu, uint32 what, uint32 skip = 0)
{
	for (int32 i = 0; i < menu->CountItems(); i++) {
		BMenuItem* item = menu->ItemAt(i);
		if (item->Label() == NULL || item->Label()[0] == '\0'
			|| !item->IsEnabled()
			|| (skip != 0 && item->Message() != NULL
				&& item->Message()->what == skip)) {
			continue;
		}
		BMessage* message = new BMessage(what);
		message->AddPointer("menu", menu);
		message->AddInt32("item", i);
		AddChoice(table, item->Label(), item->IsMarked(), message);
	}
}


inline bool
InvokeMenuChoice(const BMessage* message)
{
	BMenu* menu = NULL;
	if (message->FindPointer("menu", (void**)&menu) != B_OK || menu == NULL)
		return false;
	BMenuItem* item = menu->ItemAt(message->GetInt32("item", -1));
	if (item == NULL)
		return false;
	item->SetMarked(true);
	// (BMenuItem::Invoke() is protected; it is BInvoker's, virtual)
	static_cast<BInvoker*>(item)->Invoke();
	return true;
}


// The pages of a panel: one stack on a phone; on a tablet (when the panel
// asks for it) the first page as a column on the left and a second stack
// for the section on show on the right. The layout follows the width of
// the view, not the screen's: two columns from 18 touch targets on.
class Navigator : public BGroupView {
public:
	Navigator(const char* name, bool split)
		:
		BGroupView(name, B_HORIZONTAL, 0),
		fSplit(split),
		fCompact(true),
		fRoot(NULL)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		SetFlags(Flags() | B_FRAME_EVENTS);
		fMain = new NavigationView("main");
		fDetail = new NavigationView("detail");
		fDivider = new BView("divider", B_WILL_DRAW);
		rgb_color edge = CurrentSkin().barEdge;
		fDivider->SetViewColor(edge);
		fDivider->SetExplicitMinSize(BSize(0, B_SIZE_UNSET));
		fDivider->SetExplicitMaxSize(BSize(0, B_SIZE_UNLIMITED));
		BLayoutBuilder::Group<>(this)
			.Add(fMain, 1)
			.Add(fDivider)
			.Add(fDetail, 2);
		fDivider->Hide();
		fDetail->Hide();
		SetExplicitMinSize(BSize(TargetSize() * 5, TargetSize() * 4));
	}

	// The page for the panel's tablet layout to show on the right when it
	// opens or after a rotation.
	void SetDefaultDetail(std::function<Page*()> maker) { fDefault = maker; }

	// Called after a switch between the phone's and the tablet's layout,
	// once the pages are back at the root.
	void SetLayoutHook(std::function<void(bool compact)> hook)
		{ fLayoutHook = hook; }

	void SetRoot(Page* root)
	{
		fRoot = root;
		fMain->Push(root);
	}

	Page* Root() const { return fRoot; }
	bool IsCompact() const { return fCompact || !fSplit; }

	// Shows a page. On a phone it goes on top of the stack; on a tablet a
	// page opened from the root page replaces the section on the right,
	// one opened from a section goes on top of it.
	void Push(Page* page, Page* from = NULL)
	{
		if (IsCompact()) {
			Page* top = _Top(fMain);
			page->SetBack(top != NULL ? top->Title() : NULL, this);
			fMain->Push(page);
			return;
		}
		if (from == NULL || from == fRoot)
			_Clear(fDetail, 0);
		Page* top = _Top(fDetail);
		page->SetBack(top != NULL ? top->Title() : NULL, this);
		fDetail->Push(page);
	}

	// Back from the top page of the stack that holds `page`.
	bool Back(Page* page = NULL)
	{
		NavigationView* stack = page != NULL && _Holds(fDetail, page)
			? fDetail : fMain;
		return stack->Back();
	}

	// Back to the first page (and the default section on a tablet).
	void PopToRoot()
	{
		_Clear(fMain, 1);
		_Clear(fDetail, 0);
		if (!IsCompact() && fDefault)
			Push(fDefault(), fRoot);
	}

	// Every live page, the root first.
	void ForEachPage(std::function<void(Page*)> function)
	{
		for (NavigationView* stack : { fMain, fDetail }) {
			BCardLayout* layout = stack->CardLayout();
			for (int32 i = 0; i < layout->CountItems(); i++) {
				if (Page* page = dynamic_cast<Page*>(
						layout->ItemAt(i)->View())) {
					function(page);
				}
			}
		}
	}

	Page* FindPage(const char* id)
	{
		Page* found = NULL;
		ForEachPage([&](Page* page) {
			if (found == NULL && page->Is(id))
				found = page;
		});
		return found;
	}

	// The page on show in the stack where pages of the section go.
	Page* TopPage() const { return _Top(IsCompact() ? fMain : fDetail); }

	virtual void AttachedToWindow()
	{
		BGroupView::AttachedToWindow();
		_UpdateLayout(Bounds().Width());
	}

	virtual void FrameResized(float width, float height)
	{
		BGroupView::FrameResized(width, height);
		_UpdateLayout(width);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == B_MOBILE_PAGE_BACK) {
			Page* page = NULL;
			message->FindPointer("page", (void**)&page);
			Back(page);
			return;
		}
		BGroupView::MessageReceived(message);
	}

private:
	void _UpdateLayout(float width)
	{
		if (Window() == NULL)
			return;
		// two columns want more room than a tablet's minimum width
		bool compact = width < TargetSize() * 18;
		if (compact == fCompact && fMain->CardLayout()->CountItems() > 0
			&& (compact || !fSplit || fDetail->CardLayout()->CountItems() > 0))
			return;
		fCompact = compact;
		if (fSplit) {
			if (IsCompact()) {
				fMain->SetExplicitMinSize(BSize(B_SIZE_UNSET, B_SIZE_UNSET));
				fMain->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED,
					B_SIZE_UNLIMITED));
				if (!fDetail->IsHidden(fDetail)) {
					fDetail->Hide();
					fDivider->Hide();
				}
			} else {
				float column = floorf(std::max(width * 0.34f,
					TargetSize() * 6.5f));
				fMain->SetExplicitMinSize(BSize(column, B_SIZE_UNSET));
				fMain->SetExplicitMaxSize(BSize(column, B_SIZE_UNLIMITED));
				if (fDetail->IsHidden(fDetail)) {
					fDetail->Show();
					fDivider->Show();
				}
			}
		}
		PopToRoot();
		if (fLayoutHook)
			fLayoutHook(IsCompact());
	}

	static Page* _Top(NavigationView* stack)
	{
		BLayoutItem* item = stack->CardLayout()->VisibleItem();
		return item != NULL ? dynamic_cast<Page*>(item->View()) : NULL;
	}

	static bool _Holds(NavigationView* stack, Page* page)
	{
		BCardLayout* layout = stack->CardLayout();
		for (int32 i = 0; i < layout->CountItems(); i++) {
			if (layout->ItemAt(i)->View() == page)
				return true;
		}
		return false;
	}

	// Removes and deletes the pages of `stack` above the first `keep`.
	static void _Clear(NavigationView* stack, int32 keep)
	{
		BCardLayout* layout = stack->CardLayout();
		while (layout->CountItems() > keep) {
			int32 index = layout->CountItems() - 1;
			BView* page = layout->ItemAt(index)->View();
			if (keep > 0)
				layout->SetVisibleItem(keep - 1);
			layout->RemoveView(page);
			delete page;
		}
	}

	bool fSplit;
	bool fCompact;
	NavigationView* fMain;
	NavigationView* fDetail;
	BView* fDivider;
	Page* fRoot;
	std::function<Page*()> fDefault;
	std::function<void(bool)> fLayoutHook;
};


// Switches a panel's window between its desktop view and its touch view:
// in the touch layout the window loses its fixed size and size limits, so
// the shell can make it fill the screen; back on the desktop it gets them
// again (the shell puts its frame back).
class Presentation {
public:
	Presentation()
		:
		fMobile(false),
		fFlags(0),
		fMinWidth(0), fMaxWidth(0), fMinHeight(0), fMaxHeight(0)
	{
	}

	bool IsMobile() const { return fMobile; }

	// The window's frame on the desktop: save this, not Frame(), while
	// the window is in the touch layout.
	BRect DesktopFrame(BWindow* window) const
		{ return fMobile ? fDesktopFrame : window->Frame(); }

	// Call with the window locked (as the PrepareWindow callback and
	// B_MOBILE_VIEW_CHANGED are). Returns false when nothing changed.
	bool Set(BWindow* window, BView* desktop, BView* mobile, bool on)
	{
		if (on == fMobile)
			return false;
		fMobile = on;
		if (on) {
			fDesktopFrame = window->Frame();
			fFlags = window->Flags();
			window->GetSizeLimits(&fMinWidth, &fMaxWidth, &fMinHeight,
				&fMaxHeight);
			window->SetFlags(fFlags & ~(B_NOT_RESIZABLE | B_NOT_H_RESIZABLE
				| B_NOT_V_RESIZABLE | B_NOT_ZOOMABLE
				| B_AUTO_UPDATE_SIZE_LIMITS));
			if (!desktop->IsHidden(desktop))
				desktop->Hide();
			if (mobile->IsHidden(mobile))
				mobile->Show();
			window->SetSizeLimits(0, 32768, 0, 32768);
		} else {
			if (!mobile->IsHidden(mobile))
				mobile->Hide();
			if (desktop->IsHidden(desktop))
				desktop->Show();
			window->SetSizeLimits(fMinWidth, fMaxWidth, fMinHeight,
				fMaxHeight);
			window->SetFlags(fFlags);
			if ((fFlags & B_AUTO_UPDATE_SIZE_LIMITS) != 0)
				window->InvalidateLayout(true);
		}
		return true;
	}

private:
	bool fMobile;
	BRect fDesktopFrame;
	uint32 fFlags;
	float fMinWidth, fMaxWidth, fMinHeight, fMaxHeight;
};


}	// namespace BMobilePreferences


#endif	// _MOBILE_PREFERENCES_H
