/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */

/*	The mobile shell: a touch desktop for a machine used as a tablet. While
	it runs it stands in for Tracker's desktop and the Deskbar with a home
	screen, a status bar, a navigation panel, an action drawer, a task
	switcher and an on-screen keyboard, and keeps every application window
	full-screen between the panels.

	It takes the desktop over when it starts and gives it back when it is
	asked to quit: the Deskbar and the desktop reappear, and every window
	gets the look and frame it had. "MobileShell --restore" does only the
	giving back, after a shell that died without.
*/


#include "ActionDrawer.h"
#include "AppList.h"
#include "EditMenu.h"
#include "HomeScreen.h"
#include "Keyboard.h"
#include "Panels.h"
#include "SavedState.h"
#include "TaskSwitcher.h"
#include "Theme.h"
#include "WindowTracker.h"

#include <MobileKit.h>
#include <MobileLauncherSettings.h>
#include <TabletModeSettings.h>
#include <InterfacePrivate.h>

#include <Application.h>
#include <FindDirectory.h>
#include <Input.h>
#include <MenuItem.h>
#include <Notifications.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <MessageRunner.h>
#include <Roster.h>
#include <Screen.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <algorithm>
#include <vector>


static const uint32 kMsgTrackWindows = 'trck';
static const uint32 kMsgScreenshotNow = 'shtN';
// From Mobile Kit's SetDirectTouch(): "window" (BMessenger), "id" (int64,
// which of the window's views), "rect" (BRect, screen; invalid: none),
// "direct" (bool).
static const uint32 kMsgDirectTouch = 'mVdt';

static const bigtime_t kTrackInterval = 300000;
// every so many polls of the windows: the Deskbar may have come back, the
// keyboard add-on may be a new one (input_server was restarted)
static const int32 kHousekeepingPolls = 10;

// Terminal's view takes text without saying so (it isn't
// B_INPUT_METHOD_AWARE), so it is known by its signature.
static const char* kTerminalSignature = "application/x-vnd.Haiku-Terminal";
// Tracker's windows are of icons, not text: a long press there is the
// secondary click, as on its desktop.
static const char* kTrackerSignature = "application/x-vnd.Be-TRAK";

static volatile sig_atomic_t sQuitSignal = 0;


static void
quit_signal(int)
{
	sQuitSignal = 1;
}


class ShellApp : public BApplication {
public:
								ShellApp();
	virtual						~ShellApp();

	virtual	void				ArgvReceived(int32 argc, char** argv);
	virtual	void				ReadyToRun();
	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

private:
			void				_LayoutWindows();
			void				_UpdateWindows();
			void				_RefreshNotices();
			void				_HideBanner();
			void				_SetBadge(const BString& signature, const BString& badge);
			void				_SetKeyboard(bool show);
			void				_NotifyKeyboard();
			void				_UpdateWorkArea();
			void				_UpdateHoldArea();
			void				_SendHoldArea(const mobile_hold_area& area);
			void				_SetDirectTouch(BMessage* message);
			void				_PruneDirectTouch();
			void				_HelloKeyboard();
			void				_Launch(entry_ref ref);
			void				_HideOverlays(bool now = false);
			bool				_OverlayShown();
			void				_DismissEditMenu();
			void				_QueryKeyboard(team_id team);
			void				_ApplyFrontChrome();
			void				_PruneMobileRequests();
			void				_ApplyOrientation();

			AppList				fApps;
			WindowTracker		fTracker;
			BRect				fScreen;
			bool				fRestoreOnly;
			bool				fStarted;
			bool				fGestures = false;

			HomeWindow*			fHome;
			PanelWindow*		fStatusBar;
			StatusBarView*		fStatusView;
			PanelWindow*		fNavBar;
			PanelWindow*		fKeyboard;
			KeyboardView*		fKeyboardView;
			OverlayWindow*		fDrawerWindow;
			ActionDrawerView*	fDrawer;
			NotificationCenter fNotices;
			std::map<BString, BString> fExplicitBadges;
			std::map<BString, int32> fNoticeCounts;
			PanelWindow* fBannerWindow = NULL;
			NotificationBanner* fBanner = NULL;
			int64 fBannerSerial = -1;
			bigtime_t fBannerEnds = 0;
			OverlayWindow*		fTasksWindow;
			TaskSwitcherView*	fTasks;
			EditMenuWindow*		fEditMenu;
			CaretLoupeWindow*	fLoupe = NULL;

			BMessageRunner*		fPulse;
			BMessageRunner*		fTrackRunner;
			int32				fPolls;
			bool				fKeyboardShown;
			// the window whose text field the keyboard's layout is for
			BMessenger			fKeyboardTarget;
			BMessenger			fFolderEditor;
			bigtime_t			fPendingPress = -1;
			BMessenger			fHoldWindow;
			BMessenger			fHoldView;
			mobile_hold_area	fHoldArea;	// as the touch filter has it

			// where the applications asked for a finger to be a mouse
			struct DirectView {
				BMessenger		window;
				int64			id;
				BRect			rect;	// screen
			};
			std::vector<DirectView> fDirectViews;
			mobile_direct_areas	fDirectAreas;	// as the touch filter has it
			bool				fDirectSent;
			int32				fFrontToken;	// the window in front

			// Mobile Kit's requests: the status bar of a window in front,
			// network activity by team
			struct StatusRequest {
				BMessenger		window;
				int32			style;
				bool			hidden;
			};
			std::vector<StatusRequest> fStatusRequests;
			std::vector<std::pair<BMessenger, uint32> > fOrientationRequests;
			uint32 fSentOrientationMask = 0;
			team_id fOrientationServer = -1;
			int32 fManualBaseRotation = -1;
			bool				fStatusHidden = false;
			std::vector<team_id> fNetworkTeams;
};


ShellApp::ShellApp()
	:
	BApplication(MOBILE_SHELL_SIGNATURE),
	fTracker(be_app->Team()),
	fRestoreOnly(false),
	fStarted(false),
	fHome(NULL),
	fStatusBar(NULL),
	fStatusView(NULL),
	fNavBar(NULL),
	fKeyboard(NULL),
	fKeyboardView(NULL),
	fDrawerWindow(NULL),
	fDrawer(NULL),
	fTasksWindow(NULL),
	fTasks(NULL),
	fEditMenu(NULL),
	fPulse(NULL),
	fTrackRunner(NULL),
	fPolls(0),
	fKeyboardShown(false),
	fDirectSent(false),
	fFrontToken(-1)
{
	memset(&fHoldArea, 0, sizeof(fHoldArea));
	memset(&fDirectAreas, 0, sizeof(fDirectAreas));
}


