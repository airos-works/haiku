/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


/*!	The touch layout of Tracker's folder windows under air/OS Mobile
	(MobileShell).

	The menu bar, the navigator, the tabs and the panes give way to a bar
	with Back (to the folder above), the folder's name, Places, Select and
	More. Icons are large and kept in rows; a tap opens what it lands on,
	and a folder opens in the same window. A long press, More, and More in
	the bar of a selection show the window's own context menus as sheets:
	the same items, sending the same messages to the same targets. While
	selecting, a tap selects, and a bar at the bottom moves to the Trash
	(with Undo), duplicates and shows information.

	What touch changes in the folder's view (the icon size, the rows) is not
	saved: the folder looks as it did on the desktop when the shell quits.
*/


#include "ContainerWindow.h"

#include <Catalog.h>
#include <ControlLook.h>
#include <Directory.h>
#include <FindDirectory.h>
#include <fs_info.h>
#include <GroupLayout.h>
#include <GroupView.h>
#include <LayoutBuilder.h>
#include <Locale.h>
#include <MenuItem.h>
#include <MobileKit.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <Screen.h>
#include <StringFormat.h>
#include <Volume.h>
#include <VolumeRoster.h>

#include <algorithm>
#include <math.h>
#include <string.h>

#include "Commands.h"
#include "DetailsPane.h"
#include "FSUtils.h"
#include "Model.h"
#include "Navigator.h"
#include "PoseView.h"
#include "PaneSplitView.h"
#include "SidebarView.h"
#include "SlowMenu.h"
#include "TabBarView.h"
#include "TemplatesMenu.h"
#include "Tracker.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "ContainerWindow"


using namespace BMobileKit;


