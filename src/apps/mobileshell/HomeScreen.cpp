/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */


#include "HomeScreen.h"

#include "AppList.h"
#include "Glyphs.h"
#include "SystemStatus.h"
#include "Theme.h"

#include <Application.h>
#include <Button.h>
#include <LayoutBuilder.h>
#include <TextControl.h>
#include <Alert.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <Bitmap.h>
#include <FindDirectory.h>
#include <GradientLinear.h>
#include <GradientRadial.h>
#include <MessageRunner.h>
#include <Node.h>
#include <NodeMonitor.h>
#include <MobileLauncherSettings.h>
#include <Path.h>
#include <Region.h>
#include <Shape.h>
#include <Screen.h>
#include <TranslationUtils.h>

#include <be_apps/Tracker/Background.h>

#include <WindowPrivate.h>

#include <fs_attr.h>

#include <algorithm>
#include <math.h>
#include <time.h>


using Theme::S;
using Theme::F;


// Fingers wobble more than a mouse when they tap.
#define kTapSlop S(20)
#define kDrawerSwipe S(70)
// Slower than this when the finger lifts, the drawer stops with it; a flick
// then loses speed like this every second.
#define kFlingMinVelocity S(300)
static const float kFlingFriction = 0.06f;
static const bigtime_t kFlingInterval = 16000;

// The folder that holds the preferences panels.
static const char* kFolderName = "Preferences";

enum HomeAction {
	kAddHome, kAddDock, kNewFolder, kRenameFolder, kMoveInto, kRemove, kEarlier, kLater
};
// The folder's panel: at most this many columns of tiles, its padding, the
// strip with its name and the close button, and how far it keeps from the
// edges of the screen.
static const int32 kFolderMaxColumns = 6;
#define kFolderPadding S(20)
#define kFolderTitleHeight S(96)
#define kFolderMargin S(28)


static rgb_color
with_alpha(rgb_color color, uint8 alpha)
{
	color.alpha = alpha;
	return color;
}


class FolderNameWindow : public BWindow {
public:
	FolderNameWindow(BView* home, const BString& name)
		:
		BWindow(BRect(0, 0, 340, 120), "Rename folder", B_TITLED_WINDOW,
			B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS
				| B_ASYNCHRONOUS_CONTROLS | B_CLOSE_ON_ESCAPE),
		fHome(home),
		fOldName(name)
	{
		fName = new BTextControl("name", "Folder name", name.String(), NULL);
		fName->TextView()->SetMaxBytes(80);
		BButton* save = new BButton("save", "Rename", new BMessage('fSav'));
		BLayoutBuilder::Group<>(this, B_VERTICAL)
			.SetInsets(B_USE_WINDOW_INSETS)
			.Add(fName)
			.AddGroup(B_HORIZONTAL)
				.AddGlue()
				.Add(new BButton("cancel", "Cancel", new BMessage(B_QUIT_REQUESTED)))
				.Add(save)
			.End();
		SetDefaultButton(save);
		BRect screen = BScreen(this).Frame();
		MoveTo(screen.left + (screen.Width() - Frame().Width()) / 2,
			screen.top + Theme::StatusBarHeight() + S(40));
		fName->MakeFocus(true);
		fName->TextView()->SelectAll();
	}

	void MessageReceived(BMessage* message)
	{
		if (message->what == 'fSav') {
			BMessage rename('fNam');
			rename.AddString("old", fOldName);
			rename.AddString("name", fName->Text());
			fHome.SendMessage(&rename);
			PostMessage(B_QUIT_REQUESTED);
		} else
			BWindow::MessageReceived(message);
	}

private:
	BMessenger fHome;
	BString fOldName;
	BTextControl* fName;
};


HomeView::HomeView(BRect frame, AppList* apps)
	:
	BView(frame, "home", B_FOLLOW_ALL, B_WILL_DRAW | B_FRAME_EVENTS),
	fApps(apps),
	fFolderName(kFolderName),
	fWallpaper(NULL),
	fClockTop(0),
	fCompactClock(false),
	fDrawerOpen(false),
	fScroll(0),
	fFolderOpen(false),
	fFolderScroll(0),
	fDownInFolder(false),
	fScrollAtDown(0),
	fTracking(false),
	fMoved(false),
	fPressedCell(NULL),
	fVelocity(0),
	fLastTime(0),
	fFling(NULL),
	fFlingTime(0)
{
	SetViewColor(B_TRANSPARENT_COLOR);
	fLayout.Load(*apps);
}


HomeView::~HomeView()
{
	delete fLongPress;
	delete fFling;
	delete fWallpaper;
}


void
HomeView::AttachedToWindow()
{
	BPath path;
	node_ref ref;
	if (find_directory(B_DESKTOP_DIRECTORY, &path) == B_OK
		&& BEntry(path.Path()).GetNodeRef(&ref) == B_OK)
		watch_node(&ref, B_WATCH_ATTR, BMessenger(this));
	FrameResized(Bounds().Width(), Bounds().Height());
}


void
HomeView::DetachedFromWindow()
{
	stop_watching(BMessenger(this));
}


void
HomeView::_CancelPress()
{
	fEdge = 0;
	delete fLongPress;
	fLongPress = NULL;
	fEditing = false;
	fPressedCell = NULL;
	fTracking = false;
	_StopFling();
}


void
HomeView::FrameResized(float width, float height)
{
	_CancelPress();

	fApps->UpdateIconSize(BScreen(Window()).DeviceScale());
	_MakeWallpaper();
	_Layout();
	Invalidate();
}


void
HomeView::KeyDown(const char* bytes, int32 count)
{
	if (count == 1) {
		if (bytes[0] == B_ESCAPE) {
			if (fEditing) {
				_CancelPress();
				Invalidate();
			} else if (fFolderOpen)
				_SetFolder(false);
			else if (fDrawerOpen)
				_SetDrawer(false);
			else
				be_app->PostMessage(kMsgDismissTasks);
			return;
		}
		BMessage key(kMsgCardKey);
		key.SetInt32("key", bytes[0]);
		key.SetInt32("modifiers", modifiers());
		be_app->PostMessage(&key);
		return;
	}
	BView::KeyDown(bytes, count);
}