ShellApp::~ShellApp()
{
	delete fPulse;
	delete fTrackRunner;
}


void
ShellApp::ArgvReceived(int32 argc, char** argv)
{
	// Before the shell is up only; a running shell has nothing to restore.
	if (fStarted)
		return;
	for (int32 i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--restore") == 0)
			fRestoreOnly = true;
	}
}


void
ShellApp::ReadyToRun()
{
	if (fRestoreOnly) {
		// what a shell that died left behind
		fTracker.RestoreDesktop();
		PostMessage(B_QUIT_REQUESTED);
		return;
	}
	fStarted = true;

	signal(SIGTERM, quit_signal);
	signal(SIGHUP, quit_signal);

	fScreen = BScreen().Frame();
	fApps.Scan();

	fHome = new HomeWindow(fScreen, &fApps);
	fHome->Show();

	fStatusBar = new PanelWindow(BRect(0, 0, 10, 10), "Status bar");
	fStatusView = new StatusBarView(fStatusBar->Bounds());
	fStatusBar->AddChild(fStatusView);

	fNavBar = new PanelWindow(BRect(0, 0, 10, 10), "Navigation");
	BMessage settings;
	MobileLauncher::Read(MobileLauncher::kPreferences, settings);
	fGestures = settings.GetBool("gestures", false);
	fNavBar->AddChild(new NavBarView(fNavBar->Bounds(), fGestures));

	fKeyboard = new PanelWindow(BRect(0, 0, 10, 10), "Keyboard");
	fKeyboardView = new KeyboardView(fKeyboard->Bounds());
	fKeyboard->AddChild(fKeyboardView);

	fDrawerWindow = new OverlayWindow(BRect(0, 0, 10, 10), "Action drawer");
	fDrawer = new ActionDrawerView(fDrawerWindow->Bounds());
	fDrawerWindow->AddChild(fDrawer);

	fBannerWindow = new PanelWindow(BRect(0, 0, 10, 10), "Notification banner");
	fBanner = new NotificationBanner(fBannerWindow->Bounds());
	fBannerWindow->AddChild(fBanner);
	fBannerWindow->Hide();
	fBannerWindow->Show();

	fTasksWindow = new OverlayWindow(BRect(0, 0, 10, 10), "Task switcher");
	fTasks = new TaskSwitcherView(fTasksWindow->Bounds());
	fTasksWindow->AddChild(fTasks);
	fTracker.beforeMinimize = [this](const TrackedWindow& window) {
		if (fTasksWindow->Lock()) {
			fTasks->Capture(window);
			fTasksWindow->Unlock();
		}
	};

	fEditMenu = new EditMenuWindow();
	fLoupe = new CaretLoupeWindow();
	fLoupe->Hide();
	fLoupe->Show();

	_LayoutWindows();

	fStatusBar->Show();
	fNavBar->Show();
	// Hide() then Show() starts a window's thread but leaves it hidden.
	fKeyboard->Hide();
	fKeyboard->Show();
	fDrawerWindow->Hide();
	fDrawerWindow->Show();
	fTasksWindow->Hide();
	fTasksWindow->Show();
	fEditMenu->Hide();
	fEditMenu->Show();

	fTracker.HideDesktop();
	_UpdateWorkArea();
	_UpdateWindows();
	_HelloKeyboard();
	_UpdateHoldArea();

	BMessage pulse(kMsgPulse);
	fPulse = new BMessageRunner(be_app_messenger, &pulse, 1000000);
	BMessage track(kMsgTrackWindows);
	fTrackRunner = new BMessageRunner(be_app_messenger, &track,
		kTrackInterval);
}


bool
ShellApp::QuitRequested()
{
	if (fStarted) {
		fStarted = false;
		fNotices.Clear(false);
		delete fPulse;
		fPulse = NULL;
		delete fTrackRunner;
		fTrackRunner = NULL;

		// no more long presses, no more keys
		mobile_hold_area none = {};
		_SendHoldArea(none);
		port_id port = find_port(MOBILE_KEYBOARD_PORT);
		if (port >= 0) {
			write_port_etc(port, kMobileBye, NULL, 0, B_RELATIVE_TIMEOUT,
				100000);
		}

		// The shell's windows go first, so that the desktop comes back
		// from under them in one piece.
		BWindow* windows[] = { fBannerWindow, fLoupe, fEditMenu, fDrawerWindow, fTasksWindow,
			fKeyboard, fStatusBar, fNavBar };
		for (BWindow* window : windows) {
			if (window != NULL && window->Lock()) {
				if (!window->IsHidden())
					window->Hide();
				window->Unlock();
			}
		}
		fTracker.RestoreDesktop();
		if (fManualBaseRotation >= 0) {
			BMessage request;
			request.AddInt32("rotation", fManualBaseRotation);
			BPrivate::set_display_layout(request);
		}
	}
	return BApplication::QuitRequested();
}