namespace {

// an item of a context menu: "message" to "target"
const uint32 kTouchMenuAction = 'Tm.a';
// a submenu as a sheet of its own: "title", "items"
const uint32 kTouchSubmenu = 'Tm.s';
const uint32 kTouchMore = 'Tm.m';
const uint32 kTouchSelect = 'Tm.l';
const uint32 kTouchPlaces = 'Tm.p';
// a place: "refs"
const uint32 kTouchGoTo = 'Tm.g';
const uint32 kTouchSelectionMenu = 'Tm.c';

enum {
	kItemDefault = 0,
	kItemDestructive,
	kItemChecked
};


/*!	Notes the choices of \a menu in \a items ("label", "action", "style"),
	in its order; a submenu becomes a choice that shows a sheet of it.
	Menus of folders built while they are open (Move to, Copy to, Create
	link, the folder's own navigation) are left out: Cut and Paste move
	things by touch. Of those, Open with is kept for what its item itself
	sends, the window of applications.
*/
void
collect_menu(BMenu* menu, const BMessenger& window, const BMessenger& poses,
	BMessage& items)
{
	const BMessenger& fallback = window;
	for (int32 i = 0; i < menu->CountItems(); i++) {
		BMenuItem* item = menu->ItemAt(i);
		if (item == NULL || dynamic_cast<BSeparatorItem*>(item) != NULL
			|| !item->IsEnabled() || item->Label() == NULL
			|| item->Label()[0] == '\0') {
			continue;
		}

		BMenu* submenu = item->Submenu();
		if (submenu != NULL && (dynamic_cast<BNavMenu*>(submenu) != NULL
				|| dynamic_cast<BSlowMenu*>(submenu) != NULL)
			&& (item->Message() == NULL
				|| item->Message()->what != kOpenSelectionWith)) {
			continue;
		}
		if (submenu != NULL && dynamic_cast<BNavMenu*>(submenu) == NULL
			&& dynamic_cast<BSlowMenu*>(submenu) == NULL) {
			if (TemplatesMenu* templates
					= dynamic_cast<TemplatesMenu*>(submenu)) {
				// built when it opens
				templates->BuildMenu();
				templates->SetTargetForItems(poses);
			}
			BMessage subItems;
			collect_menu(submenu, window, poses, subItems);
			if (!subItems.HasString("label"))
				continue;

			BMessage open(kTouchSubmenu);
			open.AddString("title", item->Label());
			open.AddMessage("items", &subItems);
			BMessage action(kTouchMenuAction);
			action.AddMessage("message", &open);
			action.AddMessenger("target", window);
			BString label(item->Label());
			if (!label.EndsWith(B_UTF8_ELLIPSIS))
				label << B_UTF8_ELLIPSIS;
			items.AddString("label", label);
			items.AddMessage("action", &action);
			items.AddInt32("style", kItemDefault);
			continue;
		}

		if (item->Message() == NULL)
			continue;

		BMessage action(kTouchMenuAction);
		action.AddMessage("message", item->Message());
		BMessenger target = item->Messenger();
		action.AddMessenger("target", target.IsValid() ? target : fallback);

		int32 style = kItemDefault;
		uint32 what = item->Message()->what;
		if (what == kMoveSelectionToTrash || what == kDeleteSelection
			|| what == kEmptyTrash) {
			style = kItemDestructive;
		} else if (item->IsMarked())
			style = kItemChecked;

		items.AddString("label", item->Label());
		items.AddMessage("action", &action);
		items.AddInt32("style", style);
	}
}


void
add_items(ActionSheet* sheet, const BMessage& items)
{
	const char* label;
	for (int32 i = 0; items.FindString("label", i, &label) == B_OK; i++) {
		BMessage action;
		if (items.FindMessage("action", i, &action) != B_OK)
			continue;
		switch (items.GetInt32("style", i, kItemDefault)) {
			case kItemDestructive:
				sheet->AddAction(label, action, B_ACTION_DESTRUCTIVE);
				break;
			case kItemChecked:
				sheet->AddCheckedAction(label, action, true);
				break;
			default:
				sheet->AddAction(label, action);
				break;
		}
	}
}


BMessage
wrap(uint32 what, const BMessenger& target)
{
	BMessage action(kTouchMenuAction);
	BMessage message(what);
	action.AddMessage("message", &message);
	action.AddMessenger("target", target);
	return action;
}


const char*
display_name(const Model& model)
{
	if (model.IsRoot())
		return B_TRANSLATE("Disks");
	return model.Name();
}


// BControl keeps an empty label as NULL
void
set_label(BControl* control, const char* label)
{
	const char* current = control->Label();
	if (current == NULL || strcmp(current, label) != 0)
		control->SetLabel(label);
}


uint32
touch_icon_size(bool tablet)
{
	// 48 and 64 at 12 points, in whole steps of 8 as the font grows
	float scale = std::max(1.0f, be_plain_font->Size() / 12.0f);
	return (uint32)(roundf((tablet ? 64 : 48) * scale / 8) * 8);
}

} // namespace


bool
BContainerWindow::_CanBeTouch() const
{
	return fUsesLayout && fRootLayout != NULL && PoseView() != NULL
		&& !PoseView()->IsDesktopView() && !PoseView()->IsFilePanel()
		&& !PoseView()->IsOpenWithView() && ShouldAddMenus();
}


void
BContainerWindow::_PrepareTouch()
{
	if (!_CanBeTouch())
		return;

	PrepareWindow(this, [this](bool mobile) {
		_SetTouchMode(mobile);
	});
	WatchIdiom(this);
}


bool
BContainerWindow::_HandleTouchMessage(BMessage* message)
{
	switch (message->what) {
		case B_MOBILE_VIEW_CHANGED:
			if (!_CanBeTouch())
				return false;
			_SetTouchMode(message->GetBool("mobile", false));
			return true;

		case B_MOBILE_IDIOM_CHANGED:
			if (fTouchMode) {
				_UpdateTouchIconSize();
				_UpdateTouchBar();
			}
			return true;
	}

	if (!fTouchMode)
		return false;

	switch (message->what) {
		case kTouchBack:
			_TouchBack();
			return true;

		case kTouchMore:
			_ShowTouchMore();
			return true;

		case kTouchSelect:
			_SetTouchSelecting(!PoseView()->IsTouchSelecting());
			return true;

		case kTouchPlaces:
			_ShowTouchPlaces();
			return true;

		case kTouchGoTo:
		{
			entry_ref ref;
			if (message->FindRef("refs", &ref) != B_OK)
				return true;
			_SetTouchSelecting(false);
			BMessage open(kSwitchDirectory);
			open.AddRef("refs", &ref);
			MessageReceived(&open);
			return true;
		}

		case kTouchSelectionMenu:
		{
			BPose* pose = PoseView()->CountSelected() > 0
				? PoseView()->SelectionList()->ItemAt(0) : NULL;
			if (pose != NULL) {
				ShowContextMenu(B_ORIGIN, pose->TargetModel()->EntryRef());
			}
			return true;
		}

		case kTouchMenuAction:
			_TouchMenuAction(message);
			return true;

		case kSwitchDirectory:
			// a folder opened by touch: Select ends
			if (PoseView()->IsTouchSelecting())
				_SetTouchSelecting(false);
			return false;
	}

	return false;
}