void
HomeView::MouseDown(BPoint where)
{
	// A touch stops a flick, and only that.
	bool flinging = fFling != NULL;
	_StopFling();

	fTracking = true;
	fMoved = flinging;
	fDownPoint = where;
	fDownInFolder = fFolderOpen && fFolderFrame.Contains(where);
	fScrollAtDown = _ScrollValue();
	fVelocity = 0;
	fLastPoint = where;
	fLastTime = system_time();
	fPressedCell = flinging ? NULL : _CellAt(where);
	fEditing = false;
	fEdge = 0;
	delete fLongPress;
	fLongPress = NULL;
	if (fPressedCell != NULL) {
		BMessage hold('hHld');
		fDownTime = fLastTime;
		hold.AddInt64("down", fDownTime);
		fLongPress = new BMessageRunner(BMessenger(this), &hold, 450000, 1);
	}
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
	if (fPressedCell != NULL)
		Invalidate();
}


void
HomeView::MouseMoved(BPoint where, uint32 transit, const BMessage* dragMessage)
{
	if (!fTracking)
		return;

	// Smooth the speed over the last few moves.
	bigtime_t now = system_time();
	if (now > fLastTime) {
		float velocity = (where.y - fLastPoint.y) * 1000000 / (now - fLastTime);
		fVelocity = fVelocity * 0.4f + velocity * 0.6f;
	}
	fLastPoint = where;
	fLastTime = now;

	float dy = where.y - fDownPoint.y;
	if (!fMoved && fabsf(dy) < kTapSlop && fabsf(where.x - fDownPoint.x) < kTapSlop)
		return;

	if (fEditing) {
		fMoved = true;
		// Keep a copy of the tile. Closing a folder or turning the page
		// can rebuild all three lists before the finger lifts.
		if (fFolderOpen && (fFolderName == kFolderName
			|| !fFolderFrame.Contains(where)))
			_SetFolder(false);
		if (!fFolderOpen && fDrawerOpen)
			_SetDrawer(false);
		_DragEdge();
		Invalidate();
		return;
	}
	if (!fMoved) {
		fMoved = true;
		fPressedCell = NULL;
	}

	// In the open folder a drag on its panel scrolls the panels; one that
	// started outside does nothing (and a tap there closes the folder).
	if (fFolderOpen) {
		if (!fDownInFolder)
			return;
		float scroll = std::clamp(fScrollAtDown - dy, 0.0f, _MaxScroll());
		if (scroll != fFolderScroll) {
			fFolderScroll = scroll;
			Invalidate();
		}
		return;
	}

	if (!fDrawerOpen) {
		if (dy < -kDrawerSwipe && -dy > fabsf(where.x - fDownPoint.x)) {
			fTracking = false;
			_SetDrawer(true);
		}
		return;
	}

	// In the drawer a drag scrolls; pulling down from the top closes it.
	if (fScrollAtDown <= 0 && dy > kDrawerSwipe) {
		fTracking = false;
		_SetDrawer(false);
		return;
	}
	float scroll = std::clamp(fScrollAtDown - dy, 0.0f, _MaxScroll());
	if (scroll != fScroll) {
		fScroll = scroll;
		Invalidate();
	}
}


void
HomeView::MouseUp(BPoint where)
{
	if (!fTracking)
		return;
	fEdge = 0;
	const Cell* pressed = fPressedCell;
	bool tap = fTracking && !fMoved;
	fTracking = false;
	fPressedCell = NULL;

	delete fLongPress;
	fLongPress = NULL;
	if (fEditing) {
		fEditing = false;
		if (fMoved)
			_Drop(where);
		else
			_EditMenu(fDragged, where);
		Invalidate();
		return;
	}

	float dx = where.x - fDownPoint.x;
	if (!tap && fabsf(dx) > kDrawerSwipe
		&& fabsf(dx) > 1.5f * fabsf(where.y - fDownPoint.y)) {
		if (fGestures && (fFolderOpen || fDrawerOpen)
			&& ((dx > 0 && fDownPoint.x <= S(24))
				|| (dx < 0 && fDownPoint.x >= Bounds().right - S(24)))) {
			if (fFolderOpen)
				_SetFolder(false);
			else
				_SetDrawer(false);
			return;
		}
		if (!fFolderOpen && !fDrawerOpen && fPages > 1) {
			fPage = std::clamp(fPage + (dx < 0 ? 1 : -1), 0, fPages - 1);
			_Layout();
			Invalidate();
			return;
		}
	}

	if (!tap) {
		// A finger that rested before lifting doesn't flick.
		bool scrolling = fFolderOpen ? fDownInFolder : fDrawerOpen;
		if (scrolling && system_time() - fLastTime < 100000
			&& fabsf(fVelocity) > kFlingMinVelocity) {
			fFlingTime = system_time();
			BMessage tick(kMsgAnimate);
			fFling = new BMessageRunner(BMessenger(this), &tick,
				kFlingInterval);
		}
		Invalidate();
		return;
	}

	if (pressed != NULL && pressed == _CellAt(where)) {
		if (pressed->app == NULL) {
			fFolderName = pressed->id;
			_LayoutFolder();
			_SetFolder(true);
			return;
		}
		BMessage launch(kMsgLaunch);
		launch.AddRef("ref", &pressed->app->ref);
		be_app->PostMessage(&launch);
		// Back to the home screen behind the application.
		fFolderOpen = false;
		if (fDrawerOpen)
			_SetDrawer(false);
		else
			Invalidate();
		return;
	}

	if (fFolderOpen) {
		// The close button, or a tap beside the folder, closes it.
		if (!fFolderFrame.Contains(where)
			|| fFolderClose.InsetByCopy(-S(8), -S(8)).Contains(where)) {
			_SetFolder(false);
		} else
			Invalidate();
		return;
	}

	if (!fDrawerOpen && fHandle.Contains(where))
		_SetDrawer(true);
	else
		Invalidate();
}


