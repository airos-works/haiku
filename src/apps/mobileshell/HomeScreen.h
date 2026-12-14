/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef HOME_SCREEN_H
#define HOME_SCREEN_H

/*	HomeScreen: the window behind every application. A clock, a grid of
	favourite applications and a dock over the wallpaper (the desktop's own
	picture where it has one); swipe up (or tap the handle) for the drawer
	with every application, swipe down to close it again. The drawer scrolls
	with the finger and keeps going after a flick.

	The preferences panels sit in a "Preferences" folder, the last tile of
	the home grid and a tile of the drawer, as on a phone: tapping it opens
	the folder over the screen, a panel with the folder's name and a grid
	of the panels that scrolls with the finger; a tap outside it, its close
	button or the Home button closes it. The action drawer's Settings opens
	the same folder (ShowSettings()).
*/

#include "HomeLayout.h"

#include <View.h>
#include <Window.h>

#include <vector>


class AppList;
struct AppEntry;
class BBitmap;
class BMessageRunner;


class HomeView : public BView {
public:
								HomeView(BRect frame, AppList* apps);
	virtual						~HomeView();

	virtual	void				AttachedToWindow();
	virtual	void				DetachedFromWindow();
	virtual	void				FrameResized(float width, float height);
	virtual	void				Draw(BRect updateRect);
	virtual	void				KeyDown(const char* bytes, int32 count);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* dragMessage);
	virtual	void				MouseUp(BPoint where);
	virtual	void				MessageReceived(BMessage* message);

			void				ShowHome();
			void				ShowLauncher();
			const BBitmap*		Wallpaper() const { return fWallpaper; }
			void				ShowSettings();

private:
	// A tile: an application, or the Preferences folder (app NULL).
	struct Cell {
		BRect		frame;
		AppEntry*	app;
		bool		label;
		BString		id;
	};

			void				_Organize(const BMessage& command);
			void				_EditMenu(const Cell& cell, BPoint where);
			void				_ApplyLayout(const HomeLayout& previous);
			struct Drop {
		enum Kind { Cancel, Insert, Group, Swap } kind = Cancel;
		HomeLayout::Items* list = NULL;
		BString before;
		BRect hint;
	};
			Drop				_Destination(BPoint where);
			void				_Drop(BPoint where);
			void				_DragEdge();
			void				_CancelPress();
			std::vector<AppEntry*> _FolderApps(const BString& id) const;
			void				_MakeWallpaper();
			BBitmap*			_DesktopPicture() const;
			float				_DrawerTop() const;
			void				_Layout();
			void				_RenderCell(BView* view, const Cell& cell,
									float offset, bool ghost = false);
			void				_RenderClock(BView* view);
			void				_RenderFolderIcon(BView* view, BRect icon, const BString& id);
			void				_RenderFolder(BView* view);
			void				_LayoutFolder();
			void				_SetDrawer(bool open);
			void				_SetFolder(bool open);
			float&				_ScrollValue();
			float				_MaxScroll() const;
			const Cell*			_CellAt(BPoint where) const;
			void				_StopFling();
			void				_Fling();

			AppList*			fApps;
			HomeLayout			fLayout;
			BString				fFolderName;
			int32				fPage = 0;
			int32				fPages = 1;
			BMessageRunner*		fLongPress = NULL;
			bool				fEditing = false;
			Cell				fDragged;
			int32				fEdge = 0;
			BString				fNextPage;
			bool				fHideClock = false;
			bigtime_t			fDownTime = 0;
			bool				fGestures = false;
			BBitmap*			fWallpaper;

			std::vector<Cell>	fHomeCells;
			std::vector<Cell>	fDrawerCells;
			BRect				fDock;
			BRect				fHandle;
			float				fClockTop;
			bool				fCompactClock;	// the date beside the time

			bool				fDrawerOpen;
			float				fScroll;

			// The Preferences folder: its panel, the title strip with the
			// close button, the part of the panel that scrolls, and its
			// tiles (in content coordinates: add fFolderContent.top -
			// fFolderScroll).
			bool				fFolderOpen;
			BRect				fFolderFrame;
			BRect				fFolderClose;
			BRect				fFolderContent;
			std::vector<Cell>	fFolderCells;
			float				fFolderScroll;
			bool				fDownInFolder;
			float				fScrollAtDown;
			bool				fTracking;
			bool				fMoved;
			BPoint				fDownPoint;
			const Cell*			fPressedCell;

			// The finger's speed in pixels per second, and the scrolling it
			// keeps up after a flick
			float				fVelocity;
			BPoint				fLastPoint;
			bigtime_t			fLastTime;
			BMessageRunner*		fFling;
			bigtime_t			fFlingTime;
};


class HomeWindow : public BWindow {
public:
								HomeWindow(BRect frame, AppList* apps);

	virtual	void				ScreenChanged(BRect frame, color_space mode);
	virtual	void				WorkspaceActivated(int32 workspace, bool active);

			HomeView*			View() const { return fView; }

private:
			HomeView*			fView;
};


#endif	// HOME_SCREEN_H