void
ShellApp::MessageReceived(BMessage* message)
{
	if (!fStarted) {
		BApplication::MessageReceived(message);
		return;
	}

	if (message->what == kMsgTouchBegan || message->what == kMsgAppHold) {
		port_info info;
		if (get_port_info(find_port(MOBILE_TOUCH_PORT), &info) != B_OK
			|| info.team != message->ReturnAddress().Team())
			return;
	}

	switch (message->what) {
		case 'mVpr':
		{
			BMessenger target;
			BMessage reply(B_REPLY);
			if (message->FindMessenger("window", &target) == B_OK
				&& target.Team() == message->ReturnAddress().Team()
				&& fTracker.PrepareWindow(target, message->GetRect("frame", BRect()),
					message->GetInt32("look", B_TITLED_WINDOW_LOOK),
					message->GetBool("file panel", false))) {
				reply.AddRect("area", fTracker.WorkArea());
			}
			message->SendReply(&reply);
			break;
		}
		case kMsgDirectTouch:
			_SetDirectTouch(message);
			_UpdateHoldArea();
			break;

		case kMsgPulse:
			if (fBannerSerial >= 0 && system_time() >= fBannerEnds)
				_HideBanner();
			fStatusBar->PostMessage(kMsgPulse, fStatusView);
			fHome->PostMessage(kMsgPulse, fHome->View());
			fTasksWindow->PostMessage(kMsgPulse, fTasks);
			break;

		case kMsgTrackWindows:
			if (sQuitSignal != 0) {
				PostMessage(B_QUIT_REQUESTED);
				break;
			}
			if (++fPolls % kHousekeepingPolls == 0) {
				fTracker.HideDesktop();
				_HelloKeyboard();
				_PruneDirectTouch();
				_PruneMobileRequests();
				_ApplyOrientation();
			}
			_UpdateWindows();
			{
				// another window in front: the selection was the last one's
				const TrackedWindow* front = fTracker.Front();
				int32 token = front != NULL ? front->token : -1;
				if (token != fFrontToken) {
					fFrontToken = token;
					_DismissEditMenu();
					_ApplyFrontChrome();
					_ApplyOrientation();
				}
			}
			// No application on the screen, no keyboard: the windows that
			// going home minimizes pass the focus along as they go, and the
			// last word on it may have been a text field's.
			if (fTracker.Front() == NULL && fKeyboardShown && !fFolderEditor.IsValid())
				_SetKeyboard(false);
			_UpdateHoldArea();
			break;

		case B_KEY_MAP_LOADED:
			if (fKeyboard != NULL && fKeyboard->Lock()) {
				fKeyboardView->ReloadKeymap();
				fKeyboard->Unlock();
			}
			break;
		case kMsgScreenChanged:
			// The drawer and the switcher dim a picture of the screen as it
			// was, and the edit menu points at a selection that moved.
			_DismissEditMenu();
			_HideOverlays(true);
			_LayoutWindows();
			_UpdateWorkArea();
			_UpdateHoldArea();
			break;

		case kMsgOverlayChanged:
			_DismissEditMenu();
			_UpdateHoldArea();
			break;

		case MobileLauncher::kChanged:
		{
			BMessage settings;
			MobileLauncher::Read(MobileLauncher::kPreferences, settings);
			fGestures = settings.GetBool("gestures", false);
			if (fNavBar->Lock()) {
				static_cast<NavBarView*>(fNavBar->ChildAt(0))->SetGestures(fGestures);
				fNavBar->Unlock();
			}
			fHome->PostMessage(MobileLauncher::kChanged, fHome->View());
			_UpdateHoldArea();
			break;
		}
		case kMsgEdgeBack:
			if (!fGestures)
				break;
			if (fKeyboardShown)
				_SetKeyboard(false);
			else if (const TrackedWindow* front = fTracker.Front()) {
				BMessage back(BMobileKit::B_MOBILE_NAVIGATE_BACK), reply;
				if (front->messenger.SendMessage(&back, &reply, 50000, 150000) == B_OK
					&& reply.HasBool("handled")) {
					if (!reply.GetBool("handled", false))
						PostMessage(kMsgShowTasks);
					break;
				}
				// Older Mobile Kit navigation controllers and native Haiku apps
				// already handle Escape as Back.
				mobile_key key = {};
				key.key = 1;
				key.raw = key.bytes[0] = B_ESCAPE;
				port_id port = find_port(MOBILE_KEYBOARD_PORT);
				if (port >= 0)
					write_port_etc(port, kMobileKey, &key, sizeof(key),
						B_RELATIVE_TIMEOUT, 0);
			}
			break;

		case kMsgTouchBegan:
		{
			// From the touch filter: a finger came down on an application.
			// Anywhere but on the edit menu, the menu goes.
			BPoint where;
			if (message->FindPoint("where", &where) != B_OK)
				break;
			fPendingPress = message->GetInt64("press", -1);
			fHoldView = BMessenger();
			const TrackedWindow* front = fTracker.Front();
			if (front != NULL && fPendingPress >= 0) {
				fHoldWindow = front->messenger;
				BMessage query('mVhq');
				query.AddPoint("where", where);
				query.AddInt64("press", fPendingPress);
				fHoldWindow.SendMessage(&query, this, 0);
			}
			if (fKeyboardShown && fKeyboard->Lock()) {
				fKeyboardView->EndComposition();
				fKeyboard->Unlock();
			}
			if (fEditMenu->Lock()) {
				bool on = !fEditMenu->IsHidden()
					&& fEditMenu->Frame().Contains(where);
				fEditMenu->Unlock();
				if (!on)
					_DismissEditMenu();
			}
			break;
		}

		case 'mVhc':
		{
			BMessenger view;
			const TrackedWindow* front = fTracker.Front();
			if (front == NULL || front->messenger != fHoldWindow
				|| message->GetInt64("press", -1) != fPendingPress
				|| message->ReturnAddress().Team() != front->team
				|| message->FindMessenger("view", &view) != B_OK
				|| view.Team() != front->team)
				break;
			port_id port = find_port(MOBILE_TOUCH_PORT);
			if (port >= 0 && write_port_etc(port, kMobileClaimHold,
					&fPendingPress, sizeof(fPendingPress), B_RELATIVE_TIMEOUT,
					0) == B_OK)
				fHoldView = view;
			break;
		}

		case kMsgAppHold:
			if (message->GetInt64("press", -1) == fPendingPress
				&& fHoldView.IsValid()) {
				BMessage event(*message);
				fHoldView.SendMessage(&event, (BHandler*)NULL, 0);
				if (message->GetInt32("phase", 0) == B_WHEEL_PHASE_ENDED)
					fHoldView = BMessenger();
			}
			break;

		case 'mLup':
		{
			const TrackedWindow* front = fTracker.Front();
			if (front == NULL || message->ReturnAddress().Team() != front->team)
				break;
			BPoint point;
			if (message->GetBool("show", false) && !_OverlayShown()
				&& message->FindPoint("where", &point) == B_OK)
				fLoupe->ShowAt(point, front->frame & fTracker.WorkArea());
			else
				fLoupe->Dismiss();
			break;
		}

		case 'mEdM':
		{
			const TrackedWindow* front = fTracker.Front();
			BMessenger target, window;
			BRect anchor;
			if (front == NULL || _OverlayShown()
				|| message->FindMessenger("target", &target) != B_OK
				|| target.Team() != message->ReturnAddress().Team()
				|| message->FindMessenger("window", &window) != B_OK
				|| window != front->messenger || target.Team() != front->team
				|| message->FindRect("anchor", &anchor) != B_OK
				|| !message->HasMessage("command"))
				break;
			anchor = anchor & front->frame & fTracker.WorkArea();
			if (anchor.IsValid()) {
				fEditMenu->ShowAt(anchor.LeftTop(), anchor.RightBottom(),
					fTracker.WorkArea(), {}, target, message);
			}
			break;
		}

		case kMsgTouchSelected:
		{
			// A long press selected something: offer what to do with it.
			BPoint where;
			BPoint from;
			if (message->FindPoint("where", &where) != B_OK
				|| message->FindPoint("from", &from) != B_OK
				|| _OverlayShown()) {
				break;
			}
			// the application's own items (Mobile Kit's AddEditMenuItem())
			std::vector<BString> extra;
			BMessage available;
			BMessenger target;
			if (const TrackedWindow* front = fTracker.Front()) {
				target = front->messenger;
				BMessage validation('mEtQ');
				validation.AddPoint("where", where);
				target.SendMessage(&validation, &available, 50000, 100000);
				BMessage query(BMobileKit::B_MOBILE_KEYBOARD_QUERY);
				BMessage reply;
				const char* item;
				if (target.SendMessage(&query, &reply, 50000, 150000) == B_OK
					&& reply.what == B_REPLY) {
					for (int32 i = 0; reply.FindString("edit item", i, &item)
							== B_OK; i++)
						extra.push_back(item);
				}
			}
			fEditMenu->ShowAt(from, where, fTracker.WorkArea(), extra, target, NULL, available);
			break;
		}

		case kMsgLaunch:
		{
			_HideOverlays(true);
			entry_ref ref;
			if (message->FindRef("ref", &ref) == B_OK)
				_Launch(ref);
			break;
		}

		case kMsgGoHome:
			if (fFolderEditor.IsValid())
				fFolderEditor.SendMessage(B_QUIT_REQUESTED);
			_DismissEditMenu();
			_HideOverlays();
			_SetKeyboard(false);
			fTracker.MinimizeAll();
			if (fHome->Lock()) {
				fHome->View()->ShowHome();
				fHome->Unlock();
			}
			break;

		case kMsgShowSettings:
			_HideOverlays();
			fTracker.MinimizeAll();
			if (fHome->Lock()) {
				fHome->View()->ShowHome();
				fHome->View()->ShowSettings();
				fHome->Unlock();
			}
			break;

		case kMsgSwitchApp:
		{
			_HideOverlays(true);
			_SetKeyboard(false);
			_UpdateWindows();
			if (fTasksWindow->Lock()) {
				int direction = message->GetInt32("direction", 1) < 0 ? -1 : 1;
				int32 token = fTasks->Adjacent(direction);
				fTasksWindow->Unlock();
				if (token >= 0)
					fTracker.Activate(token);
			}
			break;
		}

		case kMsgCardKey:
			if (!message->IsSourceRemote())
				fTasksWindow->PostMessage(message, fTasks);
			break;

		case kMsgDismissTasks:
			if (fTasksWindow->Lock()) {
				if (!fTasksWindow->IsHidden())
					fTasks->Dismiss();
				fTasksWindow->Unlock();
			}
			break;

		case kMsgSwipeUp:
		case kMsgShowTasks:
		{
			_HideBanner();
			if (fDrawerWindow->Lock()) {
				if (!fDrawerWindow->IsHidden())
					fDrawer->Dismiss();
				fDrawerWindow->Unlock();
			}
			_SetKeyboard(false);
			_UpdateWindows();
			if (!fTasksWindow->Lock())
				break;
			if (!fTasksWindow->IsHidden()) {
				if (message->what == kMsgSwipeUp) {
					fTasks->Dismiss();
					fTasksWindow->Unlock();
					if (fHome->Lock()) {
						fHome->View()->ShowLauncher();
						fHome->Unlock();
					}
				} else {
					fTasks->ActivateCenter();
					fTasksWindow->Unlock();
				}
				break;
			}
			fTasksWindow->Unlock();
			// Capture before minimizing. The real Home dock stays exposed
			// below Card view, including its normal drag and launch targets.
			fTracker.MinimizeAll();
			if (fHome->Lock()) {
				fHome->View()->ShowHome();
				if (fTasksWindow->Lock()) {
					fTasks->Open(fHome->View()->Wallpaper());
					fTasksWindow->Unlock();
				}
				fHome->Unlock();
			}
			break;
		}

		case kMsgShowDrawer:
			_HideBanner();
			if (fDrawerWindow->Lock()) {
				if (fDrawerWindow->IsHidden())
					fDrawer->Open();
				else
					fDrawer->Close();
				fDrawerWindow->Unlock();
			}
			break;

		case kMsgCloseActive:
		{
			if (fTasksWindow->Lock()) {
				bool shown = !fTasksWindow->IsHidden();
				if (shown) {
					BMessage close(kMsgCardKey);
					close.SetInt32("key", B_DELETE);
					fTasksWindow->PostMessage(&close, fTasks);
				}
				fTasksWindow->Unlock();
				if (shown)
					break;
			}
			_DismissEditMenu();
			_HideOverlays();
			_UpdateWindows();
			if (const TrackedWindow* front = fTracker.Front())
				fTracker.Close(front->token);
			break;
		}

		case kMsgActivateWindow:
		case kMsgCloseWindow:
		{
			int32 token;
			if (message->FindInt32("token", &token) != B_OK)
				break;
			BMessenger original;
			if (message->FindMessenger("window", &original) != B_OK)
				break;
			_UpdateWindows();
			const auto& windows = fTracker.Windows();
			if (std::none_of(windows.begin(), windows.end(), [&](const TrackedWindow& window) {
				return window.token == token && window.messenger == original;
			}))
				break;
			if (message->what == kMsgActivateWindow)
				fTracker.Activate(token);
			else
				fTracker.Close(token);
			break;
		}

		case kMsgToggleKeyboard:
		{
			bool hidden = true;
			if (fKeyboard->Lock()) {
				hidden = fKeyboard->IsHidden();
				fKeyboard->Unlock();
			}
			_SetKeyboard(hidden);
			if (hidden && fTracker.Front() != NULL)
				_QueryKeyboard(fTracker.Front()->team);
			break;
		}

		case kMsgFolderEditor:
			message->FindMessenger("editor", &fFolderEditor);
			break;

		case kMsgTextFocus:
		{
			// From the keyboard add-on: the keyboard comes up with a text
			// field and goes with it.
			bool text = message->GetBool("text", false);
			team_id team = message->GetInt32("team", -1);
			if (team == Team()) {
				if (fFolderEditor.IsValid())
					_SetKeyboard(text);
				break;
			}
			app_info info;
			if (!text && team >= 0
				&& be_roster->GetRunningAppInfo(team, &info) == B_OK
				&& strcmp(info.signature, kTerminalSignature) == 0) {
				text = true;
			}
			// another field: the word swiped into the last one is done with
			if (fKeyboard->Lock()) {
				fKeyboardView->Reset();
				fKeyboard->Unlock();
			}
			_SetKeyboard(text);
			if (text)
				_QueryKeyboard(team);
			break;
		}

		case BMobileKit::B_MOBILE_KEYBOARD_SHOW:
		{
			// Mobile Kit's ShowKeyboard()/HideKeyboard(), from the
			// application in front only
			const TrackedWindow* front = fTracker.Front();
			if (front == NULL
				|| front->team != message->ReturnAddress().Team())
				break;
			bool show = message->GetBool("show", true);
			_SetKeyboard(show);
			if (show)
				_QueryKeyboard(front->team);
			break;
		}

		case BPrivate::kMsgTabletSettingsChanged:
			fSentOrientationMask = 0;
			_ApplyOrientation();
			break;

		case BMobileKit::B_MOBILE_ORIENTATIONS:
		{
			BMessenger window;
			if (message->FindMessenger("window", &window) != B_OK
				|| window.Team() != message->ReturnAddress().Team())
				break;
			uint32 mask = message->GetUInt32("orientations", 15) & 15;
			auto end = std::remove_if(fOrientationRequests.begin(), fOrientationRequests.end(),
				[&](const auto& item) { return item.first == window; });
			fOrientationRequests.erase(end, fOrientationRequests.end());
			if (mask != 0 && mask != 15)
				fOrientationRequests.emplace_back(window, mask);
			_ApplyOrientation();
			break;
		}

		case BMobileKit::B_MOBILE_STATUS_BAR:
		{
			BMessenger window;
			if (message->FindMessenger("window", &window) != B_OK
				|| window.Team() != message->ReturnAddress().Team())
				break;
			StatusRequest request = { window,
				message->GetInt32("style", 0),
				message->GetBool("hidden", false) };
			bool found = false;
			for (StatusRequest& known : fStatusRequests) {
				if (known.window == window) {
					known = request;
					found = true;
				}
			}
			if (!found)
				fStatusRequests.push_back(request);
			_ApplyFrontChrome();
			break;
		}

		case BMobileKit::B_MOBILE_NETWORK_ACTIVITY:
		{
			team_id team = message->ReturnAddress().Team();
			auto at = std::find(fNetworkTeams.begin(), fNetworkTeams.end(),
				team);
			if (message->GetBool("active", false)) {
				if (at == fNetworkTeams.end())
					fNetworkTeams.push_back(team);
			} else if (at != fNetworkTeams.end())
				fNetworkTeams.erase(at);
			if (fStatusBar->Lock()) {
				fStatusView->SetNetworkActivity(!fNetworkTeams.empty());
				fStatusBar->Unlock();
			}
			break;
		}

		case kMobileNotification:
		{
			BMessenger server(kNotificationServerSignature);
			if (!fStarted || !server.IsValid()
				|| server.Team() != message->ReturnAddress().Team()) {
				message->SendReply(B_MESSAGE_NOT_UNDERSTOOD);
				break;
			}
			// Acknowledge before drawing. Older shells leave delivery to
			// the notification server's desktop window.
			if (message->SendReply(kMobileNotification) != B_OK)
				break;
			fNotices.CommitDismissal();
			const NotificationEntry& notice = fNotices.Add(*message);
			_RefreshNotices();
			if (fBannerSerial >= 0 && fNotices.Find(fBannerSerial) == NULL)
				_HideBanner();
			if (message->GetBool("show_banner", true) && !_OverlayShown()
				&& fBannerWindow->Lock()) {
				fBanner->SetNotice(notice);
				fBannerSerial = notice.serial;
				bigtime_t timeout = message->GetInt64("timeout", 10000000);
				fBannerEnds = timeout == B_INFINITE_TIMEOUT ? B_INFINITE_TIMEOUT
					: system_time() + std::clamp<bigtime_t>(timeout, 1000000, 60000000);
				if (fBannerWindow->IsHidden())
					fBannerWindow->Show();
				fBannerWindow->Unlock();
			}
			break;
		}

		case kDismissNotice:
		case kRestoreNotice:
		case kResizeNotice:
		{
			if (message->IsSourceRemote())
				break;
			int64 serial = message->GetInt64("serial", -1);
			const NotificationEntry* notice = fNotices.Find(serial);
			if (notice == NULL)
				break;
			if (message->what == kResizeNotice) {
				if (serial == fBannerSerial && fBannerEnds != B_INFINITE_TIMEOUT)
					fBannerEnds = system_time() + 20000000;
				break;
			}
			if (message->what == kRestoreNotice) {
				if (fNotices.Pending() != serial || fBannerSerial != serial)
					break;
				fNotices.Defer(-1);
				_HideBanner();
			} else {
				if (fNotices.Pending() >= 0)
					break;
				if (fDrawerWindow->Lock()) {
					if (!fDrawerWindow->IsHidden())
						fDrawer->Dismiss();
					fDrawerWindow->Unlock();
				}
				if (!fBannerWindow->Lock())
					break;
				fNotices.Defer(serial);
				fBanner->SetNotice(*notice, true);
				fBannerSerial = serial;
				fBannerEnds = system_time() + 6000000;
				if (fBannerWindow->IsHidden())
					fBannerWindow->Show();
				fBannerWindow->Unlock();
			}
			_RefreshNotices();
			break;
		}

		case kClearNotices:
			if (message->IsSourceRemote())
				break;
			fNotices.Clear(true);
			_HideBanner();
			_RefreshNotices();
			break;

		case kOpenNotice:
		case kChooseNotice:
		{
			if (message->IsSourceRemote())
				break;
			int64 serial = message->GetInt64("serial", -1);
			const NotificationEntry* notice = fNotices.Find(serial);
			if (notice == NULL)
				break;
			if (message->what == kOpenNotice && notice->archive.HasString("_buttons")) {
				BPopUpMenu* menu = new BPopUpMenu("Notification actions", false, false);
				BFont font(be_plain_font);
				font.SetSize(std::max(font.Size(), BMobileKit::TargetSize() * 0.6f));
				menu->SetFont(&font);
				const char* label = "Open";
				int32 button = 0;
				do {
					BMessage* action = new BMessage(kChooseNotice);
					action->AddInt64("serial", serial);
					action->AddInt32("button", button++);
					menu->AddItem(new BMenuItem(label, action));
				} while (notice->archive.FindString("_buttons", button - 1, &label) == B_OK);
				menu->SetTargetForItems(be_app_messenger);
				menu->SetAsyncAutoDestruct(true);
				menu->Go(message->GetPoint("where", fScreen.LeftTop()), true, true, true);
				break;
			}
			_HideOverlays(true);
			if (serial == fBannerSerial)
				_HideBanner();
			fNotices.Remove(serial, message->GetInt32("button", 0), true);
			_RefreshNotices();
			break;
		}

		case BMobileKit::B_MOBILE_BADGE:
		{
			// only for the sender itself
			const char* signature = message->GetString("signature", "");
			app_info info;
			if (be_roster->GetRunningAppInfo(message->ReturnAddress().Team(),
					&info) != B_OK
				|| strcasecmp(info.signature, signature) != 0)
				break;
			BString key(signature);
			key.ToLower();
			BString badge(message->GetString("badge", ""));
			fExplicitBadges[key] = badge;
			_SetBadge(key, badge);
			break;
		}

		case kMsgScrollToTop:
		{
			const TrackedWindow* front = fTracker.Front();
			if (front != NULL && !_OverlayShown()) {
				BMessage top(BMobileKit::B_MOBILE_SCROLL_TO_TOP);
				front->messenger.SendMessage(&top, (BHandler*)NULL, 50000);
			} else
				PostMessage(kMsgShowDrawer);
			break;
		}

		case kMsgKeyboardResized:
			if (fKeyboardShown)
				_NotifyKeyboard();
			_UpdateWorkArea();
			_UpdateHoldArea();
			break;

		case kMsgTakeScreenshot:
		{
			// Wait for the drawer to slide away first.
			BMessage now(kMsgScreenshotNow);
			BMessageRunner::StartSending(be_app_messenger, &now, 500000, 1);
			break;
		}

		case kMsgScreenshotNow:
			system("/bin/screenshot --silent &");
			break;

		default:
			BApplication::MessageReceived(message);
	}
}