void
HomeView::MessageReceived(BMessage* message)
{
	if (message->what == 'fNam') {
		BString old = message->GetString("old", "");
		BString name = message->GetString("name", "");
		name.Trim();
		if (!fLayout.folders.count(old) || name == old)
			return;
		if (name.IsEmpty() || name == kFolderName || name.FindFirst('/') >= 0
			|| fLayout.folders.count(name)) {
			(new BAlert("name", "Choose a unique folder name without a slash.",
				"OK"))->Go(NULL);
			return;
		}
		HomeLayout previous = fLayout;
		fLayout.folders[name].swap(fLayout.folders.at(old));
		fLayout.folders.erase(old);
		std::replace(fLayout.grid.begin(), fLayout.grid.end(), old, name);
		if (fFolderName == old)
			fFolderName = name;
		_ApplyLayout(previous);
		return;
	}
	if (message->what == 'hAct') {
		_Organize(*message);
		return;
	}
	if (message->what == 'hHld') {
		if (fTracking && !fMoved && fPressedCell != NULL
			&& message->GetInt64("down", -1) == fDownTime) {
			fDragged = *fPressedCell;
			fEditing = true;
			be_app->PostMessage(kMsgDismissTasks);
			Invalidate();
		}
		return;
	}
	if (message->what == 'hEdg') {
		if (!fEditing || fEdge == 0 || message->GetInt64("down", -1) != fDownTime
			|| message->GetInt32("edge", 0) != fEdge)
			return;
		if (fFolderOpen) {
			fFolderScroll = std::clamp(fFolderScroll + fEdge * Theme::CellHeight(),
				0.0f, _MaxScroll());
		} else {
			fPage += fEdge;
			fPressedCell = NULL;
			_Layout();
		}
		fEdge = 0;
		_DragEdge();
		Invalidate();
		return;
	}
	if (message->what == MobileLauncher::kChanged
		|| (message->what == B_NODE_MONITOR
			&& strcmp(message->GetString("attr", ""), B_BACKGROUND_INFO) == 0)) {
		_MakeWallpaper();
		Invalidate();
		return;
	}
	if (message->what == kMsgAnimate) {
		_Fling();
		return;
	}
	if (message->what == kMsgPulse) {
		// Redraw when the minute changes.
		static int lastMinute = -1;
		time_t now = time(NULL);
		struct tm local;
		localtime_r(&now, &local);
		if (local.tm_min != lastMinute) {
			lastMinute = local.tm_min;
			if (!fDrawerOpen)
				Invalidate();
		}
		return;
	}
	BView::MessageReceived(message);
}


void
HomeView::ShowLauncher()
{
	ShowHome();
	_SetDrawer(true);
}


void
HomeView::ShowHome()
{
	// A modal file panel cannot minimize. On an explicit Home request put
	// the launcher above it, leaving the panel intact for its application.
	if (Window()->Feel() == kDesktopWindowFeel)
		Window()->SetFeel(B_NORMAL_WINDOW_FEEL);
	Window()->Activate();
	MakeFocus();
	_CancelPress();
	fFolderOpen = false;
	fFolderScroll = 0;
	_SetDrawer(false);
}


/*!	The Preferences folder, open over the home screen. */
void
HomeView::ShowSettings()
{
	_CancelPress();
	fFolderName = kFolderName;
	_LayoutFolder();
	fDrawerOpen = false;
	fScroll = 0;
	_SetFolder(true);
}


/*!	The picture the desktop of this workspace shows, as Tracker keeps it
	on the desktop folder, or NULL when it has none (or none that can be
	read).
*/
BBitmap*
HomeView::_DesktopPicture() const
{
	BPath path;
	if (find_directory(B_DESKTOP_DIRECTORY, &path) != B_OK)
		return NULL;
	BNode desktop(path.Path());
	attr_info info;
	if (desktop.GetAttrInfo(B_BACKGROUND_INFO, &info) != B_OK
		|| info.size <= 0 || info.size > 64 * 1024) {
		return NULL;
	}
	char* buffer = new char[info.size];
	BMessage settings;
	bool read = desktop.ReadAttr(B_BACKGROUND_INFO, info.type, 0, buffer,
			info.size) == info.size
		&& settings.Unflatten(buffer) == B_OK;
	delete[] buffer;
	if (!read)
		return NULL;

	// Prefer the picture for this workspace over a shared default.
	uint32 workspace = 1U << current_workspace();
	const char* picture = NULL;
	const char* candidate;
	for (int32 i = 0; settings.FindString(B_BACKGROUND_IMAGE, i, &candidate)
			== B_OK; i++) {
		uint32 workspaces = B_ALL_WORKSPACES;
		settings.FindInt32(B_BACKGROUND_WORKSPACES, i, (int32*)&workspaces);
		if ((workspaces & workspace) != 0) {
			picture = candidate;
			if (workspaces == workspace)
				break;
		}
	}
	if (picture == NULL || picture[0] == '\0')
		return NULL;
	return BTranslationUtils::GetBitmap(picture);
}


void
HomeView::_MakeWallpaper()
{
	delete fWallpaper;
	fWallpaper = NULL;
	BRect bounds = Bounds();

	fWallpaper = new BBitmap(bounds, B_BITMAP_ACCEPTS_VIEWS, B_RGB32);
	BView* view = new BView(bounds, "wallpaper", B_FOLLOW_NONE, 0);
	fWallpaper->AddChild(view);
	fWallpaper->Lock();

	BMessage settings;
	MobileLauncher::Read(MobileLauncher::kPreferences, settings);
	fGestures = settings.GetBool("gestures", false);
	const char* path = settings.GetString("picture", NULL);
	BBitmap* picture = path != NULL ? BTranslationUtils::GetBitmap(path) : NULL;
	if (picture == NULL)
		picture = _DesktopPicture();
	if (picture != NULL) {
		// scaled to fill the screen, the middle kept
		BRect source = picture->Bounds();
		float scale = std::max((bounds.Width() + 1) / (source.Width() + 1),
			(bounds.Height() + 1) / (source.Height() + 1));
		float width = (bounds.Width() + 1) / scale;
		float height = (bounds.Height() + 1) / scale;
		source.left = floorf((source.Width() + 1 - width) / 2);
		source.top = floorf((source.Height() + 1 - height) / 2);
		source.right = source.left + width - 1;
		source.bottom = source.top + height - 1;
		view->DrawBitmap(picture, source, bounds, B_FILTER_BITMAP_BILINEAR);
		delete picture;

		// a little darker towards the bottom, under the labels and the dock
		view->SetDrawingMode(B_OP_ALPHA);
		view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
		BGradientLinear shade(BPoint(0, 0), BPoint(0, bounds.bottom));
		shade.AddColor(make_color(0, 0, 0, 40), 0);
		shade.AddColor(make_color(0, 0, 0, 90), 255);
		view->FillRect(bounds, shade);
	} else {
		view->SetHighColor(BScreen(Window()).DesktopColor());
		view->FillRect(bounds);
	}

	view->Sync();
	fWallpaper->Unlock();
}


float
HomeView::_DrawerTop() const
{
	return Theme::StatusBarHeight() + S(96);
}