void
BContainerWindow::_SetTouchMode(bool touch)
{
	if (touch == fTouchMode || !_CanBeTouch())
		return;

	fTouchMode = touch;
	BPoseView* poseView = PoseView();

	if (touch) {
		// what the folder looks like on the desktop is saved now, and
		// nothing that touch changes is
		if (StateNeedsSaving())
			SaveState(false);
		fTouchSaveStateWasEnabled = SaveStateIsEnabled();
		SetSaveStateEnabled(false);

		if (fTouchBar == NULL) {
			fTouchBackButton = new MetalButton("back", NULL,
				new BMessage(kTouchBack), B_BACK_BUTTON);
			fTouchTitle = new TitleView("title", Title());
			MetalButton* places = new MetalButton("places", NULL,
				new BMessage(kTouchPlaces), B_PLAIN_BUTTON, B_GLYPH_FOLDER);
			places->SetAccessibleName(B_TRANSLATE("Places"));
			fTouchSelectButton = new MetalButton("select",
				B_TRANSLATE("Select"), new BMessage(kTouchSelect),
				B_PLAIN_BUTTON);
			fTouchMoreButton = new MetalButton("more", NULL,
				new BMessage(kTouchMore), B_PLAIN_BUTTON, B_GLYPH_MORE);
			fTouchMoreButton->SetAccessibleName(B_TRANSLATE("More"));

			MetalBar* bar = new MetalBar("touch bar", B_MOBILE_TOP_BAR);
			BLayoutBuilder::Group<>(bar->GroupLayout())
				.Add(fTouchBackButton)
				.Add(fTouchTitle)
				.Add(places)
				.Add(fTouchSelectButton)
				.Add(fTouchMoreButton);
			fTouchBar = bar;
			fRootLayout->AddView(0, bar);

			BMessenger poses(poseView);
			MetalButton* trash = new MetalButton("trash", NULL,
				new BMessage(wrap(kMoveSelectionToTrash, poses)),
				B_PLAIN_BUTTON, B_GLYPH_TRASH);
			trash->SetAccessibleName(B_TRANSLATE("Move to Trash"));
			MetalButton* duplicate = new MetalButton("duplicate", NULL,
				new BMessage(wrap(kDuplicateSelection, poses)),
				B_PLAIN_BUTTON, B_GLYPH_LAYERS);
			duplicate->SetAccessibleName(B_TRANSLATE("Duplicate"));
			MetalButton* info = new MetalButton("info", NULL,
				new BMessage(wrap(kGetInfo, poses)), B_PLAIN_BUTTON,
				B_GLYPH_INFO);
			info->SetAccessibleName(B_TRANSLATE("Get info"));
			MetalButton* more = new MetalButton("selection more", NULL,
				new BMessage(kTouchSelectionMenu), B_PLAIN_BUTTON,
				B_GLYPH_MORE);
			more->SetAccessibleName(B_TRANSLATE("More"));

			MetalBar* selectBar = new MetalBar("selection bar",
				B_MOBILE_BOTTOM_BAR);
			BLayoutBuilder::Group<>(selectBar->GroupLayout())
				.AddGlue()
				.Add(trash)
				.AddGlue()
				.Add(duplicate)
				.AddGlue()
				.Add(info)
				.AddGlue()
				.Add(more)
				.AddGlue();
			fTouchSelectBar = selectBar;
			fRootLayout->AddView(selectBar);
			selectBar->Hide();
		} else
			fTouchBar->Show();

		// the desktop's bars and panes
		fTouchHiddenViews.MakeEmpty();
		BView* desktopViews[] = { fMenuContainer, fNavigator, fTabBar,
			fSidebar, fDetailsPane, fCountContainer };
		for (size_t i = 0; i < B_COUNT_OF(desktopViews); i++) {
			BView* view = desktopViews[i];
			if (view != NULL && !view->IsHidden(view)) {
				view->Hide();
				fTouchHiddenViews.AddItem(view);
			}
		}

		if (fSplitView != NULL)
			fSplitView->SetLocked(true);

		poseView->SetSelectionChangedHook(true);
		bool tablet = WindowIdiom(this) == B_IDIOM_TABLET
			|| (WindowIdiom(this) == B_IDIOM_DESKTOP
				&& !IsCompactWidth(BScreen(this).Frame().Width() + 1));
		poseView->SetTouchMode(true, touch_icon_size(tablet));
		_UpdateTouchBar();
		return;
	}

	_DismissTouchSheet();
	poseView->SetTouchMode(false);
	poseView->SetSelectionChangedHook(false);

	if (fTouchBar != NULL)
		fTouchBar->Hide();
	if (fTouchSelectBar != NULL && !fTouchSelectBar->IsHidden(fTouchSelectBar))
		fTouchSelectBar->Hide();
	for (int32 i = 0; i < fTouchHiddenViews.CountItems(); i++)
		((BView*)fTouchHiddenViews.ItemAt(i))->Show();
	fTouchHiddenViews.MakeEmpty();
	if (fSplitView != NULL)
		fSplitView->SetLocked(false);

	SetSaveStateEnabled(fTouchSaveStateWasEnabled);
	UpdateTitle();
}