/*!	Puts the shell's windows where they belong on the screen as it is now. */
void
ShellApp::_SetBadge(const BString& signature, const BString& badge)
{
	if (fTasksWindow->Lock()) {
		fTasks->SetBadge(signature.String(), badge.String());
		fTasksWindow->Unlock();
	}
	if (fHome->Lock()) {
		if (AppEntry* app = fApps.FindBySignature(signature.String())) {
			app->badge = badge;
			fHome->View()->Invalidate();
		}
		fHome->Unlock();
	}
}


void
ShellApp::_RefreshNotices()
{
	auto counts = fNotices.Counts();
	for (const auto& entry : fNoticeCounts) {
		if (counts.find(entry.first) == counts.end() && !fExplicitBadges.count(entry.first))
			_SetBadge(entry.first, "");
	}
	for (const auto& entry : counts) {
		if (!fExplicitBadges.count(entry.first) && fNoticeCounts[entry.first] != entry.second) {
			BString badge;
			badge << entry.second;
			_SetBadge(entry.first, badge);
		}
	}
	fNoticeCounts.swap(counts);
	if (fDrawerWindow->Lock()) {
		fDrawer->SetNotifications(fNotices.Rows());
		fDrawerWindow->Unlock();
	}
}


void
ShellApp::_HideBanner()
{
	fNotices.CommitDismissal();
	if (fBannerWindow->Lock()) {
		if (!fBannerWindow->IsHidden())
			fBannerWindow->Hide();
		fBannerSerial = -1;
		fBannerWindow->Unlock();
	}
}