void
HomeView::_Layout()
{
	BRect bounds = Bounds();
	int32 columns = Theme::GridColumns(bounds.Width());
	float cellWidth = floorf(bounds.Width() / columns);
	float cellHeight = Theme::CellHeight();
	float bottom = bounds.bottom - Theme::NavBarHeight();

	// The dock: as wide as its applications need on a wide screen, the
	// screen's width on a narrow one.
	std::vector<AppEntry*> dock;
	for (const BString& id : fLayout.dock) {
		if (AppEntry* app = fApps->FindBySignature(id.String()))
			dock.push_back(app);
	}
	size_t dockCells = std::max<size_t>(4, dock.size());
	float dockWidth = std::min(bounds.Width() - 2 * S(24),
		dockCells * S(170));
	float dockLeft = floorf((bounds.Width() - dockWidth) / 2);
	fDock = BRect(dockLeft, bottom - S(148), dockLeft + dockWidth,
		bottom - S(24));
	fHandle = BRect(floorf(bounds.Width() / 2) - S(40), fDock.top - S(64),
		floorf(bounds.Width() / 2) + S(40), fDock.top - S(12));

	// The clock: the time above the date where there's the height for it
	// and two rows of favourites; on a low screen the date stands beside the
	// time.
	fClockTop = Theme::StatusBarHeight() + S(70);
	float gridTop = S(380);
	fCompactClock = fHandle.top - gridTop < 2 * cellHeight;
	if (fCompactClock) {
		fClockTop = Theme::StatusBarHeight() + S(28);
		gridTop = fClockTop + S(112);
	}

	fHideClock = fHandle.top - gridTop < cellHeight;
	if (fHideClock)
		gridTop = Theme::StatusBarHeight() + S(8);

	bool folder = !fApps->Preferences().empty();
	HomeLayout::Items grid;
	for (const BString& id : fLayout.grid) {
		if ((folder && id == kFolderName) || fLayout.folders.count(id) != 0
			|| fApps->FindBySignature(id.String()) != NULL)
			grid.push_back(id);
	}
	int32 rows = std::max(1, (int)((fHandle.top - gridTop) / cellHeight));
	int32 perPage = rows * columns;
	fPages = std::max(1, ((int32)grid.size() + perPage - 1) / perPage);
	fPage = std::clamp(fPage, 0, fPages - 1);
	int32 start = fPage * perPage;
	int32 shown = std::min((int32)grid.size() - start, perPage);
	fNextPage = start + shown < (int32)grid.size() ? grid[start + shown] : BString();
	fHomeCells.clear();
	for (int32 i = 0; i < shown; i++) {
		int32 column = i % columns;
		int32 row = i / columns;
		int32 inRow = std::min(columns, shown - row * columns);
		float left = floorf((bounds.Width() - inRow * cellWidth) / 2);
		BRect frame(0, 0, cellWidth - 1, cellHeight - 1);
		frame.OffsetTo(left + column * cellWidth, gridTop + row * cellHeight);
		const BString& id = grid[start + i];
		fHomeCells.push_back({frame, fApps->FindBySignature(id.String()), true, id});
	}

	float dockCell = fDock.Width() / dockCells;
	float dockOffset = (dockCells - dock.size()) * dockCell / 2;
	for (size_t i = 0; i < dock.size(); i++) {
		BRect frame(fDock.left + dockOffset + i * dockCell, fDock.top,
			fDock.left + dockOffset + (i + 1) * dockCell - 1, fDock.bottom);
		fHomeCells.push_back({frame, dock[i], false, dock[i]->signature});
	}

	// The drawer: the applications by name, with the Preferences folder
	// among them in its place in the alphabet.
	std::vector<AppEntry*> drawer;
	for (AppEntry* app : fApps->Apps()) {
		if (app->preference)
			continue;
		if (folder && app->name.ICompare(kFolderName) > 0) {
			drawer.push_back(NULL);
			folder = false;
		}
		drawer.push_back(app);
	}
	if (folder)
		drawer.push_back(NULL);

	fDrawerCells.clear();
	for (AppEntry* app : drawer) {
		int32 i = fDrawerCells.size();
		int32 column = i % columns;
		int32 row = i / columns;
		BRect frame(0, 0, cellWidth - 1, cellHeight - 1);
		frame.OffsetTo(column * cellWidth, _DrawerTop() + row * cellHeight);
		fDrawerCells.push_back({frame, app, true,
			app != NULL ? app->signature : BString(kFolderName)});
	}

	_LayoutFolder();
}


/*!	The open folder: a panel in the middle of the space between the status
	bar and the navigation panel, as wide as its columns of tiles (fewer on
	a phone, more on a tablet) and as high as its rows need, up to that
	space; the tiles scroll inside it below the title.
*/
void
HomeView::_LayoutFolder()
{
	BRect bounds = Bounds();
	std::vector<AppEntry*> panels = _FolderApps(fFolderName);
	float cellWidth = floorf(bounds.Width() / Theme::GridColumns(
		bounds.Width()));
	float cellHeight = Theme::CellHeight();

	float available = bounds.Width() - 2 * kFolderMargin - 2 * kFolderPadding;
	int32 columns = std::clamp((int32)(available / cellWidth), (int32)3,
		kFolderMaxColumns);
	cellWidth = std::min(cellWidth, floorf(available / columns));
	float width = columns * cellWidth + 2 * kFolderPadding;
	int32 rows = std::max((int32)1,
		(int32)((panels.size() + columns - 1) / columns));

	float areaTop = Theme::StatusBarHeight() + kFolderMargin;
	float areaBottom = bounds.bottom - Theme::NavBarHeight() - kFolderMargin;
	float height = std::min(kFolderTitleHeight + rows * cellHeight
		+ kFolderPadding, areaBottom - areaTop);
	float left = floorf((bounds.Width() - width) / 2);
	float top = floorf(areaTop + (areaBottom - areaTop - height) / 2);
	fFolderFrame = BRect(left, top, left + width - 1, top + height - 1);
	fFolderContent = BRect(left, top + kFolderTitleHeight,
		fFolderFrame.right, fFolderFrame.bottom - S(8));

	float closeSize = S(56);
	fFolderClose = BRect(0, 0, closeSize - 1, closeSize - 1);
	fFolderClose.OffsetTo(fFolderFrame.right - kFolderPadding - closeSize
		+ S(6), top + floorf((kFolderTitleHeight - closeSize) / 2));

	fFolderCells.clear();
	for (size_t i = 0; i < panels.size(); i++) {
		int32 column = i % columns;
		int32 row = i / columns;
		BRect frame(0, 0, cellWidth - 1, cellHeight - 1);
		frame.OffsetTo(left + kFolderPadding + column * cellWidth,
			row * cellHeight);
		fFolderCells.push_back({frame, panels[i], true, panels[i]->signature});
	}
	fFolderScroll = std::min(fFolderScroll, _MaxScroll());
}