void
BContainerWindow::_UpdateTouchIconSize()
{
	if (fTouchMode) {
		PoseView()->SetTouchMode(true,
			touch_icon_size(WindowIdiom(this) == B_IDIOM_TABLET));
	}
}


void
BContainerWindow::_UpdateTouchBar()
{
	if (!fTouchMode || fTouchBar == NULL || TargetModel() == NULL)
		return;

	BPoseView* poseView = PoseView();
	bool selecting = poseView->IsTouchSelecting();
	int32 selected = poseView->CountSelected();

	BString title;
	if (selecting && selected == 0)
		title = B_TRANSLATE("Select items");
	else if (selecting) {
		static BStringFormat format(B_TRANSLATE("{0, plural, "
			"one{# selected} other{# selected}}"));
		format.Format(title, selected);
	} else
		title = display_name(*TargetModel());
	fTouchTitle->SetTitle(title.String());

	// Back: to the folder above, named as iOS names the page Back returns
	// to; none while selecting, at the top and for a query
	BEntry entry(TargetModel()->EntryRef());
	BEntry parent;
	bool back = !selecting && !TargetModel()->IsQuery()
		&& !TargetModel()->IsRoot() && entry.InitCheck() == B_OK
		&& FSGetParentVirtualDirectoryAware(entry, parent) == B_OK;
	if (back) {
		entry_ref parentRef;
		parent.GetRef(&parentRef);
		Model parentModel(&parentRef);
		BString label(parentModel.InitCheck() == B_OK
			? display_name(parentModel) : parentRef.name);
		BFont font(be_bold_font);
		font.SetSize(be_plain_font->Size());
		font.TruncateString(&label, B_TRUNCATE_END,
			std::max(TargetSize() * 1.5f, Bounds().Width() / 4));
		set_label(fTouchBackButton, label.String());
		if (fTouchBackButton->IsHidden(fTouchBackButton))
			fTouchBackButton->Show();
	} else if (!fTouchBackButton->IsHidden(fTouchBackButton))
		fTouchBackButton->Hide();

	const char* selectLabel = selecting ? B_TRANSLATE("Done")
		: B_TRANSLATE("Select");
	set_label(fTouchSelectButton, selectLabel);
	fTouchSelectButton->SetProminent(selecting);

	if (selecting && fTouchSelectBar->IsHidden(fTouchSelectBar))
		fTouchSelectBar->Show();
	else if (!selecting && !fTouchSelectBar->IsHidden(fTouchSelectBar))
		fTouchSelectBar->Hide();
	for (int32 i = 0; i < fTouchSelectBar->CountChildren(); i++) {
		if (BControl* control
				= dynamic_cast<BControl*>(fTouchSelectBar->ChildAt(i))) {
			control->SetEnabled(selected > 0);
		}
	}
}


