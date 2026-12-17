/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


/*!	The touch layout of a Terminal window under air/OS Mobile (MobileShell).

	The menu bar and the strip of tabs give way to a bar with the window's
	title and its actions: the tabs, the keyboard, a new tab and a sheet of
	the menus' commands. A tablet also shows the tabs in a row of
	touch-sized tabs under the bar. The terminals, their tabs and panes stay
	the desktop window's own, and each button sends the command its menu
	item sends, so leaving the touch layout gives the same window back.

	The shell's keyboard learns from each terminal that it wants the keys of
	a shell (Escape, Tab, Control, Alt, arrows) and no corrections.
*/


#include "TermWindow.h"

#include <Application.h>
#include <Bitmap.h>
#include <Catalog.h>
#include <ControlLook.h>
#include <GroupView.h>
#include <LayoutBuilder.h>
#include <MenuBar.h>
#include <MobileKit.h>
#include <NodeInfo.h>
#include <Roster.h>
#include <TabView.h>

#include <algorithm>

#include "PaneView.h"
#include "TermConst.h"
#include "TermView.h"
#include "TermWindowCommands.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Terminal TermWindow"


using namespace BMobileKit;


static const uint32 kMobileShowTabs = 'mTbs';
static const uint32 kMobileShowActions = 'mAct';
static const uint32 kMobileToggleKeyboard = 'mKbd';
static const uint32 kMobileSelectTab = 'mSlt';
static const uint32 kMobileCloseTab = 'mClt';


/*!	Terminal's icon, for its tabs in a row (without one, a tab shows a
	web page's globe).
*/
static const BBitmap*
terminal_icon()
{
	static BBitmap* sIcon = []() -> BBitmap* {
		app_info info;
		BBitmap* icon = new BBitmap(BRect(0, 0, 31, 31), B_RGBA32);
		if (be_app->GetAppInfo(&info) != B_OK
			|| BNodeInfo::GetTrackerIcon(&info.ref, icon, (icon_size)32)
				!= B_OK) {
			delete icon;
			return NULL;
		}
		return icon;
	}();
	return sIcon;
}


void
TermWindow::_PrepareMobile()
{
	PrepareWindow(this, [this](bool mobile) {
		_SetMobileView(mobile);
	});
	WatchIdiom(this);
}


/*!	The messages of the touch layout and of the shell. True when \a message
	was one of them.
*/
bool
TermWindow::_HandleMobileMessage(BMessage* message)
{
	switch (message->what) {
		case B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case B_MOBILE_IDIOM_CHANGED:
			_UpdateMobileTabs();
			return true;

		case B_MOBILE_KEYBOARD_CHANGED:
			fKeyboardShown = message->GetBool("visible", false);
			if (fMobileKeyboardButton != NULL)
				fMobileKeyboardButton->SetHighlighted(fKeyboardShown);
			return true;

		case FULLSCREEN:
			// the shell decides the window's size meanwhile
			return fMobile;

		case kMobileShowTabs:
			_ShowMobileTabs();
			return true;

		case kMobileShowActions:
			_ShowMobileActions();
			return true;

		case kMobileToggleKeyboard:
			_FocusActiveTermView();
			ShowKeyboard(!fKeyboardShown);
			return true;

		case kMobileSelectTab:
		{
			// from the sheet ("index") or the row of tabs ("id")
			int32 index = message->GetInt32("index",
				(int32)message->GetInt64("id", -1));
			if (index >= 0 && index < fTabView->CountTabs())
				fTabView->Select(index);
			_FocusActiveTermView();
			return true;
		}

		case kMobileCloseTab:
		{
			int32 index = message->GetInt32("index",
				(int32)message->GetInt64("id", -1));
			if (index >= 0 && index < fTabView->CountTabs())
				_RemoveTab(index);
			return true;
		}
	}

	return false;
}