void
HomeView::Draw(BRect updateRect)
{
	if (fWallpaper == NULL)
		return;

	BView* view = this;
	BRect bounds = view->Bounds();
	view->SetDrawingMode(B_OP_COPY);
	view->DrawBitmap(fWallpaper, bounds);

	view->SetDrawingMode(B_OP_ALPHA);
	view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);

	if (!fDrawerOpen) {
		if (!fHideClock)
			_RenderClock(view);

		view->SetHighColor(with_alpha(Theme::kPanel, 110));
		view->FillRoundRect(fDock, S(28), S(28));
		draw_glyph(view, kGlyphChevronUp, fHandle.InsetByCopy(S(14), S(6)),
			with_alpha(Theme::kText, 200));

		for (const Cell& cell : fHomeCells)
			_RenderCell(view, cell, 0);
		if (fPages > 1) {
			BString page;
			page << fPage + 1 << " / " << fPages;
			view->SetFont(be_plain_font);
			view->SetFontSize(F(16));
			view->SetHighColor(Theme::kText);
			view->DrawString(page.String(), BPoint(fHandle.right + S(6),
				fHandle.top + fHandle.Height() * 0.65f));
		}
	} else {
		view->SetHighColor(with_alpha(Theme::kPanel, 232));
		view->FillRect(bounds);

		BRect clip = bounds;
		clip.top = _DrawerTop() - S(12);
		clip.bottom -= Theme::NavBarHeight();
		BRegion region(clip);
		view->ConstrainClippingRegion(&region);
		for (const Cell& cell : fDrawerCells) {
			if (cell.frame.bottom - fScroll >= clip.top
				&& cell.frame.top - fScroll <= clip.bottom) {
				_RenderCell(view, cell, -fScroll);
			}
		}
		view->ConstrainClippingRegion(NULL);

		view->SetFont(be_bold_font);
		view->SetFontSize(F(26));
		view->SetHighColor(Theme::kText);
		view->DrawString("Applications",
			BPoint(S(28), Theme::StatusBarHeight() + S(58)));

		// A grabber to pull the drawer closed.
		view->SetHighColor(with_alpha(Theme::kText, 120));
		view->FillRoundRect(BRect(floorf(bounds.Width() / 2) - S(32),
			Theme::StatusBarHeight() + S(12), floorf(bounds.Width() / 2)
				+ S(32), Theme::StatusBarHeight() + S(17)), 3, 3);
	}

	if (fFolderOpen)
		_RenderFolder(view);
	if (fEditing) {
		Drop drop = _Destination(fLastPoint);
		if (fMoved && drop.hint.IsValid()) {
			view->SetHighColor(with_alpha(Theme::kAccent, 120));
			view->FillRoundRect(drop.hint, S(14), S(14));
			view->SetPenSize(S(3));
			view->SetHighColor(Theme::kText);
			view->StrokeRoundRect(drop.hint, S(14), S(14));
			view->SetPenSize(1);
		}
		BRect hint = fDragged.frame;
		hint.OffsetTo(fLastPoint.x - hint.Width() / 2,
			fLastPoint.y - hint.Height() / 2 - S(36));
		view->SetHighColor(with_alpha(Theme::kPanel, 148));
		view->FillRoundRect(hint, Theme::Corner(), Theme::Corner());
		Cell dragged = fDragged;
		dragged.frame = hint;
		_RenderCell(view, dragged, 0, true);
	}

}


void
HomeView::_RenderCell(BView* view, const Cell& cell, float offset, bool ghost)
{
	BRect frame = cell.frame.OffsetByCopy(0, offset);
	float iconSize = std::min(Theme::IconSize(), std::max(1.0f,
		floorf(frame.Width() + 1 - S(8))));
	BRect icon(0, 0, iconSize - 1, iconSize - 1);
	float iconTop = cell.label ? frame.top + S(18)
		: frame.top + floorf((frame.Height() - iconSize) / 2);
	icon.OffsetTo(frame.left + floorf((frame.Width() - iconSize) / 2), iconTop);

	if (fEditing && fMoved && !ghost && cell.id == fDragged.id)
		return;
	if (&cell == fPressedCell) {
		view->SetHighColor(with_alpha(Theme::kText, 50));
		view->FillRoundRect(icon.InsetByCopy(-S(12), -S(12)), Theme::Corner(),
			Theme::Corner());
	}

	if (cell.app == NULL)
		_RenderFolderIcon(view, icon, cell.id);
	else if (cell.app->icon != NULL)
		view->DrawBitmap(cell.app->icon, cell.app->icon->Bounds(), icon,
			B_FILTER_BITMAP_BILINEAR);
	else {
		view->SetHighColor(Theme::kSurfaceRaised);
		view->FillRoundRect(icon, Theme::Corner(), Theme::Corner());
	}

	if (cell.app != NULL)
		Theme::DrawBadge(view, cell.app->badge,
			BPoint(icon.right + S(8), icon.top - S(8)), iconSize);

	if (!cell.label)
		return;

	BFont font(be_plain_font);
	font.SetSize(F(16));
	font.SetFlags(B_FORCE_ANTIALIASING);
	view->SetFont(&font);
	BString label = cell.app != NULL ? cell.app->name : cell.id;
	font.TruncateString(&label, B_TRUNCATE_END, frame.Width() - S(12));
	float width = font.StringWidth(label.String());
	BPoint where(frame.left + floorf((frame.Width() - width) / 2),
		icon.bottom + S(30));
	view->SetHighColor(0, 0, 0, 160);
	view->DrawString(label.String(), where + BPoint(1, 1));
	view->SetHighColor(Theme::kText);
	view->DrawString(label.String(), where);
}