void
BContainerWindow::_SetTouchSelecting(bool selecting)
{
	if (PoseView()->IsTouchSelecting() == selecting)
		return;
	_DismissTouchSheet();
	PoseView()->SetTouchSelecting(selecting);
	_UpdateTouchBar();
}


/*!	\a menu, set up as for the desktop, as a sheet. */
void
BContainerWindow::_ShowTouchMenu(BMenu* menu, const char* title)
{
	BMessage items;
	collect_menu(menu, BMessenger(this), BMessenger(PoseView()), items);
	if (!items.HasString("label"))
		return;

	ActionSheet* sheet = new ActionSheet(this, title != NULL ? title : "");
	add_items(sheet, items);
	_OpenSheet(sheet, NULL);
}


void
BContainerWindow::_ShowTouchSubmenu(const BMessage* message)
{
	BMessage items;
	if (message->FindMessage("items", &items) != B_OK)
		return;
	ActionSheet* sheet = new ActionSheet(this,
		message->GetString("title", ""));
	add_items(sheet, items);
	_OpenSheet(sheet, NULL);
}


/*!	The window's context menu as a sheet, with the frequent choices in the
	row above it.
*/
void
BContainerWindow::_ShowTouchMore()
{
	if (fWindowContextMenu == NULL)
		return;

	MenusEnded();
	SetupNavigationMenu(fWindowContextMenu, TargetModel()->EntryRef());
	UpdateMenu(fWindowContextMenu, kWindowPopUpContext);

	BMessage items;
	collect_menu(fWindowContextMenu, BMessenger(this),
		BMessenger(PoseView()), items);

	ActionSheet* sheet = new ActionSheet(this, "");
	if (ShouldHaveNewFolderItem() && !TargetModel()->IsRoot()
		&& !TargetModel()->IsTrash() && !TargetModel()->InTrash()) {
		sheet->AddActivity(B_TRANSLATE("New folder"), B_GLYPH_ADD,
			wrap(kNewFolder, BMessenger(PoseView())));
	}
	sheet->AddActivity(B_TRANSLATE("Select"), B_GLYPH_CHECK,
		BMessage(kTouchSelect));
	BMessage settings(kTouchMenuAction);
	BMessage show(kShowSettingsWindow);
	settings.AddMessage("message", &show);
	settings.AddMessenger("target", BMessenger(be_app));
	sheet->AddActivity(B_TRANSLATE("Settings"), B_GLYPH_SETTINGS, settings);
	add_items(sheet, items);
	_OpenSheet(sheet, fTouchMoreButton);
}