void
ShellApp::_UpdateWindows()
{
	if (fTracker.Update(BMessenger(fHome)) && fTasksWindow->Lock()) {
		const TrackedWindow* front = fTracker.Front();
		fTasks->Update(fTracker.Windows(), front != NULL ? front->token : -1);
		fTasksWindow->Unlock();
	}

	// A window that took the keyboard before the shell knew it, or another
	// window in front with the keyboard up: the layout is for the field of
	// the window in front, and it learns that the keyboard is shown.
	const TrackedWindow* front = fTracker.Front();
	if (fKeyboardShown && front != NULL
		&& front->messenger != fKeyboardTarget) {
		_QueryKeyboard(front->team);
		_NotifyKeyboard();
	}
}


void
ShellApp::_LayoutWindows()
{
	fScreen = BScreen().Frame();

	struct { BWindow* window; BRect frame; } placed[6];
	BRect frame = fScreen;
	frame.bottom = frame.top + Theme::StatusBarHeight() - 1;
	placed[0] = { fStatusBar, frame };

	frame = fScreen;
	frame.top = frame.bottom - Theme::NavBarHeight() + 1;
	placed[1] = { fNavBar, frame };

	// The keyboard keeps the height its layout gave it.
	float keyboardHeight = Theme::KeyboardHeight();
	if (fKeyboard->Lock()) {
		if (fKeyboard->Frame().Height() + 1 > keyboardHeight)
			keyboardHeight = fKeyboard->Frame().Height() + 1;
		fKeyboard->Unlock();
	}
	frame.bottom = frame.top - 1;
	frame.top = frame.bottom - keyboardHeight + 1;
	placed[2] = { fKeyboard, frame };

	// The overlays sit below the status bar and above the navigation panel,
	// so both stay usable while one is open.
	frame = fScreen;
	frame.top += Theme::StatusBarHeight();
	frame.bottom -= Theme::NavBarHeight();
	placed[3] = { fDrawerWindow, frame };
	BRect cards = frame;
	cards.bottom -= Theme::LauncherHeight();
	placed[4] = { fTasksWindow, cards };
	float width = std::min(frame.Width(), Theme::S(672));
	frame.left += floorf((frame.Width() - width) / 2);
	frame.right = frame.left + width;
	frame.bottom = frame.top + Theme::S(68) - 1;
	placed[5] = { fBannerWindow, frame };

	for (auto& place : placed) {
		if (!place.window->Lock())
			continue;
		place.window->MoveTo(place.frame.LeftTop());
		place.window->ResizeTo(place.frame.Width(),
			place.window == fBannerWindow ? fBanner->Height(place.frame.Width())
				: place.frame.Height());
		place.window->Unlock();
	}

	if (fHome->Lock()) {
		fHome->MoveTo(fScreen.LeftTop());
		fHome->ResizeTo(fScreen.Width(), fScreen.Height());
		fHome->Unlock();
	}
}