void
HomeView::_RenderClock(BView* view)
{
	BString time = clock_text();
	BString date = date_text();

	BFont font(be_plain_font);
	font.SetSize(F(92));
	font.SetFace(B_LIGHT_FACE);
	// Subpixel antialiasing fringes in colour over the wallpaper.
	font.SetFlags(B_FORCE_ANTIALIASING);
	BFont small(font);
	small.SetSize(F(22));
	small.SetFace(B_REGULAR_FACE);

	float available = Bounds().Width() - S(24);
	bool sideBySide = fCompactClock && font.StringWidth(time.String())
		+ S(28) + small.StringWidth(date.String()) <= available;
	if (fCompactClock && !sideBySide)
		font.SetSize(F(56));
	if (font.StringWidth(time.String()) > available)
		font.SetSize(font.Size() * available / font.StringWidth(time.String()));
	small.TruncateString(&date, B_TRUNCATE_END, available);
	float timeWidth = font.StringWidth(time.String());
	float dateWidth = small.StringWidth(date.String());
	font_height height;
	font.GetHeight(&height);

	BPoint timeWhere, dateWhere;
	if (sideBySide) {
		// side by side, the pair centred
		float total = timeWidth + S(28) + dateWidth;
		timeWhere = BPoint(floorf((Bounds().Width() - total) / 2),
			fClockTop + height.ascent);
		dateWhere = BPoint(timeWhere.x + timeWidth + S(28), timeWhere.y);
	} else {
		timeWhere = BPoint(floorf((Bounds().Width() - timeWidth) / 2),
			fClockTop + height.ascent);
		dateWhere = BPoint(floorf((Bounds().Width() - dateWidth) / 2),
			timeWhere.y + height.descent + (fCompactClock ? S(26) : S(38)));
	}

	view->SetFont(&font);
	view->SetHighColor(0, 0, 0, 90);
	view->DrawString(time.String(), timeWhere + BPoint(2, 2));
	view->SetHighColor(Theme::kText);
	view->DrawString(time.String(), timeWhere);

	view->SetFont(&small);
	view->SetHighColor(0, 0, 0, 90);
	view->DrawString(date.String(), dateWhere + BPoint(1, 1));
	view->SetHighColor(with_alpha(Theme::kText, 230));
	view->DrawString(date.String(), dateWhere);
}


/*!	The folder's tile: a frosted square with the first nine panels' icons
	in a little grid, as a folder on a phone shows what is inside it.
*/
void
HomeView::_RenderFolderIcon(BView* view, BRect icon, const BString& id)
{
	float corner = Theme::Corner();
	view->SetHighColor(255, 255, 255, 70);
	view->FillRoundRect(icon, corner, corner);
	view->SetHighColor(255, 255, 255, 110);
	view->StrokeRoundRect(icon, corner, corner);

	float padding = roundf(icon.Width() * 0.15f);
	float gap = std::max(2.0f, roundf(icon.Width() * 0.06f));
	std::vector<AppEntry*> panels = _FolderApps(id);
	int columns = panels.size() > 4 ? 3 : panels.size() > 1 ? 2 : 1;
	float mini = floorf((icon.Width() + 1 - 2 * padding - (columns - 1) * gap) / columns);
	float inset = floorf((icon.Width() + 1 - columns * mini - (columns - 1) * gap) / 2);
	float top = panels.size() == 2 ? floorf((icon.Height() + 1 - mini) / 2) : inset;
	for (size_t i = 0; i < std::min<size_t>(9, panels.size()); i++) {
		BRect frame(0, 0, mini - 1, mini - 1);
		frame.OffsetTo(icon.left + inset + (i % columns) * (mini + gap),
			icon.top + top + (i / columns) * (mini + gap));
		if (panels[i]->icon != NULL) {
			view->DrawBitmap(panels[i]->icon, panels[i]->icon->Bounds(),
				frame, B_FILTER_BITMAP_BILINEAR);
		} else {
			view->SetHighColor(Theme::kSurfaceRaised);
			view->FillRoundRect(frame, 3, 3);
		}
	}
}


/*!	The open folder over whatever is behind it (the home screen or the
	drawer), dimmed.
*/
void
HomeView::_RenderFolder(BView* view)
{
	BRect bounds = view->Bounds();
	view->SetHighColor(0, 0, 0, 140);
	view->FillRect(bounds);

	float corner = Theme::Corner() * 1.5f;
	view->SetHighColor(with_alpha(Theme::kPanel, 242));
	view->FillRoundRect(fFolderFrame, corner, corner);
	view->SetHighColor(with_alpha(Theme::kText, 46));
	view->StrokeRoundRect(fFolderFrame, corner, corner);

	BFont font(be_bold_font);
	font.SetSize(F(26));
	font.SetFlags(B_FORCE_ANTIALIASING);
	view->SetFont(&font);
	font_height height;
	font.GetHeight(&height);
	view->SetHighColor(Theme::kText);
	BString label = fFolderName;
	font.TruncateString(&label, B_TRUNCATE_END,
		fFolderClose.left - fFolderFrame.left - kFolderPadding - S(24));
	view->DrawString(label.String(), BPoint(fFolderFrame.left + kFolderPadding
			+ S(12), fFolderFrame.top + floorf((kFolderTitleHeight
				+ height.ascent - height.descent) / 2)));

	view->SetHighColor(Theme::kSurface);
	view->FillEllipse(fFolderClose);
	draw_glyph(view, kGlyphClose, fFolderClose.InsetByCopy(S(12), S(12)),
		Theme::kText);

	view->SetHighColor(with_alpha(Theme::kText, 30));
	view->StrokeLine(BPoint(fFolderFrame.left + kFolderPadding,
			fFolderContent.top - 1),
		BPoint(fFolderFrame.right - kFolderPadding, fFolderContent.top - 1));

	BRegion region(fFolderContent);
	view->ConstrainClippingRegion(&region);
	float offset = fFolderContent.top - fFolderScroll;
	for (const Cell& cell : fFolderCells) {
		if (cell.frame.bottom + offset >= fFolderContent.top
			&& cell.frame.top + offset <= fFolderContent.bottom) {
			_RenderCell(view, cell, offset);
		}
	}
	view->ConstrainClippingRegion(NULL);

	// Where the list is when there is more of it than fits.
	float maxScroll = _MaxScroll();
	if (maxScroll > 0) {
		float track = fFolderContent.Height() - S(16);
		float knob = std::max(S(40), track * fFolderContent.Height()
			/ (fFolderContent.Height() + maxScroll));
		float knobTop = fFolderContent.top + S(8)
			+ (track - knob) * fFolderScroll / maxScroll;
		view->SetHighColor(with_alpha(Theme::kText, 90));
		view->FillRoundRect(BRect(fFolderFrame.right - S(10), knobTop,
			fFolderFrame.right - S(5), knobTop + knob), S(3), S(3));
	}
}


void
HomeView::_SetDrawer(bool open)
{
	_StopFling();
	if (open)
		be_app->PostMessage(kMsgDismissTasks);
	fDrawerOpen = open;
	fScroll = 0;
	fPressedCell = NULL;
	Invalidate();
}


void
HomeView::_SetFolder(bool open)
{
	_StopFling();
	fFolderOpen = open;
	fFolderScroll = 0;
	fPressedCell = NULL;
	Invalidate();
}


/*!	What a drag scrolls: the open folder, else the drawer. */
float&
HomeView::_ScrollValue()
{
	return fFolderOpen ? fFolderScroll : fScroll;
}