void
TermWindow::_SetMobileView(bool mobile)
{
	if (mobile == fMobile)
		return;

	std::vector<TermView*> views;
	_AllTermViews(views);
	for (size_t i = 0; i < views.size(); i++)
		views[i]->DisableResizeView();

	if (mobile) {
		if (fFullScreen) {
			// back to the window full screen was made of, which the shell
			// notes as the desktop frame
			BMessage fullScreen(FULLSCREEN);
			MessageReceived(&fullScreen);
		}

		fMobile = true;
		fDesktopFrame = Frame();
		GetSizeLimits(&fDesktopMinSize.width, &fDesktopMaxSize.width,
			&fDesktopMinSize.height, &fDesktopMaxSize.height);

		if (fMobileChrome == NULL) {
			fMobileTabsButton = new MetalButton("tabs", NULL,
				new BMessage(kMobileShowTabs), B_PLAIN_BUTTON, B_GLYPH_PAGES);
			fMobileTabsButton->SetAccessibleName(B_TRANSLATE("Tabs"));
			fMobileTitle = new TitleView("title", BWindow::Title());
			fMobileKeyboardButton = new MetalButton("keyboard", NULL,
				new BMessage(kMobileToggleKeyboard), B_PLAIN_BUTTON,
				B_GLYPH_KEYBOARD);
			fMobileKeyboardButton->SetAccessibleName(B_TRANSLATE("Keyboard"));
			MetalButton* newTab = new MetalButton("new tab", NULL,
				new BMessage(kNewTab), B_PLAIN_BUTTON, B_GLYPH_ADD);
			newTab->SetAccessibleName(B_TRANSLATE("New tab"));
			MetalButton* more = new MetalButton("more", NULL,
				new BMessage(kMobileShowActions), B_PLAIN_BUTTON,
				B_GLYPH_MORE);
			more->SetAccessibleName(B_TRANSLATE("More"));

			MetalBar* bar = new MetalBar("touch bar", B_MOBILE_TOP_BAR);
			BLayoutBuilder::Group<>(bar->GroupLayout())
				.Add(fMobileTabsButton)
				.Add(fMobileTitle)
				.Add(fMobileKeyboardButton)
				.Add(newTab)
				.Add(more);

			BMessage* select = new BMessage(kMobileSelectTab);
			BMessage* close = new BMessage(kMobileCloseTab);
			fMobileTabBar = new TabBar("touch tabs", select, close);

			BGroupView* chrome = new BGroupView("touch chrome", B_VERTICAL, 0);
			chrome->SetResizingMode(B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP);
			chrome->GroupLayout()->AddView(bar);
			chrome->GroupLayout()->AddView(fMobileTabBar);
			AddChild(chrome);
			fMobileChrome = chrome;
			fMobileTabBar->SetTarget(BMessenger(this));
		} else
			fMobileChrome->Show();

		fMenuBar->Hide();
		fTabView->SetTabsHidden(true);
		// no resize knob: the scroll bars reach the corner
		for (int32 i = 0; i < fTabView->CountTabs(); i++) {
			if (PaneView* pane = dynamic_cast<PaneView*>(
					fTabView->ViewForTab(i))) {
				pane->SetCornerInset(0);
			}
		}

		_UpdateMobileSizeLimits();
		_UpdateMobileTitle();
		_UpdateMobileTabs();
		_LayoutMobile();
		for (size_t i = 0; i < views.size(); i++)
			_SetKeyboardTraits(views[i]);
		_FocusActiveTermView();
	} else {
		fMobile = false;
		_DismissMobileSheet();
		if (fMobileChrome != NULL)
			fMobileChrome->Hide();
		fMenuBar->Show();
		fTabView->SetTabsHidden(false);
		for (int32 i = 0; i < fTabView->CountTabs(); i++) {
			if (PaneView* pane = dynamic_cast<PaneView*>(
					fTabView->ViewForTab(i))) {
				pane->SetCornerInset(
					be_control_look->GetScrollBarWidth(B_VERTICAL) - 1);
			}
		}

		// under the menu bar again; the shell puts the frame back
		float top = fMenuBar->Frame().bottom + 1;
		fTabView->MoveTo(0, top);
		fTabView->ResizeTo(Bounds().Width(), Bounds().Height() - top);
		SetSizeLimits(fDesktopMinSize.width, fDesktopMaxSize.width,
			fDesktopMinSize.height, fDesktopMaxSize.height);
		if (fDesktopFrame.IsValid()) {
			ResizeTo(fDesktopFrame.Width(), fDesktopFrame.Height());
			MoveTo(fDesktopFrame.LeftTop());
		}
		_FocusActiveTermView();
	}
}


/*!	The bar along the top, the terminals below it. */
void
TermWindow::_LayoutMobile()
{
	if (!fMobile || fMobileChrome == NULL)
		return;

	BRect bounds = Bounds();
	fMobileChrome->InvalidateLayout();
	float height = ceilf(fMobileChrome->PreferredSize().height);
	fMobileChrome->MoveTo(0, 0);
	fMobileChrome->ResizeTo(bounds.Width(), height);
	fTabView->MoveTo(0, height + 1);
	fTabView->ResizeTo(bounds.Width(), std::max(0.0f,
		bounds.Height() - height - 1));
}


/*!	The count on the Tabs button, and the row of tabs, shown on a tablet
	when there is more than one.
*/
void
TermWindow::_UpdateMobileTabs()
{
	if (!fMobile || fMobileChrome == NULL)
		return;

	int32 count = fTabView->CountTabs();
	BString countText;
	countText << count;
	fMobileTabsButton->SetGlyphText(countText.String());

	bool showRow = count > 1 && WindowIdiom(this) == B_IDIOM_TABLET;
	if (showRow) {
		fMobileTabBar->RemoveTabs();
		for (int32 i = 0; i < count; i++) {
			BTab* tab = fTabView->TabAt(i);
			fMobileTabBar->AddTab(i, tab != NULL ? tab->Label() : "",
				terminal_icon());
		}
		fMobileTabBar->SetSelected(fTabView->Selection());
	}
	if (showRow != !fMobileTabBar->IsHidden(fMobileChrome)) {
		if (showRow)
			fMobileTabBar->Show();
		else
			fMobileTabBar->Hide();
		_LayoutMobile();
	}
}