/*!	Asks the focused window of \a team what keyboard its text view wants
	(Mobile Kit's keyboard traits) and sets the keyboard up for it. A window
	that does not know the question gets the plain keyboard.
*/
void
ShellApp::_QueryKeyboard(team_id team)
{
	const TrackedWindow* front = fTracker.Front();
	BMessage reply;
	bool answered = false;
	BMessenger target;
	if (front != NULL && front->team == team) {
		target = front->messenger;
		BMessage query(BMobileKit::B_MOBILE_KEYBOARD_QUERY);
		answered = target.SendMessage(&query, &reply, 50000, 150000) == B_OK
			&& reply.what == B_REPLY && reply.HasInt32("type");
	}
	if (fKeyboard->Lock()) {
		fKeyboardView->SetTraits(answered ? &reply : NULL, target);
		fKeyboard->Unlock();
	}
	fKeyboardTarget = front != NULL ? front->messenger : BMessenger();
}


/*!	The status bar as the window in front wants it (Mobile Kit's
	SetStatusBarStyle() and SetFullScreen()).
*/
void
ShellApp::_ApplyFrontChrome()
{
	const TrackedWindow* front = fTracker.Front();
	int32 style = 0;
	bool hidden = false;
	if (front != NULL) {
		for (const StatusRequest& request : fStatusRequests) {
			if (request.window == front->messenger) {
				style = request.style;
				hidden = request.hidden;
			}
		}
	}
	if (fStatusBar->Lock()) {
		fStatusView->SetStyle(style);
		if (hidden && !fStatusBar->IsHidden())
			fStatusBar->Hide();
		else if (!hidden && fStatusBar->IsHidden())
			fStatusBar->Show();
		fStatusBar->Unlock();
	}
	if (hidden != fStatusHidden) {
		fStatusHidden = hidden;
		_UpdateWorkArea();
		_UpdateHoldArea();
	}
}