float
HomeView::_MaxScroll() const
{
	if (fFolderOpen) {
		if (fFolderCells.empty())
			return 0;
		// the last row and the padding under it, less what the panel's
		// rounded bottom keeps (S(8)), against the height on show
		float more = fFolderCells.back().frame.bottom + kFolderPadding - S(8)
			- fFolderContent.Height();
		return more > 1 ? more : 0;
	}
	if (fDrawerCells.empty())
		return 0;
	float contentBottom = fDrawerCells.back().frame.bottom + S(24);
	float visibleBottom = Bounds().bottom - Theme::NavBarHeight();
	return std::max(0.0f, contentBottom - visibleBottom);
}


const HomeView::Cell*
HomeView::_CellAt(BPoint where) const
{
	if (fFolderOpen) {
		if (!fFolderContent.Contains(where))
			return NULL;
		float offset = fFolderContent.top - fFolderScroll;
		for (const Cell& cell : fFolderCells) {
			if (cell.frame.OffsetByCopy(0, offset).Contains(where))
				return &cell;
		}
		return NULL;
	}

	if (fDrawerOpen) {
		if (where.y < _DrawerTop() - S(12)
			|| where.y > Bounds().bottom - Theme::NavBarHeight()) {
			return NULL;
		}
		for (const Cell& cell : fDrawerCells) {
			if (cell.frame.OffsetByCopy(0, -fScroll).Contains(where))
				return &cell;
		}
		return NULL;
	}

	for (const Cell& cell : fHomeCells) {
		if (cell.frame.Contains(where))
			return &cell;
	}
	return NULL;
}


void
HomeView::_StopFling()
{
	delete fFling;
	fFling = NULL;
}


void
HomeView::_Fling()
{
	bigtime_t now = system_time();
	float seconds = (now - fFlingTime) / 1000000.0f;
	fFlingTime = now;

	fVelocity *= powf(kFlingFriction, seconds);
	float& value = _ScrollValue();
	float scroll = std::clamp(value - fVelocity * seconds, 0.0f,
		_MaxScroll());
	bool stopped = scroll == value || fabsf(fVelocity) < S(20);
	value = scroll;
	Invalidate();
	if (stopped)
		_StopFling();
}


// #pragma mark - HomeWindow


HomeWindow::HomeWindow(BRect frame, AppList* apps)
	:
	BWindow(frame, "Home", B_NO_BORDER_WINDOW_LOOK, kDesktopWindowFeel,
		B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE
			| B_NOT_CLOSABLE | B_ASYNCHRONOUS_CONTROLS,
		B_ALL_WORKSPACES)
{
	fView = new HomeView(Bounds(), apps);
	AddChild(fView);
}


void
HomeWindow::WorkspaceActivated(int32 workspace, bool active)
{
	if (active)
		PostMessage(MobileLauncher::kChanged, fView);
}


void
HomeWindow::ScreenChanged(BRect frame, color_space mode)
{
	be_app->PostMessage(kMsgScreenChanged);
}


std::vector<AppEntry*>
HomeView::_FolderApps(const BString& id) const
{
	if (id == kFolderName)
		return fApps->Preferences();
	std::vector<AppEntry*> apps;
	auto folder = fLayout.folders.find(id);
	if (folder != fLayout.folders.end()) {
		for (const BString& member : folder->second) {
			if (AppEntry* app = fApps->FindBySignature(member.String()))
				apps.push_back(app);
		}
	}
	return apps;
}


void
HomeView::_ApplyLayout(const HomeLayout& previous)
{
	status_t status = fLayout.Save();
	if (status != B_OK) {
		fLayout = previous;
		BString error("Could not save the home screen.\n");
		error << strerror(status);
		(new BAlert("layout", error.String(), "OK"))->Go(NULL);
	}
	if (fFolderOpen && fFolderName != kFolderName
		&& !fLayout.folders.count(fFolderName))
		fFolderOpen = false;
	_CancelPress();
	_Layout();
	Invalidate();
}


void
HomeView::_DragEdge()
{
	int32 edge = 0;
	if (fFolderOpen) {
		if (fLastPoint.y < fFolderContent.top + S(24) && fFolderScroll > 0)
			edge = -1;
		if (fLastPoint.y > fFolderContent.bottom - S(24) && fFolderScroll < _MaxScroll())
			edge = 1;
	} else if (fLastPoint.y < fDock.top) {
		if (fLastPoint.x < S(36) && fPage > 0)
			edge = -1;
		if (fLastPoint.x > Bounds().right - S(36) && fPage + 1 < fPages)
			edge = 1;
	}
	if (edge != 0 && edge != fEdge) {
		BMessage turn('hEdg');
		turn.AddInt64("down", fDownTime);
		turn.AddInt32("edge", edge);
		BMessageRunner::StartSending(BMessenger(this), &turn, 550000, 1);
	}
	fEdge = edge;
}


// Both the highlight and the drop use this hit test. Coordinates of folder
// tiles include the scrolling offset, those of Home and the dock do not.
HomeView::Drop
HomeView::_Destination(BPoint where)
{
	if (!Bounds().Contains(where) || where.y < Theme::StatusBarHeight()
		|| where.y > Bounds().bottom - Theme::NavBarHeight() || fDrawerOpen)
		return {};

	const Cell* target = _CellAt(where);
	if (target != NULL && target->id == fDragged.id)
		return {};

	HomeLayout::Items* list = &fLayout.grid;
	BString before = fNextPage;
	BRect hint;
	if (fFolderOpen) {
		if (fFolderName == kFolderName || !fFolderContent.Contains(where))
			return {};
		list = &fLayout.folders.at(fFolderName);
		before = "";
	} else if (fDock.Contains(where)) {
		if (fDragged.app == NULL)
			return {};
		list = &fLayout.dock;
		bool pinned = std::find(list->begin(), list->end(), fDragged.id) != list->end();
		if (!pinned && list->size() >= HomeLayout::kDockLimit) {
			if (target == NULL)
				return {};
			return {Drop::Swap, list, target->id, target->frame};
		}
		before = "";
		// A short dock has space on either side of its centered icons.
		for (const Cell& cell : fHomeCells) {
			if (target == NULL && !cell.label && where.x < cell.frame.left) {
				target = &cell;
				break;
			}
		}
		hint = fDock;
	} else if (target != NULL && fDragged.app != NULL && target->id != kFolderName
		&& target->frame.InsetByCopy(target->frame.Width() * 0.27f,
			target->frame.Height() * 0.15f).Contains(where)) {
		return {Drop::Group, list, target->id, target->frame.InsetByCopy(S(6), S(6))};
	}

	// A removal earlier in the grid pulls the next page's first icon
	// back one slot. Keep the insertion on the page under the finger.
	if (list == &fLayout.grid && !fNextPage.IsEmpty() && target == NULL) {
		for (const Cell& cell : fHomeCells) {
			if (cell.label)
				target = &cell;
		}
	}
	if (target != NULL) {
		BRect frame = target->frame;
		if (fFolderOpen)
			frame.OffsetBy(0, fFolderContent.top - fFolderScroll);
		bool after = where.y > frame.bottom || where.x > (frame.left + frame.right) / 2;
		auto it = std::find(list->begin(), list->end(), target->id);
		if (it == list->end())
			return {};
		if (list == &fLayout.grid) {
			auto source = std::find(list->begin(), list->end(), fDragged.id);
			if (target == &fHomeCells.front() && source < it)
				after = true;
			if (!fNextPage.IsEmpty() && source > it
				&& std::next(it) != list->end() && *std::next(it) == fNextPage)
				after = false;
		}
		if (after)
			++it;
		before = it != list->end() ? *it : BString();
		float x = after ? frame.right : frame.left;
		hint = BRect(x - S(3), frame.top + S(10), x + S(3), frame.bottom - S(10));
		if (fFolderOpen)
			hint = hint & fFolderContent;
	}
	return {Drop::Insert, list, before, hint};
}