void
TermWindow::_UpdateMobileTitle()
{
	if (fMobileTitle != NULL)
		fMobileTitle->SetTitle(BWindow::Title());
}


/*!	The shell fits the window to its work area, which shrinks while its
	keyboard is up: no limits of rows and columns meanwhile, only room
	for the bar and a few lines.
*/
void
TermWindow::_UpdateMobileSizeLimits()
{
	float width, height;
	_ActiveTermView()->GetFontSize(&width, &height);
	float target = TargetSize();
	SetSizeLimits(3 * target, 32767, target + 3 * height, 32767);
}


void
TermWindow::_ShowMobileTabs()
{
	_DismissMobileSheet();

	ActionSheet* sheet = new ActionSheet(this, B_TRANSLATE("Tabs"));
	int32 selection = fTabView->Selection();
	for (int32 i = 0; i < fTabView->CountTabs(); i++) {
		BTab* tab = fTabView->TabAt(i);
		BMessage select(kMobileSelectTab);
		select.AddInt32("index", i);
		sheet->AddCheckedAction(tab != NULL ? tab->Label() : "", select,
			i == selection);
	}
	sheet->AddAction(B_TRANSLATE("New tab"), BMessage(kNewTab));
	if (fTabView->CountTabs() > 1) {
		BMessage close(kMobileCloseTab);
		close.AddInt32("index", selection);
		sheet->AddAction(B_TRANSLATE("Close tab"), close,
			B_ACTION_DESTRUCTIVE);
	}
	fMobileSheet = BMessenger(sheet);
	sheet->OpenFrom(fMobileTabsButton);
}


/*!	The commands of the menus that make sense on a touch screen: the most
	used as buttons at the top of the sheet, the others in its column.
*/
void
TermWindow::_ShowMobileActions()
{
	_DismissMobileSheet();

	TermView* view = _ActiveTermView();
	PaneView* panes = dynamic_cast<PaneView*>(
		fTabView->ViewForTab(fTabView->Selection()));
	int32 paneCount = panes != NULL ? panes->CountPanes() : 1;
	BFont font;
	view->GetTermFont(&font);

	ActionSheet* sheet = new ActionSheet(this, "");
	sheet->AddActivity(B_TRANSLATE("Find"), B_GLYPH_SEARCH,
		BMessage(MENU_FIND_STRING));
	if (font.Size() < 36) {
		sheet->AddActivity(B_TRANSLATE("Larger text"), B_GLYPH_ZOOM_IN,
			BMessage(kIncreaseFontSize));
	}
	if (font.Size() > 8) {
		sheet->AddActivity(B_TRANSLATE("Smaller text"), B_GLYPH_ZOOM_OUT,
			BMessage(kDecreaseFontSize));
	}
	sheet->AddActivity(B_TRANSLATE("Settings"), B_GLYPH_SETTINGS,
		BMessage(MENU_PREF_OPEN));

	if (view->HasSelection())
		sheet->AddAction(B_TRANSLATE("Copy"), BMessage(B_COPY));
	sheet->AddAction(B_TRANSLATE("Paste"), BMessage(B_PASTE));
	sheet->AddAction(B_TRANSLATE("Select all"), BMessage(B_SELECT_ALL));
	sheet->AddAction(B_TRANSLATE("Clear all"), BMessage(MENU_CLEAR_ALL));
	if (WindowIdiom(this) == B_IDIOM_TABLET) {
		// panes need the room of a tablet
		sheet->AddAction(B_TRANSLATE("Split vertically"),
			BMessage(kSplitSideBySide));
		sheet->AddAction(B_TRANSLATE("Split horizontally"),
			BMessage(kSplitTopAndBottom));
	}
	if (paneCount > 1) {
		sheet->AddAction(B_TRANSLATE("Select next pane"), BMessage(kNextPane));
		sheet->AddAction(B_TRANSLATE("Close active pane"),
			BMessage(kClosePane), B_ACTION_DESTRUCTIVE);
	}
	sheet->AddAction(B_TRANSLATE("Colors" B_UTF8_ELLIPSIS),
		BMessage(MENU_THEME_OPEN));
	fMobileSheet = BMessenger(sheet);
	sheet->Open();
}


void
TermWindow::_DismissMobileSheet()
{
	if (fMobileSheet.IsValid())
		fMobileSheet.SendMessage(B_QUIT_REQUESTED);
	fMobileSheet = BMessenger();
}


/*!	What the shell's keyboard should be for \a view: a shell's keys, typed
	as they are.
*/
void
TermWindow::_SetKeyboardTraits(TermView* view)
{
	if (view == NULL || view->Window() == NULL)
		return;

	KeyboardTraits traits;
	traits.type = B_KEYBOARD_TERMINAL;
	traits.capitalize = B_CAPITALIZE_NONE;
	traits.autocorrect = false;
	SetKeyboardTraits(view, traits);
}


void
TermWindow::_FocusActiveTermView()
{
	TermView* view = _ActiveTermView();
	if (view != NULL && !view->IsFocus())
		view->MakeFocus(true);
}