void
ShellApp::_ApplyOrientation()
{
	uint32 mask = BMobileKit::B_ORIENTATION_ALL;
	const TrackedWindow* front = fTracker.Front();
	if (front != NULL) {
		for (const auto& item : fOrientationRequests) {
			if (item.first == front->messenger)
				mask = item.second;
		}
	}
	BMessenger server(TABLET_SERVER_SIGNATURE);
	if (server.Team() == fOrientationServer && mask == fSentOrientationMask)
		return;
	BMessage policy(BPrivate::kMsgTabletOrientationMask);
	policy.AddUInt32("mask", mask);
	if (!server.IsValid()) {
		// MobileShell also runs on machines without a hinge service.
		TabletModeSettings settings;
		settings.Load();
		BScreen screen;
		int32 current = screen.Rotation();
		int32 desired = settings.lockedRotation;
		if (desired < 0)
			desired = fManualBaseRotation >= 0 ? fManualBaseRotation : current;
		BRect frame = screen.Frame();
		int32 angle = BPrivate::AllowedPanelRotation(desired, current,
			frame.Height() > frame.Width(), mask);
		if (angle != current) {
			BMessage request;
			request.AddInt32("rotation", angle);
			if (BPrivate::set_display_layout(request) != B_OK)
				return;
			if (fManualBaseRotation < 0)
				fManualBaseRotation = current;
		}
		if (mask == BMobileKit::B_ORIENTATION_ALL && settings.lockedRotation < 0)
			fManualBaseRotation = -1;
		fSentOrientationMask = mask;
		fOrientationServer = -1;
	} else if (server.SendMessage(&policy, (BHandler*)NULL, 0) == B_OK) {
		fSentOrientationMask = mask;
		fOrientationServer = server.Team();
	}
}


void
ShellApp::_PruneMobileRequests()
{
	auto end = std::remove_if(fOrientationRequests.begin(), fOrientationRequests.end(),
		[](const auto& item) { return !item.first.IsValid(); });
	fOrientationRequests.erase(end, fOrientationRequests.end());
	for (size_t i = fStatusRequests.size(); i-- > 0;) {
		if (!fStatusRequests[i].window.IsValid())
			fStatusRequests.erase(fStatusRequests.begin() + i);
	}
	bool changed = false;
	for (size_t i = fNetworkTeams.size(); i-- > 0;) {
		app_info info;
		if (be_roster->GetRunningAppInfo(fNetworkTeams[i], &info) != B_OK) {
			fNetworkTeams.erase(fNetworkTeams.begin() + i);
			changed = true;
		}
	}
	if (changed && fStatusBar->Lock()) {
		fStatusView->SetNetworkActivity(!fNetworkTeams.empty());
		fStatusBar->Unlock();
	}
}


void
ShellApp::_SetKeyboard(bool show)
{
	bool changed = show != fKeyboardShown;
	if (fKeyboard->Lock()) {
		if (show && fKeyboard->IsHidden())
			fKeyboard->Show();
		else if (!show && !fKeyboard->IsHidden()) {
			fKeyboardView->Reset();
			fKeyboard->Hide();
		}
		fKeyboard->Unlock();
	}
	fKeyboardShown = show;
	if (fDrawerWindow->Lock()) {
		fDrawer->SetKeyboardShown(show);
		fDrawerWindow->Unlock();
	}
	_UpdateWorkArea();
	_UpdateHoldArea();

	if (changed)
		_NotifyKeyboard();
}


void
ShellApp::_NotifyKeyboard()
{
	bool show = fKeyboardShown;
	const TrackedWindow* front = fTracker.Front();
	if (front != NULL) {
		BMessage notice(BMobileKit::B_MOBILE_KEYBOARD_CHANGED);
		BRect frame;
		if (show && fKeyboard->Lock()) {
			frame = fKeyboard->Frame();
			fKeyboard->Unlock();
		}
		notice.AddRect("frame", frame);
		notice.AddBool("visible", show);
		front->messenger.SendMessage(&notice, (BHandler*)NULL, 50000);
	}
}


void
ShellApp::_UpdateWorkArea()
{
	BRect area = fScreen;
	if (!fStatusHidden)
		area.top += Theme::StatusBarHeight();
	area.bottom -= Theme::NavBarHeight();
	if (fKeyboard->Lock()) {
		// as tall as its layout makes it
		if (!fKeyboard->IsHidden())
			area.bottom -= fKeyboard->Frame().Height() + 1;
		fKeyboard->Unlock();
	}
	fTracker.SetWorkArea(area);
}