void
HomeView::_Drop(BPoint where)
{
	Drop drop = _Destination(where);
	if (drop.kind == Drop::Cancel)
		return;

	HomeLayout previous = fLayout;
	if (drop.kind == Drop::Group) {
		BString folder = fLayout.folders.count(drop.before)
			? drop.before : fLayout.CreateFolder(drop.before);
		fLayout.Move(fDragged.id, fLayout.folders.at(folder), "");
	} else if (drop.kind == Drop::Swap)
		fLayout.SwapIntoDock(fDragged.id, drop.before);
	else
		fLayout.Move(fDragged.id, *drop.list, drop.before);
	_ApplyLayout(previous);
}


void
HomeView::_EditMenu(const Cell& cell, BPoint where)
{
	BPopUpMenu* menu = new BPopUpMenu("Organize", false, false);
	BFont font(be_plain_font);
	font.SetSize(std::max(F(20), font.Size()));
	menu->SetFont(&font);
	auto add = [&](const char* title, HomeAction action, const char* folder = NULL) {
		BMessage* command = new BMessage('hAct');
		command->AddInt32("action", action);
		command->AddString("id", cell.id);
		if (folder != NULL)
			command->AddString("folder", folder);
		BMenuItem* item = new BMenuItem(title, command);
		item->SetTarget(this);
		menu->AddItem(item);
	};

	auto grid = std::find(fLayout.grid.begin(), fLayout.grid.end(), cell.id);
	auto dock = std::find(fLayout.dock.begin(), fLayout.dock.end(), cell.id);
	bool onGrid = grid != fLayout.grid.end();
	bool inDock = dock != fLayout.dock.end();
	HomeLayout::Items* list = onGrid ? &fLayout.grid : inDock ? &fLayout.dock : NULL;
	if (list == NULL && fFolderOpen && fFolderName != kFolderName)
		list = &fLayout.folders.at(fFolderName);
	if (list != NULL && list->size() > 1) {
		auto pos = std::find(list->begin(), list->end(), cell.id);
		if (pos != list->begin() && pos != list->end())
			add("Move earlier", kEarlier);
		if (pos != list->end() && pos + 1 != list->end())
			add("Move later", kLater);
	}
	if (fLayout.folders.count(cell.id))
		add("Rename folder…", kRenameFolder);
	if (!onGrid)
		add("Add to home screen", kAddHome);
	if (cell.app != NULL) {
		if (!inDock && fLayout.dock.size() < HomeLayout::kDockLimit)
			add("Move to dock", kAddDock);
		add("Create folder", kNewFolder);
		for (const auto& folder : fLayout.folders) {
			if (fFolderOpen && folder.first == fFolderName)
				continue;
			BString title("Move to ");
			title << folder.first;
			add(title.String(), kMoveInto, folder.first.String());
		}
	}
	if ((onGrid || inDock || list != NULL) && cell.app != NULL)
		add("Remove shortcut", kRemove);
	if (menu->CountItems() == 0) {
		delete menu;
		return;
	}
	menu->SetAsyncAutoDestruct(true);
	menu->Go(ConvertToScreen(where), true, true, true);
}


void
HomeView::_Organize(const BMessage& command)
{
	BString id = command.GetString("id", "");
	auto folder = fLayout.folders.find(command.GetString("folder", ""));
	if (fApps->FindBySignature(id.String()) == NULL && id != kFolderName
		&& fLayout.folders.count(id) == 0)
		return;
	HomeLayout previous = fLayout;
	HomeAction action = (HomeAction)command.GetInt32("action", -1);
	switch (action) {
		case kAddHome:
			fLayout.Move(id, fLayout.grid, "");
			break;
		case kAddDock:
			if (fLayout.dock.size() >= HomeLayout::kDockLimit)
				return;
			fLayout.Move(id, fLayout.dock, "");
			break;
		case kRenameFolder:
		{
			if (!fLayout.folders.count(id))
				return;
			FolderNameWindow* editor = new FolderNameWindow(this, id);
			BMessage editing(kMsgFolderEditor);
			editing.AddMessenger("editor", BMessenger(editor));
			be_app->PostMessage(&editing);
			editor->Show();
			return;
		}
		case kNewFolder:
			fFolderName = fLayout.CreateFolder(id);
			fDrawerOpen = false;
			fFolderOpen = true;
			fFolderScroll = 0;
			break;
		case kMoveInto:
			if (folder == fLayout.folders.end())
				return;
			fLayout.Move(id, folder->second, "");
			break;
		case kRemove:
			fLayout.Remove(id);
			break;
		case kEarlier:
		case kLater:
		{
			auto reorder = [&](HomeLayout::Items& list) {
				auto pos = std::find(list.begin(), list.end(), id);
				if (pos == list.end() || (action == kEarlier && pos == list.begin())
					|| (action == kLater && pos + 1 == list.end()))
					return;
				std::iter_swap(pos, pos + (action == kEarlier ? -1 : 1));
			};
			reorder(fLayout.grid);
			reorder(fLayout.dock);
			for (auto& entry : fLayout.folders)
				reorder(entry.second);
			break;
		}
	}
	_ApplyLayout(previous);
}