void
BContainerWindow::_ShowTouchPlaces()
{
	ActionSheet* sheet = new ActionSheet(this, B_TRANSLATE("Places"));
	const entry_ref* current = TargetModel()->EntryRef();

	auto addPlace = [&](const char* label, const entry_ref& ref) {
		BMessage goTo(kTouchGoTo);
		goTo.AddRef("refs", &ref);
		sheet->AddCheckedAction(label, goTo, ref == *current);
	};

	BPath path;
	entry_ref ref;
	if (find_directory(B_USER_DIRECTORY, &path) == B_OK
		&& get_ref_for_path(path.Path(), &ref) == B_OK) {
		addPlace(B_TRANSLATE("Home"), ref);
	}
	if (find_directory(B_DESKTOP_DIRECTORY, &path) == B_OK
		&& get_ref_for_path(path.Path(), &ref) == B_OK) {
		addPlace(B_TRANSLATE("Desktop"), ref);
	}

	// the disks, each by its name: the ones the Desktop and the sidebar show
	BVolumeRoster roster;
	BVolume volume;
	while (roster.GetNextVolume(&volume) == B_OK) {
		BDirectory root;
		BEntry rootEntry;
		char name[B_FILE_NAME_LENGTH];
		fs_info info;
		if (!volume.IsPersistent() || volume.Capacity() == 0
			|| fs_stat_dev(volume.Device(), &info) != 0
			|| strcmp(info.fsh_name, "packagefs") == 0
			|| volume.GetRootDirectory(&root) != B_OK
			|| root.GetEntry(&rootEntry) != B_OK
			|| rootEntry.GetRef(&ref) != B_OK
			|| volume.GetName(name) != B_OK) {
			continue;
		}
		addPlace(name, ref);
	}

	if (get_ref_for_path("/", &ref) == B_OK)
		addPlace(B_TRANSLATE("Disks"), ref);

	BVolume boot;
	BDirectory trash;
	BEntry trashEntry;
	if (roster.GetBootVolume(&boot) == B_OK
		&& FSGetTrashDir(&trash, boot.Device()) == B_OK
		&& trash.GetEntry(&trashEntry) == B_OK
		&& trashEntry.GetRef(&ref) == B_OK) {
		addPlace(B_TRANSLATE("Trash"), ref);
	}

	_OpenSheet(sheet, FindView("places"));
}


void
BContainerWindow::_TouchMenuAction(const BMessage* message)
{
	BMessage inner;
	if (message->FindMessage("message", &inner) != B_OK)
		return;
	BMessenger target;
	if (message->FindMessenger("target", &target) != B_OK
		|| !target.IsValid()) {
		target = BMessenger(this);
	}

	BPoseView* poseView = PoseView();
	switch (inner.what) {
		case kTouchSubmenu:
			_ShowTouchSubmenu(&inner);
			return;

		case kOpenSelection:
		{
			// one folder opens in this window, as by a tap
			if (poseView->CountSelected() != 1)
				break;
			Model* model = poseView->SelectionList()->ItemAt(0)->TargetModel();
			Model* resolved = model->ResolveIfLink();
			if (resolved == NULL || !resolved->IsDirectory()
				|| resolved->IsQuery() || resolved->IsVirtualDirectory()) {
				break;
			}
			BMessage open(kSwitchDirectory);
			open.AddRef("refs", resolved->EntryRef());
			PostMessage(&open);
			return;
		}

		case kMoveSelectionToTrash:
		{
			// reversible: a note with Undo instead of a question
			int32 count = poseView->CountSelected();
			if (count == 0)
				return;
			target.SendMessage(&inner);
			BString text;
			static BStringFormat format(B_TRANSLATE("{0, plural, "
				"one{Moved to Trash} other{# items moved to Trash}}"));
			format.Format(text, count);
			ShowToast(this, text.String(), BMessenger(this),
				BMessage(B_UNDO));
			return;
		}
	}

	target.SendMessage(&inner);
}


void
BContainerWindow::_TouchBack()
{
	if (PoseView()->IsTouchSelecting()) {
		_SetTouchSelecting(false);
		return;
	}
	if (fTouchBackButton != NULL && !fTouchBackButton->IsHidden(fTouchBackButton))
		OpenParent();
}


bool
BContainerWindow::_OpenSheet(BWindow* sheet, BView* anchor)
{
	_DismissTouchSheet();
	ActionSheet* actionSheet = dynamic_cast<ActionSheet*>(sheet);
	if (actionSheet == NULL)
		return false;
	fTouchSheet = BMessenger(actionSheet);
	if (anchor != NULL)
		actionSheet->OpenFrom(anchor);
	else
		actionSheet->Open();
	return true;
}


void
BContainerWindow::_DismissTouchSheet()
{
	if (fTouchSheet.IsValid())
		fTouchSheet.SendMessage(B_QUIT_REQUESTED);
	fTouchSheet = BMessenger();
}