/*!	Tells the touch filter where fingers scroll and select: on the
	applications' windows, while one is up and nothing of the shell's covers
	them. A long press selects text, but in Tracker, whose windows are of
	icons: there it is the secondary click.
*/
void
ShellApp::_UpdateHoldArea()
{
	mobile_hold_area area = {};
	const TrackedWindow* front = fTracker.Front();
	if (front != NULL && !_OverlayShown()) {
		BRect work = fTracker.WorkArea();
		area.enabled = 1;
		area.left = work.left;
		area.top = work.top;
		area.right = work.right;
		area.bottom = work.bottom;
		area.flags = kTouchScroll;
		if (fGestures)
			area.flags |= kTouchEdgeBack;
		app_info info;
		if (be_roster->GetRunningAppInfo(front->team, &info) != B_OK
			|| strcmp(info.signature, kTrackerSignature) != 0) {
			area.flags |= kTouchSelect;
		}
	}
	if (memcmp(&area, &fHoldArea, sizeof(area)) != 0) {
		_SendHoldArea(area);
		// a new area forgets the direct rectangles
		fDirectSent = false;
	}
	if (area.enabled == 0)
		return;

	// The front window's canvases, where a finger is a mouse.
	mobile_direct_areas direct = {};
	BRect visible = front->frame & fTracker.WorkArea();
	for (const DirectView& view : fDirectViews) {
		if (direct.count == kMaxDirectAreas)
			break;
		if (view.window != front->messenger)
			continue;
		BRect rect = view.rect & visible;
		if (!rect.IsValid())
			continue;
		direct.rects[direct.count][0] = rect.left;
		direct.rects[direct.count][1] = rect.top;
		direct.rects[direct.count][2] = rect.right;
		direct.rects[direct.count][3] = rect.bottom;
		direct.count++;
	}
	if (fDirectSent && memcmp(&direct, &fDirectAreas, sizeof(direct)) == 0)
		return;
	port_id port = find_port(MOBILE_TOUCH_PORT);
	if (port >= 0 && write_port_etc(port, kMobileDirectAreas, &direct,
			sizeof(direct), B_RELATIVE_TIMEOUT, 0) == B_OK) {
		fDirectAreas = direct;
		fDirectSent = true;
	}
}


/*!	An application says where in a window of its a finger is to be a mouse
	(Mobile Kit's SetDirectTouch()), or no longer is.
*/
void
ShellApp::_SetDirectTouch(BMessage* message)
{
	BMessenger window;
	int64 id;
	if (message->FindMessenger("window", &window) != B_OK
		|| window.Team() != message->ReturnAddress().Team()
		|| message->FindInt64("id", &id) != B_OK) {
		return;
	}
	BRect rect = message->GetRect("rect", BRect());
	bool direct = message->GetBool("direct", false) && rect.IsValid();

	for (size_t i = 0; i < fDirectViews.size(); i++) {
		DirectView& view = fDirectViews[i];
		if (view.window != window || view.id != id)
			continue;
		if (direct)
			view.rect = rect;
		else
			fDirectViews.erase(fDirectViews.begin() + i);
		return;
	}
	// Plenty for any window; this only keeps a confused one in bounds.
	if (direct && fDirectViews.size() < 256) {
		DirectView view = { window, id, rect };
		fDirectViews.push_back(view);
	}
}


/*!	Forgets the canvases of windows that are gone. */
void
ShellApp::_PruneDirectTouch()
{
	for (size_t i = 0; i < fDirectViews.size();) {
		if (fDirectViews[i].window.IsValid())
			i++;
		else
			fDirectViews.erase(fDirectViews.begin() + i);
	}
}


void
ShellApp::_SendHoldArea(const mobile_hold_area& area)
{
	port_id port = find_port(MOBILE_TOUCH_PORT);
	if (port < 0)
		return;
	// The filter reads its port at a press: a full port means it has not
	// seen one since, and the newest word is what counts. Try again later.
	if (write_port_etc(port, kMobileHoldArea, &area, sizeof(area),
			B_RELATIVE_TIMEOUT, 0) == B_OK) {
		fHoldArea = area;
	}
}


/*!	Says hello to the keyboard add-on: who to tell about the focus, and
	whose keys to type. Said again now and then, in case it forgot.
*/
void
ShellApp::_HelloKeyboard()
{
	port_id port = find_port(MOBILE_KEYBOARD_PORT);
	if (port < 0)
		return;

	BMessage hello(kMobileHello);
	hello.AddMessenger("shell", be_app_messenger);
	char buffer[512];
	ssize_t size = hello.FlattenedSize();
	if (size > (ssize_t)sizeof(buffer)
		|| hello.Flatten(buffer, size) != B_OK) {
		return;
	}
	write_port_etc(port, kMobileHello, buffer, size, B_RELATIVE_TIMEOUT,
		100000);
}


void
ShellApp::_Launch(entry_ref ref)
{
	if (!BMobileKit::SupportsMobileView(ref))
		return;

	// Prefer the running window even for multiple-launch applications,
	// which may hand a second launch back to the original team.
	team_id team = be_roster->TeamFor(&ref);
	if (team < 0) {
		if (be_roster->Launch(&ref) != B_ALREADY_RUNNING)
			return;
		team = be_roster->TeamFor(&ref);
		if (team < 0)
			return;
	}
	_UpdateWindows();
	for (const TrackedWindow& window : fTracker.Windows()) {
		if (window.team == team) {
			fTracker.Activate(window.token);
			return;
		}
	}

	app_info info;
	if (be_roster->GetRunningAppInfo(team, &info) == B_OK
		&& strcmp(info.signature, kTrackerSignature) == 0) {
		// Tracker runs for the desktop, which the shell hides: Home, in a
		// folder window
		BPath home;
		entry_ref homeRef;
		if (find_directory(B_USER_DIRECTORY, &home) == B_OK
			&& get_ref_for_path(home.Path(), &homeRef) == B_OK) {
			BMessage open(B_REFS_RECEIVED);
			open.AddRef("refs", &homeRef);
			BMessenger(kTrackerSignature, team).SendMessage(&open);
			return;
		}
	}
	be_roster->ActivateApp(team);
}


void
ShellApp::_HideOverlays(bool now)
{
	if (fDrawerWindow->Lock()) {
		if (!fDrawerWindow->IsHidden() && now)
			fDrawer->Dismiss();
		else if (!fDrawerWindow->IsHidden())
			fDrawer->Close();
		fDrawerWindow->Unlock();
	}
	if (fTasksWindow->Lock()) {
		if (!fTasksWindow->IsHidden() && now)
			fTasks->Dismiss();
		else if (!fTasksWindow->IsHidden())
			fTasks->Close();
		fTasksWindow->Unlock();
	}
}


void
ShellApp::_DismissEditMenu()
{
	if (fEditMenu != NULL)
		fEditMenu->Dismiss();
	if (fLoupe != NULL)
		fLoupe->Dismiss();
}


bool
ShellApp::_OverlayShown()
{
	bool shown = false;
	BWindow* windows[] = { fDrawerWindow, fTasksWindow };
	for (BWindow* window : windows) {
		if (window->Lock()) {
			shown = shown || !window->IsHidden();
			window->Unlock();
		}
	}
	return shown;
}


int
main()
{
	ShellApp app;
	app.Run();
	return 0;
}
