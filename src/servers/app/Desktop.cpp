/*
 * Copyright 2001-2020, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Adrian Oanca, adioanca@cotty.iren.ro
 *		Stephan Aßmus, superstippi@gmx.de
 *		Axel Dörfler, axeld@pinc-software.de
 *		Andrej Spielmann, andrej.spielmann@seh.ox.ac.uk
 *		Brecht Machiels, brecht@mos6581.org
 *		Clemens Zeidler, haiku@clemens-zeidler.de
 *		Ingo Weinhold, ingo_weinhold@gmx.de
 *		Joseph Groover, looncraz@looncraz.net
 *		Tri-Edge AI
 *		Jacob Secunda, secundja@gmail.com
 */


/*!	Class used to encapsulate desktop management */


#include "Desktop.h"

#include <algorithm>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <vector>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include <typeinfo>
#include <vector>

#include <Debug.h>
#include <debugger.h>
#include <DirectWindow.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <Message.h>
#include <MessageFilter.h>
#include <Path.h>
#include <PthreadMutexLocker.h>
#include <Region.h>
#include <Roster.h>
#include <usb/USB_hid.h>

#include <AutoLocker.h>
#include <DeskbarPrivate.h>
#include <PrivateScreen.h>
#include <ServerProtocol.h>
#include <ServerReadOnlyMemory.h>
#include <UITheme.h>
#include <ViewPrivate.h>
#include <WindowInfo.h>
#include <driver_settings.h>
#include <syscalls.h>

#include "AppServer.h"
#include "ClickTarget.h"
#include "Compositor.h"
#include "CompositorScale.h"
#include "DecorManager.h"
#include "DelayedMessage.h"
#include "DesktopSettingsPrivate.h"
#include "DrawingEngine.h"
#include "GlobalFontManager.h"
#include "GlobalSubpixelSettings.h"
#include "HWInterface.h"
#include "InputManager.h"
#include "Screen.h"
#include "ScreenManager.h"
#include "ServerApp.h"
#include "ServerConfig.h"
#include "ServerCursor.h"
#include "ServerWindow.h"
#include "SystemPalette.h"
#include "WindowPrivate.h"
#include "Window.h"
#include "Workspace.h"
#include "WorkspacesView.h"

#if TEST_MODE
#	include "EventStream.h"
#endif


/*!	Whether the laptop's lid is closed right now. power_daemon reports the
	changes (see SetLidClosed()); this is for the start, so that a laptop
	booted closed on a dock does not light its panel first. */
static bool
lid_is_closed()
{
	int fd = open("/dev/power/acpi_lid/0", O_RDONLY);
	if (fd < 0)
		return false;
	uint8 status = 1;
	bool closed = read(fd, &status, 1) == 1 && status == 0;
	close(fd);
	return closed;
}


// Sheets: how dark the parent gets (of 256), how long the slide takes, and
// how long a step waits for the sheet's client to draw what the last one
// uncovered.
static const uint32 kSheetDim = 166;
static const bigtime_t kSheetOpenDuration = 250000;
static const bigtime_t kSheetCloseDuration = 200000;
static const bigtime_t kSheetFrameTime = 16667;
static const bigtime_t kSheetClientWait = 60000;
static const bigtime_t kSheetClientPoll = 3000;


static const int32 kRetryWindowBuffers = 'rWbf';
static const int32 kMoveWindow = 'mvWn';


//#define DEBUG_DESKTOP
#ifdef DEBUG_DESKTOP
#	define STRACE(a) printf a
#else
#	define STRACE(a) ;
#endif


static inline float
square_vector_length(float x, float y)
{
	return x * x + y * y;
}


static inline float
square_distance(const BPoint& a, const BPoint& b)
{
	return square_vector_length(a.x - b.x, a.y - b.y);
}


class KeyboardFilter : public EventFilter {
	public:
		KeyboardFilter(Desktop* desktop);

		virtual filter_result Filter(BMessage* message, EventTarget** _target,
			int32* _viewToken, BMessage* latestMouseMoved);
		virtual void RemoveTarget(EventTarget* target);

	private:
		void _UpdateFocus(int32 key, uint32 modifiers, EventTarget** _target);

		Desktop*		fDesktop;
		EventTarget*	fLastFocus;
		bigtime_t		fTimestamp;
		bool			fOverviewKeyDown = false;
		bool			fDesktopKeyDown = false;
};


class MouseFilter : public EventFilter {
public:
	MouseFilter(Desktop* desktop);

	virtual filter_result Filter(BMessage* message, EventTarget** _target,
		int32* _viewToken, BMessage* latestMouseMoved);

private:
	bool		_TryHover(BPoint where, int32 modifiers, EventTarget** _target,
					int32* _viewToken);
	void		_SetHistoryArea(Window* window, BPoint where,
					EventTarget* target, int32 viewToken);

private:
	Desktop*	fDesktop;
	EventTarget* fHistoryTarget;
	int32		fHistoryViewToken;
	IntRect		fHistoryArea;
	int32		fLastClickButtons;
	int32		fLastClickModifiers;
	int32		fResetClickCount;
	BPoint		fLastClickPoint;
	ClickTarget	fLastClickTarget;
};


//	#pragma mark -


KeyboardFilter::KeyboardFilter(Desktop* desktop)
	:
	fDesktop(desktop),
	fLastFocus(NULL),
	fTimestamp(0)
{
}


void
KeyboardFilter::_UpdateFocus(int32 key, uint32 modifiers, EventTarget** _target)
{
	if (!fDesktop->LockSingleWindow())
		return;

	EventTarget* focus = fDesktop->KeyboardEventTarget();

#if 0
	bigtime_t now = system_time();

	// TODO: this is a try to not steal focus from the current window
	//	in case you enter some text and a window pops up you haven't
	//	triggered yourself (like a pop-up window in your browser while
	//	you're typing a password in another window) - maybe this should
	//	be done differently, though (using something like B_LOCK_WINDOW_FOCUS)
	//	(at least B_WINDOW_ACTIVATED must be postponed)

	if (fLastFocus == NULL
		|| (focus != fLastFocus && now - fTimestamp > 100000)) {
		// if the time span between the key presses is very short
		// we keep our previous focus alive - this is safe even
		// if the target doesn't exist anymore, as we don't reset
		// it, and the event focus passed in is always valid (or NULL)
		*_target = focus;
		fLastFocus = focus;
	}
#endif
	*_target = focus;
	fLastFocus = focus;

	fDesktop->UnlockSingleWindow();

#if 0
	// we always allow to switch focus after the enter key has pressed
	if (key == B_ENTER || modifiers == B_COMMAND_KEY
		|| modifiers == B_CONTROL_KEY || modifiers == B_OPTION_KEY)
		fTimestamp = 0;
	else
		fTimestamp = now;
#endif
}


filter_result
KeyboardFilter::Filter(BMessage* message, EventTarget** _target,
	int32* /*_viewToken*/, BMessage* /*latestMouseMoved*/)
{
	int32 key = 0;
	int32 modifiers = 0;

	message->FindInt32("key", &key);
	message->FindInt32("modifiers", &modifiers);

	if ((message->what == B_KEY_DOWN || message->what == B_UNMAPPED_KEY_DOWN)) {
		// Check for safe video mode (shift + cmd + ctrl + escape)
		if (key == 0x01 && (modifiers & B_COMMAND_KEY) != 0
			&& (modifiers & B_CONTROL_KEY) != 0
			&& (modifiers & B_SHIFT_KEY) != 0) {
			system("screenmode --fall-back &");
			return B_SKIP_MESSAGE;
		}
	}

	Compositor* compositor = fDesktop->GetCompositor();
	const int32 showWindows = (B_HID_USAGE_PAGE_CONSUMER << 16)
		| B_HID_UID_CON_AC_DESKTOP_SHOW_ALL_WINDOWS;
	bool mediaKey = key == showWindows;
	bool down = message->what == B_KEY_DOWN || message->what == B_UNMAPPED_KEY_DOWN;
	// Unmapped HID keys have no be:key_repeat field. Consume the release
	// and any repeats of a press that actually toggled Overview.
	if (mediaKey && fOverviewKeyDown) {
		if (message->what == B_KEY_UP || message->what == B_UNMAPPED_KEY_UP)
			fOverviewKeyDown = false;
		return B_SKIP_MESSAGE;
	}
	int32 shortcut = modifiers & (B_COMMAND_KEY | B_CONTROL_KEY | B_OPTION_KEY);
	if (compositor && key == B_F11_KEY && fDesktopKeyDown) {
		if (message->what == B_KEY_UP || message->what == B_UNMAPPED_KEY_UP)
			fDesktopKeyDown = false;
		return B_SKIP_MESSAGE;
	}
	bool reveal = key == B_F11_KEY && shortcut == B_CONTROL_KEY && !(modifiers & B_SHIFT_KEY);
	if (compositor && down && (reveal || key == 0x01) && fDesktop->LockAllWindows()) {
		bool consumed = (reveal || compositor->DesktopShown()) && compositor->ToggleDesktop();
		fDesktop->UnlockAllWindows();
		if (consumed) {
			fDesktopKeyDown = reveal;
			return B_SKIP_MESSAGE;
		}
	}
	bool toggle = down && ((key == B_F9_KEY && shortcut == B_CONTROL_KEY)
		|| (mediaKey && shortcut == 0));
	if (compositor && (toggle || compositor->Overview().Active())
		&& fDesktop->LockAllWindows()) {
		if (toggle)
			compositor->EndDesktop();
		bool consumed = compositor->Overview().Key(fDesktop, message, key, modifiers, toggle);
		fDesktop->UnlockAllWindows();
		if (consumed) {
			if (toggle && mediaKey)
				fOverviewKeyDown = true;
			return B_SKIP_MESSAGE;
		}
	}

	if (message->what == B_KEY_DOWN || message->what == B_UNMAPPED_KEY_DOWN) {
		bool takeWindow = (modifiers & B_SHIFT_KEY) != 0
			|| fDesktop->MouseEventWindow() != NULL;
		if (key >= B_F1_KEY && key <= B_F12_KEY) {
			// workspace change

#if !TEST_MODE
			if ((modifiers & (B_COMMAND_KEY | B_CONTROL_KEY | B_OPTION_KEY))
					== B_COMMAND_KEY)
#else
			if ((modifiers & B_CONTROL_KEY) != 0)
#endif
			{
				STRACE(("Set Workspace %" B_PRId32 "\n", key - 1));

				fDesktop->SetWorkspaceAsync(key - B_F1_KEY, takeWindow);
				return B_SKIP_MESSAGE;
			}
		} else if (key == 0x11
			&& (modifiers & (B_COMMAND_KEY | B_CONTROL_KEY | B_OPTION_KEY))
					== B_COMMAND_KEY) {
			// switch to previous workspace (command + `)
			fDesktop->SetWorkspaceAsync(-1, takeWindow);
			return B_SKIP_MESSAGE;
		}
	}

	if (message->what == B_KEY_DOWN
		|| message->what == B_MODIFIERS_CHANGED
		|| message->what == B_UNMAPPED_KEY_DOWN
		|| message->what == B_INPUT_METHOD_EVENT)
		_UpdateFocus(key, modifiers, _target);

	return fDesktop->KeyEvent(message->what, key, modifiers);
}


void
KeyboardFilter::RemoveTarget(EventTarget* target)
{
	if (target == fLastFocus)
		fLastFocus = NULL;
}


//	#pragma mark -


MouseFilter::MouseFilter(Desktop* desktop)
	:
	fDesktop(desktop),
	fHistoryTarget(NULL),
	fHistoryViewToken(B_NULL_TOKEN),
	fLastClickButtons(0),
	fLastClickModifiers(0),
	fResetClickCount(0),
	fLastClickPoint(),
	fLastClickTarget()
{
}


/*!	Remembers where the mouse can go without that another view gets its events,
	as long as no window or view changes. All windows are locked.
*/
void
MouseFilter::_SetHistoryArea(Window* window, BPoint where, EventTarget* target,
	int32 viewToken)
{
	IntRect area(window->Frame());
	if (fDesktop->MouseEventWindow() != window) {
		// only where the window is on top (windows with a shape, and what the
		// compositor shows otherwise, are not worth the trouble)
		if (fDesktop->GetCompositor() != NULL)
			return;
		const BRegion& content = window->VisibleContentRegion();
		const IntPoint point(where);
		bool found = false;
		const int32 count = content.CountRects();
		for (int32 i = 0; i < count && !found; i++) {
			const IntRect rect(content.RectAt(i));
			if (rect.Contains(point)) {
				area = rect;
				found = true;
			}
		}
		if (!found)
			return;
	}

	View* view = window->ViewAt(where, &area);
	if (view == NULL || view->Token() != viewToken)
		return;

	fHistoryArea = area;
	fHistoryViewToken = viewToken;
	fHistoryTarget = target;
}


// With the desktop read-locked, handle the common case where the view,
// cursor and focus all stay the same. The write-locked path handles every
// transition, including moves over the decorator and mouse capture.
bool
MouseFilter::_TryHover(BPoint where, int32 modifiers, EventTarget** _target,
	int32* _viewToken)
{
	Desktop& desktop = *fDesktop;
	if (desktop.fMouseEventWindow != NULL || desktop.fLockedFocusWindow != NULL
		|| desktop.fWindowDrags != 0 || desktop.fLastMouseButtons != 0
		|| desktop.fViewUnderMouse == B_NULL_TOKEN
		|| desktop.fSettings->FocusFollowsMouse()) {
		return false;
	}

	// Stack & Tile has empty MouseMoved() and MouseEvent() hooks. Other
	// listeners may need to make changes under the write lock.
	const DesktopListenerDLList& listeners = desktop.GetDesktopListenerList();
	if (listeners.First() != &desktop.fStackAndTile
		|| listeners.GetNext(&desktop.fStackAndTile) != NULL) {
		return false;
	}

	Compositor* compositor = desktop.GetCompositor();
	if (compositor != NULL && (compositor->Overview().Active()
		|| compositor->DesktopShown())) {
		return false;
	}

	// Don't sample the pixels of other windows while they can be drawing.
	// If another window could cover the point, do a full hit test instead.
	Window* window = desktop.CurrentWindows().LastWindow();
	while (window != NULL && (!window->IsVisible()
		|| !window->VisibleRegion().Contains(where))) {
		window = window->PreviousWindow(desktop.fCurrentWorkspace);
	}
	if (window == NULL || window != desktop.fWindowUnderMouse)
		return false;

	// The window thread can change its view tree under the same desktop
	// read lock. It takes its own lock first, so never wait here.
	ServerWindow* server = window->ServerWindow();
	if (server->LockWithTimeout(0) != B_OK)
		return false;

	BPrivate::AutoLocker<ServerWindow> windowLocker(server, true);
	if (!window->ShapeContains(where) || window->StackedWindowAt(where) != window
		|| !window->CanSkipMouseMoved(modifiers)) {
		return false;
	}

	// View::MouseMoved() is empty. WorkspacesView overrides it.
	View* view = window->ViewAt(where);
	if (view == NULL || typeid(*view) != typeid(View)
		|| view->Token() != desktop.fViewUnderMouse) {
		return false;
	}

	// A view cursor changes under the desktop write lock. The application
	// cursor can change separately under the cursor manager lock.
	ServerApp* app = server->App();
	if (app->ViewCursor() != view->Cursor()
		|| desktop.fCursorManager.LockWithTimeout(0) != B_OK) {
		return false;
	}
	ServerCursor* cursor = app->CurrentCursor();
	if (cursor == NULL)
		cursor = desktop.fCursorManager.GetCursor(B_CURSOR_ID_SYSTEM_DEFAULT);
	bool sameCursor = cursor == desktop.fCursor;
	desktop.fCursorManager.Unlock();
	if (!sameCursor)
		return false;

	*_target = &window->EventTarget();
	*_viewToken = view->Token();
	_SetHistoryArea(window, where, *_target, *_viewToken);

	BAutolock locker(desktop.fMouseStateLock);
	desktop.fLastMousePosition = where;
	return true;
}


filter_result
MouseFilter::Filter(BMessage* message, EventTarget** _target, int32* _viewToken,
	BMessage* latestMouseMoved)
{
	BPoint where;
	if (message->FindPoint("where", &where) != B_OK)
		return B_DISPATCH_MESSAGE;

	int32 buttons;
	if (message->FindInt32("buttons", &buttons) != B_OK)
		buttons = 0;

	// A newer position of the mouse is already known? This one is for the
	// views that want its whole path. To find the view takes the lock that all
	// drawing waits for. If the last event went to the same target, and this
	// one is still where that view is, it isn't needed. The target is known to
	// exist: the dispatcher just gave it to us, and would not after the window
	// was gone.
	if (message->what == B_MOUSE_MOVED && latestMouseMoved != NULL
		&& latestMouseMoved != message && fHistoryTarget != NULL
		&& *_target == fHistoryTarget && fHistoryArea.Contains(where)) {
		*_viewToken = fHistoryViewToken;
		return B_DISPATCH_MESSAGE;
	}
	fHistoryTarget = NULL;

	if (message->what == B_MOUSE_MOVED && buttons == 0
		&& (latestMouseMoved == NULL || latestMouseMoved == message)
		&& fDesktop->LockSingleWindow()) {
		bool handled = _TryHover(where, message->FindInt32("modifiers"),
			_target, _viewToken);
		fDesktop->UnlockSingleWindow();
		if (handled)
			return B_DISPATCH_MESSAGE;
	}

	if (!fDesktop->LockAllWindows())
		return B_DISPATCH_MESSAGE;

	Compositor* compositor = fDesktop->GetCompositor();
	if (compositor && compositor->Overview().Active()) {
		compositor->Overview().Mouse(fDesktop, message, where);
		fDesktop->UnlockAllWindows();
		*_target = NULL;
		return B_SKIP_MESSAGE;
	}

	int32 viewToken = B_NULL_TOKEN;

	Window* window = fDesktop->MouseEventWindow();
	if (window == NULL)
		window = fDesktop->WindowAt(where);

	if (window != NULL) {
		// dispatch event to the window
		switch (message->what) {
			case B_MOUSE_DOWN:
			{
				int32 windowToken = window->ServerWindow()->ServerToken();

				// First approximation of click count validation. We reset the
				// click count when modifiers or pressed buttons have changed
				// or when we've got a different click target, or when the
				// previous click location is too far from the new one. We can
				// only check the window of the click target here; we'll recheck
				// after asking the window.
				int32 modifiers = message->FindInt32("modifiers");

				int32 originalClickCount = message->FindInt32("clicks");
				if (originalClickCount <= 0)
					originalClickCount = 1;

				// A finger on a touch screen taps a little apart each time;
				// a mouse stays where it was.
				float slop = message->GetBool("be:display_digitizer", false)
					? 12 * 12 : 16;

				// A touch screen's long press is a double click on its own
				// (a first click would follow a link), and says so.
				bool counted = message->GetBool("be:clicks_counted", false);

				int32 clickCount = originalClickCount;
				if (clickCount > 1 && !counted) {
					if (modifiers != fLastClickModifiers
						|| buttons != fLastClickButtons
						|| !fLastClickTarget.IsValid()
						|| fLastClickTarget.WindowToken() != windowToken
						|| square_distance(where, fLastClickPoint) >= slop
						|| clickCount - fResetClickCount < 1) {
						clickCount = 1;
					} else
						clickCount -= fResetClickCount;
				}

				// notify the window
				ClickTarget clickTarget;
				window->MouseDown(message, where, fLastClickTarget, clickCount,
					clickTarget);

				// If the click target changed, always reset the click count.
				if (clickCount != 1 && clickTarget != fLastClickTarget
					&& !counted) {
					clickCount = 1;
				}

				// update our click count management attributes
				fResetClickCount = originalClickCount - clickCount;
				fLastClickTarget = clickTarget;
				fLastClickButtons = buttons;
				fLastClickModifiers = modifiers;
				fLastClickPoint = where;

				// get the view token from the click target
				if (clickTarget.GetType() == ClickTarget::TYPE_WINDOW_CONTENTS)
					viewToken = clickTarget.WindowElement();

				// update the message's "clicks" field, if necessary
				if (clickCount != originalClickCount) {
					if (message->HasInt32("clicks"))
						message->ReplaceInt32("clicks", clickCount);
					else
						message->AddInt32("clicks", clickCount);
				}

				// notify desktop listeners
				fDesktop->NotifyMouseDown(window, message, where);
				break;
			}

			case B_MOUSE_UP:
				window->MouseUp(message, where, &viewToken);
				if (buttons == 0)
					fDesktop->SetMouseEventWindow(NULL);
				fDesktop->NotifyMouseUp(window, message, where);
				break;

			case B_MOUSE_MOVED:
				window->MouseMoved(message, where, &viewToken,
					latestMouseMoved == NULL || latestMouseMoved == message,
					false);
				fDesktop->NotifyMouseMoved(window, message, where);
				break;
		}

		if (viewToken != B_NULL_TOKEN) {
			fDesktop->SetViewUnderMouse(window, viewToken);

			*_viewToken = viewToken;
			*_target = &window->EventTarget();

			_SetHistoryArea(window, where, *_target, viewToken);
		}
	} else if (message->what == B_MOUSE_DOWN) {
		// the mouse-down didn't hit a window -- reset the click target
		fResetClickCount = 0;
		fLastClickTarget = ClickTarget();
		fLastClickButtons = message->FindInt32("buttons");
		fLastClickModifiers = message->FindInt32("modifiers");
		fLastClickPoint = where;
	}

	if (window == NULL || viewToken == B_NULL_TOKEN) {
		// mouse is not over a window or over a decorator
		fDesktop->SetViewUnderMouse(window, B_NULL_TOKEN);
		fDesktop->SetCursor(NULL);

		*_target = NULL;
	}

	fDesktop->SetLastMouseState(where, buttons, window);

	fDesktop->NotifyMouseEvent(message);

	fDesktop->UnlockAllWindows();

	return B_DISPATCH_MESSAGE;
}


//	#pragma mark -


static inline uint32
workspace_to_workspaces(int32 index)
{
	return 1UL << index;
}


static inline bool
workspace_in_workspaces(int32 index, uint32 workspaces)
{
	return (workspaces & (1UL << index)) != 0;
}


//	#pragma mark -


Desktop::Desktop(uid_t userID, const char* targetScreen)
	:
	MessageLooper("desktop"),

	fUserID(userID),
	fTargetScreen(strdup(targetScreen)),
	fSettings(NULL),
	fSharedReadOnlyArea(-1),
	fApplicationsLock("application list"),
	fShutdownSemaphore(-1),
	fShutdownCount(0),
	fScreenLock("screen lock"),
	fDirectScreenLock("direct screen lock"),
	fDirectScreenTeam(-1),
	fCurrentWorkspace(0),
	fPreviousWorkspace(0),
	fWindowDrags(0),
	fPlacingSheet(false),
	fAllWindows(kAllWindowList),
	fSubsetWindows(kSubsetList),
	fFocusList(kFocusList),
	fWorkspacesViews(false),

	fWorkspacesLock("workspaces list"),
	fWindowLock("window lock"),

	fWindowListPortsLock("window list ports"),

	fMouseEventWindow(NULL),
	fWindowUnderMouse(NULL),
	fLockedFocusWindow(NULL),
	fViewUnderMouse(B_NULL_TOKEN),
	fLastMousePosition(B_ORIGIN),
	fLastMouseButtons(0),

	fFocus(NULL),
	fFront(NULL),
	fBack(NULL),
	fMouseStateLock("last mouse state")
{
	fCursorRenderScale = 100;
	memset(fLastWorkspaceFocus, 0, sizeof(fLastWorkspaceFocus));
	for (int32 i = 0; i < kMaxWindowListPorts; i++)
		fWindowListPorts[i] = -1;

	char name[B_OS_NAME_LENGTH];
	Desktop::_GetLooperName(name, sizeof(name));

	fMessagePort = create_port(DEFAULT_MONITOR_PORT_SIZE, name);
	if (fMessagePort < B_OK)
		return;

	fLink.SetReceiverPort(fMessagePort);

	// register listeners
	RegisterListener(&fStackAndTile);

	const DesktopListenerList& newListeners
		= gDecorManager.GetDesktopListeners();
	for (int i = 0; i < newListeners.CountItems(); i++)
 		RegisterListener(newListeners.ItemAt(i));
}


Desktop::~Desktop()
{
	gScreenManager->SetOwnerReady(this, false);
	// its thread uses the desktop
	fCompositor.Unset();

	delete_area(fSharedReadOnlyArea);
	delete_port(fMessagePort);

	free(fTargetScreen);
}


void
Desktop::RegisterListener(DesktopListener* listener)
{
	DesktopObservable::RegisterListener(listener, this);
}


/*!	This method is allowed to throw exceptions.
*/
status_t
Desktop::Init()
{
	if (fMessagePort < B_OK)
		return fMessagePort;

	// the system palette needs to be initialized before the
	// desktop settings, since it is used there already
	InitializeColorMap();

	const size_t areaSize = sizeof(server_read_only_memory);
	char name[B_OS_NAME_LENGTH];
	snprintf(name, sizeof(name), "d:%d:shared read only", fUserID);
	fSharedReadOnlyArea = create_area(name, (void **)&fServerReadOnlyMemory,
		B_ANY_ADDRESS, areaSize, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (fSharedReadOnlyArea < B_OK)
		return fSharedReadOnlyArea;

	fSettings.SetTo(new DesktopSettingsPrivate(fServerReadOnlyMemory));
		// (reads the font settings)

	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		_Windows(i).SetIndex(i);
		fWorkspaces[i].RestoreConfiguration(*fSettings->WorkspacesMessage(i));
	}

	// Arrange the monitors the way the user left them before the first mode
	// is set, so that the screen comes up right rather than twice.
	{
		BAutolock locker(gScreenManager);
		Screen* screen = gScreenManager->ScreenAt(0);
		if (screen != NULL && screen->HWInterface() != NULL
			&& screen->HWInterface()->HasDisplayLayout()) {
			AutoWriteLocker screenLocker(fScreenLock);
			fDisplays.SetLidClosed(lid_is_closed());
			_ConfigureDisplayLayout(screen->HWInterface(), false);
		}
	}

	status_t status = fVirtualScreen.SetConfiguration(*this,
		fWorkspaces[0].StoredScreenConfiguration(),
		fWorkspaces[0].CurrentScreenConfiguration());
	if (status != B_OK) {
		debug_printf("app_server: Failed to initialize virtual screen configuration: %s\n",
			strerror(status));
		return status;
	}

	if (fVirtualScreen.HWInterface() == NULL) {
		debug_printf("Could not initialize graphics output. Exiting.\n");
		return B_ERROR;
	}

	HWInterface()->SetDPMSMode(B_DPMS_ON);

	{
		AutoWriteLocker screenLocker(fScreenLock);
		_UpdateDisplays();
		_RememberScreenMode(fVirtualScreen.ScreenAt(0));

		// Hardware that cannot arrange monitors can still be scaled: the
		// frame buffer stays the monitor's, and everything is drawn into
		// it at the scale.
		if (!HWInterface()->HasDisplayLayout()) {
			uint16 scale = fDisplays.SavedScale(*fSettings->DisplaysMessage());
			if (scale != 100 && HWInterface()->SetRenderScale(scale) == B_OK) {
				fVirtualScreen.UpdateFrame();
				_UpdateDisplays();
			}
		}
	}

	_PublishDeviceScale();
	// The compositor builds the screen in the back buffer, which not every kind
	// of screen has. Safe mode is the way back if it doesn't work on a machine.
	// The compositor currently expects little-endian BGRA pixels.
	if (B_HOST_IS_LENDIAN && fSettings->CompositedDesktop()
		&& HWInterface()->IsDoubleBuffered()
		&& !_IsSafeMode()) {
		fCompositor.SetTo(new(std::nothrow) Compositor(this,
			fSettings->VulkanCompositorEnabled()));
		if (fCompositor.IsSet() && fCompositor->InitCheck() != B_OK)
			fCompositor.Unset();
	}
	debug_printf("app_server: desktop is %scomposited\n",
		fCompositor.IsSet() ? "" : "not ");

	// Restore brightness
	{
		Screen* screen = fVirtualScreen.ScreenAt(0);
		monitor_info info;
		bool hasInfo = (screen->GetMonitorInfo(info) == B_OK);

		screen_configuration* stored = fWorkspaces[0]
			.StoredScreenConfiguration().BestFit(screen->ID(),
				hasInfo ? &info : NULL);
		if (stored != NULL && stored->brightness > 0)
			HWInterface()->SetBrightness(stored->brightness);
	}

	// now that the mode is set, see if we should increase the default font size
	if (fSettings->DefaultPlainFont() == *gFontManager->DefaultPlainFont()
			&& !fSettings->DidLoadFontSettings()) {
		float fontSize = fSettings->DefaultPlainFont().Size();
		{
			// The smallest monitor decides, in the pixels it actually shows:
			// a monitor scaled up already reads comfortably, and this must
			// not scale it a second time.
			AutoReadLocker screenLocker(fScreenLock);
			int32 width = 0, height = 0;
			bool scaled = false;
			for (int32 i = 0; i < fDisplays.CountDisplays(); i++) {
				const DisplayInfo* display = fDisplays.DisplayAt(i);
				if (!display->IsEnabled())
					continue;
				if (display->scale != 100)
					scaled = true;
				int32 displayWidth = display->frame.IntegerWidth() + 1;
				int32 displayHeight = display->frame.IntegerHeight() + 1;
				if (width == 0 || displayWidth < width)
					width = displayWidth;
				if (height == 0 || displayHeight < height)
					height = displayHeight;
			}
			if (!scaled) {
				if (width > 3840 && height > 2160)
					fontSize *= 2.0f;
				else if (width > 1920 && height > 1080)
					fontSize *= 1.5f;
			}
		}

		// modify settings without saving them
		const_cast<ServerFont&>(fSettings->DefaultPlainFont()).SetSize(fontSize);
		const_cast<ServerFont&>(fSettings->DefaultBoldFont()).SetSize(fontSize);
		const_cast<ServerFont&>(fSettings->DefaultFixedFont()).SetSize(fontSize);
		const_cast<menu_info&>(fSettings->MenuInfo()).font_size = fontSize;
	}

#if 1
	// Migrate old default UI control color to the new one.
	// TODO: Drop this after R1/beta6 is released!
	if (fSettings->UIColor(B_CONTROL_BACKGROUND_COLOR) == make_color(245, 245, 245)
			&& fSettings->ControlLook().IsEmpty()) {
		rgb_color newControlBackground = make_color(222, 222, 222);
		fSettings->SetUIColor(B_CONTROL_BACKGROUND_COLOR, newControlBackground);
		fSettings->SetUIColor(B_SCROLL_BAR_THUMB_COLOR, newControlBackground);
	}
#endif

	fCursorManager.InitializeCursors(fSettings->DefaultBoldFont().Size() / 12.0f,
		HWInterface() != NULL ? HWInterface()->RenderScaleFactor() : 1.0f);

	fVirtualScreen.HWInterface()->MoveCursorTo(
		fVirtualScreen.Frame().Width() / 2,
		fVirtualScreen.Frame().Height() / 2);

#if TEST_MODE
	gInputManager->AddStream(new InputServerStream);
#endif

	EventStream* stream = fVirtualScreen.HWInterface()->CreateEventStream();
	if (stream == NULL)
		stream = gInputManager->GetStream();

	fEventDispatcher.SetDesktop(this);
	fEventDispatcher.SetTo(stream);
	if (fEventDispatcher.InitCheck() != B_OK)
		_LaunchInputServer();

	fEventDispatcher.SetHWInterface(fVirtualScreen.HWInterface());
	{
		AutoReadLocker screenLocker(fScreenLock);
		_UpdateInputBounds(fVirtualScreen.Frame());
	}

	fEventDispatcher.SetMouseFilter(new MouseFilter(this));
	fEventDispatcher.SetKeyboardFilter(new KeyboardFilter(this));

	// draw the background

	fScreenRegion = fVirtualScreen.Frame();

	BRegion stillAvailableOnScreen;
	_RebuildClippingForAllWindows(stillAvailableOnScreen);
	_SetBackground(stillAvailableOnScreen);

	SetCursor(NULL);
		// this will set the default cursor

	fVirtualScreen.HWInterface()->SetCursorVisible(true);

	// From now on the monitors' changes come in (also the ones that came
	// while the desktop set itself up, a dock's behind an MST hub): before,
	// they would have run alongside this setup.
	gScreenManager->SetOwnerReady(this, true);

	return B_OK;
}


void
Desktop::PublishFontGeneration()
{
	set_shared_font_generation(&fServerReadOnlyMemory->font_generation);
}


/*!	\brief Send a quick (no attachments) message to all applications.

	Quite useful for notification for things like server shutdown, system
	color changes, etc.
*/
void
Desktop::BroadcastToAllApps(int32 code)
{
	BAutolock locker(fApplicationsLock);

	for (int32 i = fApplications.CountItems(); i-- > 0;) {
		fApplications.ItemAt(i)->PostMessage(code);
	}
}


/*!	\brief Send a message to the client side of all applications.
*/
void
Desktop::SendMessageToAllClients(BMessage* message)
{
	BAutolock locker(fApplicationsLock);

	for (int32 i = fApplications.CountItems(); i-- > 0;)
		fApplications.ItemAt(i)->SendMessageToClient(message);
}


/*!	\brief Send a quick (no attachments) message to all windows.
*/
void
Desktop::BroadcastToAllWindows(int32 code)
{
	// Post without holding the lock: a window thread waiting for it cannot
	// drain its port, and a full port would block us forever.
	std::vector<port_id> ports;
	{
		AutoReadLocker _(fWindowLock);
		for (Window* window = fAllWindows.FirstWindow(); window != NULL;
				window = window->NextWindow(kAllWindowList)) {
			ports.push_back(window->ServerWindow()->MessagePort());
		}
	}

	for (size_t i = 0; i < ports.size(); i++) {
		BPrivate::LinkSender link(ports[i]);
		link.StartMessage(code);
		link.Flush();
	}
}


int32
Desktop::GetAllWindowTargets(DelayedMessage& message)
{
	AutoReadLocker _(fWindowLock);
	int32 count = 0;

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		message.AddTarget(window->ServerWindow()->MessagePort());
		++count;
	}

	return count;
}


int32
Desktop::GetAllAppTargets(DelayedMessage& message)
{
	BAutolock _(fApplicationsLock);

	for (int32 index = 0; index < fApplications.CountItems(); ++index)
		message.AddTarget(fApplications.ItemAt(index)->MessagePort());

	return fApplications.CountItems();
}


filter_result
Desktop::KeyEvent(uint32 what, int32 key, int32 modifiers)
{
	filter_result result = B_DISPATCH_MESSAGE;
	if (LockAllWindows()) {
		Window* window = MouseEventWindow();
		if (window == NULL)
			window = WindowAt(fLastMousePosition);

		if (window != NULL) {
			if (what == B_MODIFIERS_CHANGED)
				window->ModifiersChanged(modifiers);
		}

		if (NotifyKeyPressed(what, key, modifiers))
			result = B_SKIP_MESSAGE;

		UnlockAllWindows();
	}

	return result;
}


// #pragma mark - Mouse and cursor methods


void
Desktop::SetCursor(ServerCursor* newCursor)
{
	AutoWriteLocker _(fWindowLock);

	if (newCursor == NULL)
		newCursor = fCursorManager.GetCursor(B_CURSOR_ID_SYSTEM_DEFAULT);

	if (newCursor == fCursor)
		return;

	fCursor.SetTo(newCursor, false);

	if (!fManagementCursor.IsSet())
		HWInterface()->SetCursor(newCursor);
}


ServerCursorReference
Desktop::Cursor() const
{
	return fCursor;
}


void
Desktop::SetManagementCursor(ServerCursor* newCursor)
{
	AutoWriteLocker _(fWindowLock);

	if (newCursor == fManagementCursor)
		return;

	fManagementCursor.SetTo(newCursor, false);

	HWInterface()->SetCursor(newCursor != NULL ? newCursor : fCursor.Get());
}


void
Desktop::SetLastMouseState(const BPoint& position, int32 buttons,
	Window* windowUnderMouse)
{
	// The all-window-lock is write-locked.
	{
		BAutolock locker(fMouseStateLock);
		fLastMousePosition = position;
		fLastMouseButtons = buttons;
	}

	if (fLastMouseButtons == 0 && fLockedFocusWindow) {
		fLockedFocusWindow = NULL;
		if (fSettings->FocusFollowsMouse())
			SetFocusWindow(windowUnderMouse);
	}
}


void
Desktop::GetLastMouseState(BPoint* position, int32* buttons) const
{
	BAutolock locker(fMouseStateLock);
	*position = fLastMousePosition;
	*buttons = fLastMouseButtons;
}


//	#pragma mark - Screen methods


status_t
Desktop::SetScreenMode(int32 workspace, int32 id, const display_mode& mode,
	bool makeDefault)
{
	AutoWriteLocker _(fWindowLock);

	if (workspace == B_CURRENT_WORKSPACE_INDEX)
		workspace = fCurrentWorkspace;

	if (workspace < 0 || workspace >= kMaxWorkspaces)
		return B_BAD_VALUE;

	Screen* screen = fVirtualScreen.ScreenByID(id);
	if (screen == NULL)
		return B_NAME_NOT_FOUND;

	// Check if the mode has actually changed

	if (workspace == fCurrentWorkspace) {
		// retrieve from current screen
		display_mode oldMode;
		screen->GetMode(oldMode);

		if (!memcmp(&oldMode, &mode, sizeof(display_mode)))
			return B_OK;

		// Set the new one

		_SuspendDirectFrameBufferAccess();

		AutoWriteLocker locker(fScreenLock);

		status_t status = screen->SetMode(mode);
		if (status != B_OK) {
			locker.Unlock();

			_ResumeDirectFrameBufferAccess();
			return status;
		}
	} else {
		// retrieve from settings
		screen_configuration* configuration
			= fWorkspaces[workspace].CurrentScreenConfiguration().GetByID(
				screen->ID());
		if (configuration != NULL
			&& !memcmp(&configuration->mode, &mode, sizeof(display_mode)))
			return B_OK;
	}

	// Update our configurations

	monitor_info info;
	bool hasInfo = screen->GetMonitorInfo(info) == B_OK;

	fWorkspaces[workspace].CurrentScreenConfiguration().Set(id,
		hasInfo ? &info : NULL, screen->Frame(), mode);
	if (makeDefault) {
		fWorkspaces[workspace].StoredScreenConfiguration().Set(id,
			hasInfo ? &info : NULL, screen->Frame(), mode);
		StoreWorkspaceConfiguration(workspace);
	}

	_ScreenChanged(screen);
	if (workspace == fCurrentWorkspace)
		_ResumeDirectFrameBufferAccess();

	return B_OK;
}


status_t
Desktop::GetScreenMode(int32 workspace, int32 id, display_mode& mode)
{
	AutoReadLocker _(fScreenLock);

	if (workspace == B_CURRENT_WORKSPACE_INDEX)
		workspace = fCurrentWorkspace;

	if (workspace < 0 || workspace >= kMaxWorkspaces)
		return B_BAD_VALUE;

	Screen* screen = fVirtualScreen.ScreenByID(id);

	if (workspace == fCurrentWorkspace) {
		// retrieve from current screen
		if (screen == NULL)
			return B_NAME_NOT_FOUND;

		screen->GetMode(mode);
		return B_OK;
	}

	// retrieve from settings
	screen_configuration* configuration
		= fWorkspaces[workspace].CurrentScreenConfiguration().GetByID(id);
	if (configuration == NULL && screen != NULL) {
		monitor_info info;
		bool hasInfo = (screen->GetMonitorInfo(info) == B_OK);
		configuration = fWorkspaces[workspace]
			.StoredScreenConfiguration().BestFit(screen->ID(),
				hasInfo ? &info : NULL);
	}
	if (configuration == NULL)
		return B_NAME_NOT_FOUND;

	mode = configuration->mode;
	return B_OK;
}


status_t
Desktop::GetScreenFrame(int32 workspace, int32 id, BRect& frame)
{
	AutoReadLocker _(fScreenLock);

	if (workspace == B_CURRENT_WORKSPACE_INDEX)
		workspace = fCurrentWorkspace;

	if (workspace < 0 || workspace >= kMaxWorkspaces)
		return B_BAD_VALUE;

	Screen* screen = fVirtualScreen.ScreenByID(id);

	if (workspace == fCurrentWorkspace) {
		// retrieve from current screen
		if (screen == NULL)
			return B_NAME_NOT_FOUND;

		frame = screen->Frame();
		return B_OK;
	}

	// retrieve from settings
	screen_configuration* configuration
		= fWorkspaces[workspace].CurrentScreenConfiguration().GetByID(id);
	if (configuration == NULL && screen != NULL) {
		monitor_info info;
		bool hasInfo = (screen->GetMonitorInfo(info) == B_OK);
		configuration = fWorkspaces[workspace]
			.StoredScreenConfiguration().BestFit(screen->ID(),
				hasInfo ? &info : NULL);
	}
	if (configuration == NULL)
		return B_NAME_NOT_FOUND;

	frame = configuration->frame;
	return B_OK;
}


void
Desktop::RevertScreenModes(uint32 workspaces)
{
	if (workspaces == 0)
		return;

	AutoWriteLocker _(fWindowLock);

	for (int32 workspace = 0; workspace < kMaxWorkspaces; workspace++) {
		if ((workspaces & (1U << workspace)) == 0)
			continue;

		// Revert all screens on this workspace

		// TODO: ideally, we would know which screens to revert - this way, too
		// many of them could be reverted

		for (int32 index = 0; index < fVirtualScreen.CountScreens(); index++) {
			Screen* screen = fVirtualScreen.ScreenAt(index);
			monitor_info info;
			bool hasInfo = (screen->GetMonitorInfo(info) == B_OK);

			// retrieve configurations
			screen_configuration* stored = fWorkspaces[workspace]
				.StoredScreenConfiguration().BestFit(screen->ID(),
					hasInfo ? &info : NULL);
			screen_configuration* current = fWorkspaces[workspace]
				.CurrentScreenConfiguration().GetByID(screen->ID());

			if ((stored != NULL && current != NULL
					&& !memcmp(&stored->mode, &current->mode,
							sizeof(display_mode)))
				|| (stored == NULL && current == NULL))
				continue;

			if (stored == NULL) {
				fWorkspaces[workspace].CurrentScreenConfiguration()
					.Remove(current);

				if (workspace == fCurrentWorkspace) {
					_SuspendDirectFrameBufferAccess();
					_SetCurrentWorkspaceConfiguration();
					_ResumeDirectFrameBufferAccess();
				}
			} else
				SetScreenMode(workspace, screen->ID(), stored->mode, false);
		}
	}
}


status_t
Desktop::SetBrightness(int32 id, float brightness)
{
	status_t result = HWInterface()->SetBrightness(brightness);

	if (result == B_OK) {
		screen_configuration* current = fWorkspaces[0].CurrentScreenConfiguration().GetByID(id);
		if (current != NULL) {
			HWInterface()->GetBrightness(&brightness);
			current->brightness = brightness;

			// Save brightness for next boot
			fWorkspaces[0].StoredScreenConfiguration().Set(id,
				current->has_info ? &current->info : NULL, current->frame, current->mode, brightness);
			StoreWorkspaceConfiguration(0);
		}
	}

	return result;
}


status_t
Desktop::LockDirectScreen(team_id team)
{
	// TODO: BWindowScreens should use the same mechanism as BDirectWindow,
	// which would make this method superfluous.

	status_t status = fDirectScreenLock.LockWithTimeout(1000000L);
	if (status == B_OK) {
		fDirectScreenTeam = team;
		if (fCompositor.IsSet())
			fCompositor->ScreenTaken();
	}

	return status;
}


status_t
Desktop::UnlockDirectScreen(team_id team)
{
	if (fDirectScreenTeam == team) {
		fDirectScreenLock.Unlock();
		fDirectScreenTeam = -1;
		if (fCompositor.IsSet())
			fCompositor->ScreenReleased();
		return B_OK;
	}

	return B_PERMISSION_DENIED;
}


// #pragma mark - Workspaces methods


/*!	Changes the current workspace to the one specified by \a index.
*/
void
Desktop::SetWorkspaceAsync(int32 index, bool moveFocusWindow)
{
	BPrivate::LinkSender link(MessagePort());
	link.StartMessage(AS_ACTIVATE_WORKSPACE);
	link.Attach<int32>(index);
	link.Attach<bool>(moveFocusWindow);
	link.Flush();
}


/*!	Changes the current workspace to the one specified by \a index.
	You must not hold any window lock when calling this method.
*/
void
Desktop::SetWorkspace(int32 index, bool moveFocusWindow)
{
	LockAllWindows();
	DesktopSettings settings(this);

	if (index < 0 || index >= settings.WorkspacesCount()
		|| index == fCurrentWorkspace) {
		UnlockAllWindows();
		return;
	}

	if (fCompositor.IsSet())
		fCompositor->EndDesktop();
	if (fCompositor.IsSet() && !moveFocusWindow)
		fCompositor->SwitchWorkspace(index);
	_SetWorkspace(index, moveFocusWindow);
	UnlockAllWindows();

	_SendFakeMouseMoved();
}


status_t
Desktop::SetWorkspacesLayout(int32 newColumns, int32 newRows)
{
	// Check each factor, so the product can't wrap around.
	if (newColumns < 1 || newRows < 1 || newColumns > kMaxWorkspaces
		|| newRows > kMaxWorkspaces || newColumns * newRows > kMaxWorkspaces)
		return B_BAD_VALUE;
	int32 newCount = newColumns * newRows;

	if (!LockAllWindows())
		return B_ERROR;

	fSettings->SetWorkspacesLayout(newColumns, newRows);

	// either update the workspaces window, or switch to
	// the last available workspace - which will update
	// the workspaces window automatically
	bool workspaceChanged = CurrentWorkspace() >= newCount;
	if (workspaceChanged)
		_SetWorkspace(newCount - 1);
	else
		_WindowChanged(NULL);

	UnlockAllWindows();

	if (workspaceChanged)
		_SendFakeMouseMoved();

	return B_OK;
}


/*!	Returns the virtual screen frame of the workspace specified by \a index.
*/
BRect
Desktop::WorkspaceFrame(int32 index) const
{
	BRect frame;
	if (index == fCurrentWorkspace)
		frame = fVirtualScreen.Frame();
	else if (index >= 0 && index < fSettings->WorkspacesCount()) {
		BMessage screenData;
		if (fSettings->WorkspacesMessage(index)->FindMessage("screen",
				&screenData) != B_OK
			|| screenData.FindRect("frame", &frame) != B_OK) {
			frame = fVirtualScreen.Frame();
		}
	}

	return frame;
}


/*!	\brief Stores the workspace configuration.
	You must hold the window lock when calling this method.
*/
void
Desktop::StoreWorkspaceConfiguration(int32 index)
{
	// Retrieve settings

	BMessage settings;
	fWorkspaces[index].StoreConfiguration(settings);

	// and store them

	fSettings->SetWorkspacesMessage(index, settings);
	fSettings->Save(kWorkspacesSettings);
}


void
Desktop::AddWorkspacesView(WorkspacesView* view)
{
	if (view->Window() == NULL || view->Window()->IsHidden())
		return;

	BAutolock _(fWorkspacesLock);

	if (!fWorkspacesViews.HasItem(view))
		fWorkspacesViews.AddItem(view);
}


void
Desktop::RemoveWorkspacesView(WorkspacesView* view)
{
	BAutolock _(fWorkspacesLock);
	fWorkspacesViews.RemoveItem(view);
}


//	#pragma mark - Methods for Window manipulation


/*!	\brief Activates or focusses the window based on the pointer position.
*/
void
Desktop::SelectWindow(Window* window)
{
	if (fSettings->ClickToFocusMouse()) {
		// Only bring the window to front when it is not the window under the
		// mouse pointer. This should result in sensible behaviour.
		if (window != fWindowUnderMouse
			|| (window == fWindowUnderMouse && window != FocusWindow()))
			ActivateWindow(window);
		else
			SetFocusWindow(window);
	} else
		ActivateWindow(window);
}


/*!	\brief Tries to move the specified window to the front of the screen,
		and make it the focus window.

	If there are any modal windows on this screen, it might not actually
	become the frontmost window, though, as modal windows stay in front
	of their subset.
*/
void
Desktop::ActivateWindow(Window* window)
{
	STRACE(("ActivateWindow(%p, %s)\n", window, window
		? window->Title() : "<none>"));

	if (window == NULL) {
		fBack = NULL;
		fFront = NULL;
		return;
	}
	if (window->Workspaces() == 0 && window->IsNormal())
		return;

	AutoWriteLocker allWindowLocker(fWindowLock);

	if (fCompositor.IsSet() && !Compositor::Revealed(window))
		fCompositor->EndDesktop();
	NotifyWindowActivated(window);

	bool windowOnOtherWorkspace = !window->InWorkspace(fCurrentWorkspace);
	if (windowOnOtherWorkspace
		&& (window->Flags() & B_NOT_ANCHORED_ON_ACTIVATE) == 0) {
		if ((window->Flags() & B_NO_WORKSPACE_ACTIVATION) == 0) {
			// Switch to the workspace on which this window is
			// (we'll take the first one that the window is on)
			uint32 workspaces = window->Workspaces();
			for (int32 i = 0; i < fSettings->WorkspacesCount(); i++) {
				uint32 workspace = workspace_to_workspaces(i);
				if (workspaces & workspace) {
					SetWorkspace(i);
					windowOnOtherWorkspace = false;
					break;
				}
			}
		} else
			return;
	}

	if (windowOnOtherWorkspace) {
		if (!window->IsNormal()) {
			// Bring a window to front that this floating window belongs to
			Window* front = _LastFocusSubsetWindow(window);
			if (front == NULL) {
				// We can't do anything about those.
				return;
			}

			ActivateWindow(front);

			if (!window->InWorkspace(fCurrentWorkspace)) {
				// This window can't be made active
				return;
			}
		} else {
			// Bring the window to the current workspace
			// TODO: what if this window is on multiple workspaces?!?
			uint32 workspaces = workspace_to_workspaces(fCurrentWorkspace);
			SetWindowWorkspaces(window, workspaces);
		}
	}

	if (window->IsMinimized()) {
		// Unlike WindowAction(), this is called from the application itself,
		// so we will just unminimize the window here.
		window->SetMinimized(false);
		_ShowOrRestoreWindow(window, true);
		if (fCompositor.IsSet())
			fCompositor->AnimateWindow(window, true);
	}

	if (window == FrontWindow()) {
		// see if there is a normal B_AVOID_FRONT window still in front of us
		Window* avoidsFront = window->NextWindow(fCurrentWorkspace);
		while (avoidsFront && avoidsFront->IsNormal()
			&& (avoidsFront->Flags() & B_AVOID_FRONT) == 0) {
			avoidsFront = avoidsFront->NextWindow(fCurrentWorkspace);
		}

		if (avoidsFront == NULL) {
			// we're already the frontmost window, we might just not have focus
			// yet
			if ((window->Flags() & B_AVOID_FOCUS) == 0)
				SetFocusWindow(window);
			return;
		}
	}

	WindowList windows(kWorkingList);
	Window* frontmost = window->Frontmost();
	const Window* lastWindowUnderMouse = fWindowUnderMouse;

	CurrentWindows().RemoveWindow(window);
	windows.AddWindow(window);
	window->MoveToTopStackLayer();

	if (frontmost != NULL && frontmost->IsModal()) {
		// all modal windows follow their subsets to the front
		// (ie. they are staying in front of them, but they are
		// not supposed to change their order because of that)

		Window* nextModal;
		for (Window* modal = frontmost; modal != NULL; modal = nextModal) {
			// get the next modal window
			nextModal = modal->NextWindow(fCurrentWorkspace);
			while (nextModal != NULL && !nextModal->IsModal()) {
				nextModal = nextModal->NextWindow(fCurrentWorkspace);
			}
			if (nextModal != NULL && !nextModal->HasInSubset(window))
				nextModal = NULL;

			CurrentWindows().RemoveWindow(modal);
			windows.AddWindow(modal);
		}
	}

	_BringWindowsToFront(windows, kWorkingList, true);

	if ((window->Flags() & B_AVOID_FOCUS) == 0)
		SetFocusWindow(window);

	bool sendFakeMouseMoved = _CheckSendFakeMouseMoved(lastWindowUnderMouse);

	allWindowLocker.Unlock();

	if (sendFakeMouseMoved)
		_SendFakeMouseMoved();
}


void
Desktop::SendWindowBehind(Window* window, Window* behindOf, bool sendStack)
{
	if (!LockAllWindows())
		return;

	Window* orgWindow = window;
	WindowStack* stack = window->GetWindowStack();
	if (sendStack && stack != NULL)
		window = stack->TopLayerWindow();

	// TODO: should the "not in current workspace" be handled anyway?
	//	(the code below would have to be changed then, though)
	if (window == BackWindow()
		|| !window->InWorkspace(fCurrentWorkspace)
		|| (behindOf != NULL && !behindOf->InWorkspace(fCurrentWorkspace))) {
		UnlockAllWindows();
		return;
	}

	// Is this a valid behindOf window?
	if (behindOf != NULL && window->HasInSubset(behindOf))
		behindOf = NULL;

	// what is currently visible of the window
	// might be dirty after the window is send to back
	BRegion dirty(window->VisibleRegion());

	Window* backmost = window->Backmost(behindOf);
	const Window* lastWindowUnderMouse = fWindowUnderMouse;

	CurrentWindows().RemoveWindow(window);
	CurrentWindows().AddWindow(window, backmost
		? backmost->NextWindow(fCurrentWorkspace) : BackWindow());

	BRegion dummy;
	_RebuildClippingForAllWindows(dummy);

	// only redraw the top layer window to avoid flicker
	if (sendStack && !fCompositor.IsSet()) {
		// mark everything dirty that is no longer visible
		BRegion clean(window->VisibleRegion());
		dirty.Exclude(&clean);
		MarkDirty(dirty);
	}

	_UpdateFronts();
	if (fSettings->FocusFollowsMouse())
		SetFocusWindow(WindowAt(fLastMousePosition));
	else if (fSettings->NormalMouse())
		SetFocusWindow(NULL);

	_WindowChanged(window);

	if (sendStack && stack != NULL) {
		for (int32 i = 0; i < stack->CountWindows(); i++) {
			Window* stackWindow = stack->LayerOrder().ItemAt(i);
			if (stackWindow == window)
				continue;
			SendWindowBehind(stackWindow, behindOf, false);
		}
	}

	bool sendFakeMouseMoved = _CheckSendFakeMouseMoved(lastWindowUnderMouse);
	NotifyWindowSentBehind(orgWindow, behindOf);

	UnlockAllWindows();

	if (sendFakeMouseMoved)
		_SendFakeMouseMoved();
}


void
Desktop::ShowWindow(Window* window)
{
	_ShowOrRestoreWindow(window, false);
}


void
Desktop::_ShowOrRestoreWindow(Window* window, bool restoring)
{
	if (!window->IsHidden())
		return;

	AutoWriteLocker locker(fWindowLock);

	if (!window->IsHidden()) {
		// shown by the thread of a sheet's parent while we waited
		return;
	}

	if (fCompositor.IsSet() && (window->IsModal() || window->Feel() == kPasswordWindowFeel
		|| window->Feel() == kWindowScreenFeel))
		fCompositor->EndDesktop();

	Window* sheetParent = window->SheetParent();
	bool slideSheet = false;
	if (sheetParent != NULL) {
		if (sheetParent->IsHidden()) {
			// a sheet comes up together with its parent
			window->SetSheetHiddenWithParent(true);
			return;
		}
		// it slides out, unless it only went away with its parent
		slideSheet = !window->IsSheetHiddenWithParent();
		window->SetSheetHiddenWithParent(false);
		_PlaceSheet(window, slideSheet ? 0.0f : 1.0f);
	} else if (window->InWorkspace(fCurrentWorkspace))
		_BringOntoDisplays(window);

	Window* sheet = window->Sheet();
	if (sheet != NULL && sheet->IsSheetHiddenWithParent()) {
		if (sheet->ShowLevel() <= 0) {
			// its sheet comes back with it, dimmed from the start
			window->SetContentDim(kSheetDim);
		} else {
			// the sheet was closed meanwhile
			sheet->SetSheetHiddenWithParent(false);
			window->SetContentDim(256);
			sheet = NULL;
		}
	} else
		sheet = NULL;

	window->SetHidden(false);
	fFocusList.AddWindow(window);
	WindowListChanged();

	// If the window is on the current workspace, we'll show it. Special
	// handling for floating windows, as they can only be shown if their
	// subset is.
	if (window->InWorkspace(fCurrentWorkspace)
		|| (window->IsFloating() && _LastFocusSubsetWindow(window) != NULL)) {
		_ShowWindow(window, true);
		_UpdateSubsetWorkspaces(window);
		ActivateWindow(window);

		if (fCompositor.IsSet() && !restoring && sheetParent == NULL)
			fCompositor->AnimateWindow(window, true, true);
		if (slideSheet)
			StartSheetAnimation(window, 1);
		else if (sheetParent != NULL)
			_DimSheetParent(window);
		if (sheet != NULL)
			ShowWindow(sheet);
	} else {
		// then we don't need to send the fake mouse event either
		_WindowChanged(window);
		return;
	}

	if (window->HasWorkspacesViews()) {
		// find workspaces views in view hierarchy
		BAutolock _(fWorkspacesLock);
		window->FindWorkspacesViews(fWorkspacesViews);
	}

	// If the mouse cursor is directly over the newly visible window,
	// we'll send a fake mouse moved message to the window, so that
	// it knows the mouse is over it.

	_SendFakeMouseMoved(window);
}


void
Desktop::HideWindow(Window* window, bool fromMinimize)
{
	if (window->IsHidden())
		return;

	if (!LockAllWindows())
		return;

	if (window->IsHidden()) {
		// the thread of a sheet's parent hid it while we waited for the lock
		UnlockAllWindows();
		return;
	}

	Window* sheet = window->Sheet();
	if (sheet != NULL && !sheet->IsHidden()) {
		// the sheet goes with it, and comes back with it
		sheet->SetSheetAnimation(0, 0);
		sheet->SetSheetHiddenWithParent(true);
		HideWindow(sheet);
	}

	if (fCompositor.IsSet() && !fromMinimize && window->SheetParent() == NULL)
		fCompositor->AnimateWindow(window, false, true);
	window->SetHidden(true);
	fFocusList.RemoveWindow(window);

	if (fMouseEventWindow == window) {
		// Make its decorator lose the current mouse action
		BMessage message;
		int32 viewToken;
		window->MouseUp(&message, fLastMousePosition, &viewToken);

		fMouseEventWindow = NULL;
	}

	if (fLockedFocusWindow == window) {
		// Remove the focus lock so the focus can be changed below
		fLockedFocusWindow = NULL;
	}

	if (window->InWorkspace(fCurrentWorkspace)) {
		_UpdateSubsetWorkspaces(window);
		_HideWindow(window);
		_UpdateFronts();
	} else
		_WindowChanged(window);

	if (FocusWindow() == window)
		SetFocusWindow();

	_WindowRemoved(window);

	if (window->HasWorkspacesViews()) {
		// remove workspaces views from this window
		BObjectList<WorkspacesView> list(false);
		window->FindWorkspacesViews(list);

		BAutolock _(fWorkspacesLock);

		while (WorkspacesView* view = list.RemoveItemAt(0)) {
			fWorkspacesViews.RemoveItem(view);
		}
	}

	window->ReleaseBuffer();

	NotifyWindowHidden(window, fromMinimize);
	WindowListChanged();

	Window* sheetParent = window->SheetParent();
	if (sheetParent != NULL && !window->IsSheetHiddenWithParent()) {
		// the sheet is gone: its parent shows as it is again
		window->SetSheetAnimation(0, 0);
		_UndimSheetParent(sheetParent);
	}

	UnlockAllWindows();

	if (window == fWindowUnderMouse)
		_SendFakeMouseMoved();
}


void
Desktop::MinimizeWindow(Window* window, bool minimize)
{
	if (!LockAllWindows())
		return;

	if (minimize && !window->IsHidden()) {
		if (fCompositor.IsSet())
			fCompositor->AnimateWindow(window, false);
		HideWindow(window, true);
		window->SetMinimized(minimize);
		NotifyWindowMinimized(window, minimize);
	} else if (!minimize && window->IsHidden()) {
		ActivateWindow(window);
			// this will unminimize the window for us
		NotifyWindowMinimized(window, minimize);
	}
	WindowListChanged();

	UnlockAllWindows();
}


void
Desktop::MoveWindowBy(Window* window, float x, float y, int32 workspace)
{
	if (x == 0 && y == 0)
		return;

	AutoWriteLocker _(fWindowLock);

	if (window->SheetParent() != NULL && !fPlacingSheet) {
		// a sheet stays where its parent has it (_PlaceSheet())
		return;
	}

	Window* topWindow = window->TopLayerStackWindow();
	if (topWindow != NULL)
		window = topWindow;

	if (workspace == -1)
		workspace = fCurrentWorkspace;
	if (!window->IsVisible() || workspace != fCurrentWorkspace) {
		if (workspace != fCurrentWorkspace) {
			WindowStack* stack = window->GetWindowStack();
			if (stack != NULL) {
				for (int32 s = 0; s < stack->CountWindows(); s++) {
					Window* stackWindow = stack->WindowAt(s);
					// move the window on another workspace - this doesn't
					// change it's current position
					if (stackWindow->Anchor(workspace).position
						== kInvalidWindowPosition) {
						stackWindow->Anchor(workspace).position
							= stackWindow->Frame().LeftTop();
					}

					stackWindow->Anchor(workspace).position += BPoint(x, y);
					stackWindow->SetPriorWorkspace(workspace);
					_WindowChanged(stackWindow);
				}
			}
		} else
			window->MoveBy((int32)x, (int32)y);

		NotifyWindowMoved(window);
		return;
	}

	// A sheet moves along with its parent, in the same step: the two are
	// copied as one.
	Window* sheet = window->Sheet();
	if (sheet != NULL && !sheet->IsVisible()) {
		// put in place when it is shown
		sheet = NULL;
	}

	// the dirty region starts with the visible area of the window being moved
	BRegion newDirtyRegion(window->VisibleRegion());
	if (sheet != NULL)
		newDirtyRegion.Include(&sheet->VisibleRegion());

	// stop direct frame buffer access
	bool direct = false;
	if (window->ServerWindow()->IsDirectlyAccessing()) {
		window->ServerWindow()->HandleDirectConnection(B_DIRECT_STOP);
		direct = true;
	}

	window->MoveBy((int32)x, (int32)y);
	if (sheet != NULL)
		sheet->MoveBy((int32)x, (int32)y);

	BRegion background;
	_RebuildClippingForAllWindows(background);

	if (fCompositor.IsSet()) {
		// The contents moved along with the window's buffer. Only what could
		// not be drawn at the old position needs a redraw, which is what was
		// left or above the screen.
		newDirtyRegion.OffsetBy((int32)x, (int32)y);
		BRegion revealed(window->VisibleRegion());
		revealed.Exclude(&newDirtyRegion);
		float scale = HWInterface()->RenderScaleFactor();
		if (floorf(x * scale) != x * scale || floorf(y * scale) != y * scale) {
			// The phase of the fractional grid changed. Repaint when the
			// drag ends, or immediately for a programmatic move.
			if (fWindowDrags > 0)
				window->SetContentApproximate(true);
			else
				revealed = window->VisibleRegion();
		}
		if (revealed.CountRects() > 0)
			window->ProcessDirtyRegion(revealed);
		if (sheet != NULL)
			sheet->ProcessDirtyRegion(sheet->VisibleRegion(), sheet->VisibleRegion());
	} else {
		// construct the region that is possible to be blitted
		// to move the contents of the window
		BRegion copyRegion(window->VisibleRegion());
		if (sheet != NULL)
			copyRegion.Include(&sheet->VisibleRegion());
		copyRegion.OffsetBy((int32)-x, (int32)-y);
		copyRegion.IntersectWith(&newDirtyRegion);
			// newDirtyRegion == the windows old visible region

		// include the the new visible region of the window being
		// moved into the dirty region (for now)
		newDirtyRegion.Include(&window->VisibleRegion());
		if (sheet != NULL)
			newDirtyRegion.Include(&sheet->VisibleRegion());

		// NOTE: Having all windows locked should prevent any
		// problems with locking the drawing engine here.
		if (GetDrawingEngine()->LockParallelAccess()) {
			bool copied = GetDrawingEngine()->CopyRegion(&copyRegion, (int32)x,
				(int32)y);
			if (!copied && fWindowDrags > 0) {
				copied = _CopyWindowApproximately(window, copyRegion, x, y);
				if (copied && sheet != NULL)
					sheet->SetContentApproximate(true);
			}
			GetDrawingEngine()->UnlockParallelAccess();
			if (!copied)
				copyRegion.MakeEmpty();
		} else
			copyRegion.MakeEmpty();

		// in the dirty region, exclude the parts that we
		// could move by blitting
		copyRegion.OffsetBy((int32)x, (int32)y);
		newDirtyRegion.Exclude(&copyRegion);

		MarkDirty(newDirtyRegion);
	}
	_SetBackground(background);
	_WindowChanged(window);
	if (sheet != NULL)
		_WindowChanged(sheet);

	// resume direct frame buffer access
	if (direct) {
		// TODO: the clipping actually only changes when we move our window
		// off screen, or behind some other window
		window->ServerWindow()->HandleDirectConnection(
			B_DIRECT_START | B_BUFFER_MOVED | B_CLIPPING_MODIFIED);
	}

	NotifyWindowMoved(window);
	if (sheet != NULL)
		NotifyWindowMoved(sheet);
}


/*!	A window dragged on a desktop drawn at a fractional scale mostly moves
	by a fraction of a buffer pixel: one logical pixel is one and a half at
	150%. Its pixels can only move by whole ones, so without this it was
	redrawn for every such step. While the user drags it, its content is
	moved by the whole number of pixels its frame moves instead, which puts
	everything inside within a pixel of where it belongs; a band along the
	edges of what was copied is redrawn, so that the copy meets its
	surroundings exactly, and EndWindowDrag() redraws the windows moved this
	way once the drag is over.

	 copyRegion is the region to copy before the move, in logical
	coordinates; on return it is the part of it that holds valid content.
*/
bool
Desktop::_CopyWindowApproximately(Window* window, BRegion& copyRegion,
	float x, float y)
{
	float scale = GetDrawingEngine()->RenderScale();
	if (scale == 1 || copyRegion.CountRects() == 0)
		return false;

	BPoint newLeftTop = window->Frame().LeftTop();
	BPoint oldLeftTop = newLeftTop - BPoint((int32)x, (int32)y);
	int32 deviceX = (int32)floorf(newLeftTop.x * scale)
		- (int32)floorf(oldLeftTop.x * scale);
	int32 deviceY = (int32)floorf(newLeftTop.y * scale)
		- (int32)floorf(oldLeftTop.y * scale);

	// The copy is off by up to one buffer pixel from the scaled move: one
	// logical pixel off the edges keeps it within the window's new area,
	// and one more is what it surely holds.
	BRegion source;
	BRegion valid;
	for (int32 i = 0; i < copyRegion.CountRects(); i++) {
		clipping_rect rect = copyRegion.RectAtInt(i);
		clipping_rect inner = { rect.left + 1, rect.top + 1, rect.right - 1,
			rect.bottom - 1 };
		if (inner.left <= inner.right && inner.top <= inner.bottom)
			source.Include(inner);
		clipping_rect sure = { rect.left + 2, rect.top + 2, rect.right - 2,
			rect.bottom - 2 };
		if (sure.left <= sure.right && sure.top <= sure.bottom)
			valid.Include(sure);
	}
	if (valid.CountRects() == 0
		|| !GetDrawingEngine()->CopyRegionByDeviceOffset(&source, deviceX,
			deviceY)) {
		return false;
	}

	copyRegion = valid;
	window->SetContentApproximate(true);
	return true;
}


/*!	Tells the applications, through the memory they share with us, how
	many frame buffer pixels a coordinate unit is (BScreen::DeviceScale()).
*/
void
Desktop::_PublishDeviceScale()
{
	fServerReadOnlyMemory->device_scale = HWInterface()->RenderScaleFactor();
}


void
Desktop::SetSnapPreview(BRect frame)
{
	if (fCompositor.IsSet())
		fCompositor->SetSnapPreview(compositor_pixels(frame, HWInterface()->RenderScaleFactor()));
}


// The pointer chooses a monitor in logical coordinates. Measure the actual
// decorator so the outer frame, including the tab, fits inside the tile.
BRect
Desktop::SnapFrame(Window* window, BPoint where, bool apply)
{
	if (!fCompositor.IsSet() || !(fSettings->CompositorEffects() & kSnapWindows)
		|| !window->IsVisible() || window->Feel() != B_NORMAL_WINDOW_FEEL
		|| window->Sheet() || !window->Decorator() || window->Decorator()->CountTabs() > 1
		|| (window->Flags() & (B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_H_RESIZABLE
			| B_NOT_V_RESIZABLE | B_AVOID_FOCUS | B_AVOID_FRONT)))
		return BRect();

	BRect area = DisplayFrameFor(BRect(where, where), false);
	if (!area.Contains(where))
		return BRect();
	bool left = where.x <= area.left + 7;
	bool right = where.x >= area.right - 7;
	bool top = where.y <= area.top + 7;
	bool bottom = where.y >= area.bottom - 7;
	if (!left && !right && !top && !bottom)
		return BRect();
	if (left || right) {
		top = where.y <= area.top + 48;
		bottom = where.y >= area.bottom - 48;
	} else {
		left = where.x <= area.left + 48;
		right = where.x >= area.right - 48;
	}

	// Reserve Deskbar on the edge where it is docked.
	for (Window* w = CurrentWindows().LastWindow(); w; w = w->PreviousWindow(fCurrentWorkspace)) {
		if (w->IsHidden() || w->Feel() == kMenuWindowFeel
			|| strcmp(w->ServerWindow()->App()->Signature(), kDeskbarSignature))
			continue;
		BRect bar = w->Frame() & area;
		if (!bar.IsValid())
			continue;
		if (bar.Width() > area.Width() / 2) {
			if (bar.top == area.top)
				area.top = bar.bottom + 1;
			else if (bar.bottom == area.bottom)
				area.bottom = bar.top - 1;
		} else if (bar.left == area.left)
			area.left = bar.right + 1;
		else if (bar.right == area.right)
			area.right = bar.left - 1;
		break;
	}
	int32 halfWidth = (area.IntegerWidth() + 1) / 2;
	int32 halfHeight = (area.IntegerHeight() + 1) / 2;
	if (right)
		area.left += halfWidth;
	else if (left)
		area.right = area.left + halfWidth - 1;
	if (top)
		area.bottom = area.top + halfHeight - 1;
	else if (bottom)
		area.top += halfHeight;

	BRect frame = window->Frame();
	BRect outer = _DecoratedFrame(window);
	BRect target(area.left + frame.left - outer.left, area.top + frame.top - outer.top,
		area.right + frame.right - outer.right, area.bottom + frame.bottom - outer.bottom);
	int32 minW, maxW, minH, maxH;
	window->GetSizeLimits(&minW, &maxW, &minH, &maxH);
	if (!target.IsValid() || target.Width() < minW || target.Width() > maxW
		|| target.Height() < minH || target.Height() > maxH)
		return BRect();

	if (apply) {
		MoveWindowBy(window, target.left - frame.left, target.top - frame.top);
		ResizeWindowBy(window, target.Width() - frame.Width(), target.Height() - frame.Height());
		window->RememberSnap(frame, window->Frame());
	}
	return area;
}


void
Desktop::BeginWindowDrag()
{
	fWindowDrags++;
}


/*!	Redraws the windows whose content was moved approximately during the
	drag, see _CopyWindowApproximately().
*/
void
Desktop::EndWindowDrag(bool redraw)
{
	if (fWindowDrags > 0)
		fWindowDrags--;
	if (fWindowDrags > 0 || !redraw)
		return;

	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	for (Window* window = CurrentWindows().FirstWindow(); window != NULL;
			window = window->NextWindow(fCurrentWorkspace)) {
		if (!window->IsContentApproximate())
			continue;
		window->SetContentApproximate(false);
		if (window->IsVisible())
			dirty.Include(&window->VisibleRegion());
	}
	MarkDirty(dirty);
}


void
Desktop::ResizeWindowBy(Window* window, float x, float y)
{
	if (x == 0 && y == 0)
		return;

	AutoWriteLocker _(fWindowLock);

	Window* topWindow = window->TopLayerStackWindow();
	if (topWindow)
		window = topWindow;

	if (!window->IsVisible()) {
		window->ResizeBy((int32)x, (int32)y, NULL);
		NotifyWindowResized(window);
		if (window->Sheet() != NULL)
			_PlaceSheet(window->Sheet(), window->Sheet()->SheetPosition());
		if (window->SheetParent() != NULL)
			_PlaceSheet(window, window->SheetPosition());
		return;
	}

	// The dirty region for the inside of the window is constructed by the window itself in
	// ResizeBy()
	BRegion newDirtyRegion;
	// Track the dirty region outside the window in case it is shrunk in "previouslyOccupiedRegion"
	BRegion previouslyOccupiedRegion(window->VisibleRegion());
	// Track the region that was drawn in previous update sessions, so we can compute the newly
	// exposed areas by excluding this from the update region.
	BRegion previousVisibleContentRegion(window->VisibleContentRegion());

	// stop direct frame buffer access
	bool direct = false;
	if (window->ServerWindow()->IsDirectlyAccessing()) {
		window->ServerWindow()->HandleDirectConnection(B_DIRECT_STOP);
		direct = true;
	}

	window->ResizeBy((int32)x, (int32)y, &newDirtyRegion);

	BRegion background;
	_RebuildClippingForAllWindows(background);

	// we just care for the region outside the window
	previouslyOccupiedRegion.Exclude(&window->VisibleRegion());

	// make sure the window cannot mark stuff dirty outside
	// its visible region...
	newDirtyRegion.IntersectWith(&window->VisibleRegion());
	// ...because we do this ourselves
	newDirtyRegion.Include(&previouslyOccupiedRegion);

	// calculate old expose region as window visible region difference
	BRegion exposeRegion(previouslyOccupiedRegion);
	exposeRegion.Exclude(&window->VisibleRegion());
	// ...and new expose region as window content visible region difference
	BRegion tmp(window->VisibleContentRegion());
	tmp.Exclude(&previousVisibleContentRegion);
	exposeRegion.Include(&tmp);

	if (fCompositor.IsSet()) {
		// other windows didn't lose anything
		newDirtyRegion.IntersectWith(&window->VisibleRegion());
		exposeRegion.IntersectWith(&window->VisibleRegion());
		window->TopLayerStackWindow()->ProcessDirtyRegion(newDirtyRegion,
			exposeRegion);
	} else
		MarkDirty(newDirtyRegion, exposeRegion);
	_SetBackground(background);
	_WindowChanged(window);

	// resume direct frame buffer access
	if (direct) {
		window->ServerWindow()->HandleDirectConnection(
			B_DIRECT_START | B_BUFFER_RESIZED | B_CLIPPING_MODIFIED);
	}

	NotifyWindowResized(window);

	// a sheet stays in the middle of its parent
	if (window->Sheet() != NULL)
		_PlaceSheet(window->Sheet(), window->Sheet()->SheetPosition());
	if (window->SheetParent() != NULL)
		_PlaceSheet(window, window->SheetPosition());
}


void
Desktop::SetWindowOutlinesDelta(Window* window, BPoint delta)
{
	AutoWriteLocker _(fWindowLock);

	if (!window->IsVisible())
		return;

	BRegion newDirtyRegion;
	window->SetOutlinesDelta(delta, &newDirtyRegion);

	BRegion background;
	_RebuildClippingForAllWindows(background);

	MarkDirty(newDirtyRegion);
	_SetBackground(background);
}


bool
Desktop::SetWindowTabLocation(Window* window, float location, bool isShifting)
{
	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	bool changed = window->SetTabLocation(location, isShifting, dirty);
	if (changed)
		RebuildAndRedrawAfterWindowChange(window, dirty);

	NotifyWindowTabLocationChanged(window, location, isShifting);

	return changed;
}


bool
Desktop::SetWindowDecoratorSettings(Window* window, const BMessage& settings)
{
	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	bool changed = window->SetDecoratorSettings(settings, dirty);
	bool listenerChanged = SetDecoratorSettings(window, settings);
	if (changed || listenerChanged)
		RebuildAndRedrawAfterWindowChange(window, dirty);

	return changed;
}


void
Desktop::SetWindowWorkspaces(Window* window, uint32 workspaces)
{
	LockAllWindows();

	if (window->IsNormal() && workspaces == B_CURRENT_WORKSPACE)
		workspaces = workspace_to_workspaces(CurrentWorkspace());

	WindowStack* stack = window->GetWindowStack();
	if (stack != NULL) {
		for (int32 s = 0; s < stack->CountWindows(); s++) {
			window = stack->LayerOrder().ItemAt(s);

			uint32 oldWorkspaces = window->Workspaces();
			window->WorkspacesChanged(oldWorkspaces, workspaces);
			_ChangeWindowWorkspaces(window, oldWorkspaces, workspaces);
		}
	}
	WindowListChanged();
	UnlockAllWindows();
}


/*!	\brief Adds the window to the desktop.
	At this point, the window is still hidden and must be shown explicitly
	via ShowWindow().
*/
void
Desktop::AddWindow(Window *window)
{
	LockAllWindows();

	// The decorator changed while it was being made: after it was given
	// one, but before it was among the windows ReloadDecor() goes through.
	if (window->DecoratorGeneration() != gDecorManager.Generation())
		window->ReloadDecor();

	fAllWindows.AddWindow(window);
	if (!window->IsNormal())
		fSubsetWindows.AddWindow(window);

	if (window->IsNormal()) {
		if (window->Workspaces() == B_CURRENT_WORKSPACE)
			window->SetWorkspaces(workspace_to_workspaces(CurrentWorkspace()));
	} else {
		// subset windows are visible on all workspaces their subset is on
		window->SetWorkspaces(window->SubsetWorkspaces());
	}

	_ChangeWindowWorkspaces(window, 0, window->Workspaces());

	NotifyWindowAdded(window);
	WindowListChanged();

	UnlockAllWindows();
}


void
Desktop::RemoveWindow(Window *window)
{
	LockAllWindows();

	if (!window->IsHidden())
		HideWindow(window);

	if (window->SheetParent() != NULL) {
		// If it was hidden together with its parent, as when the application
		// is gone, it must not come back when it stops being a sheet: it would
		// get the focus, and be deleted with it.
		window->SetSheetHiddenWithParent(false);
		SetSheetParent(window, NULL);
	}
	if (window->Sheet() != NULL)
		SetSheetParent(window->Sheet(), NULL);

	fAllWindows.RemoveWindow(window);
	if (!window->IsNormal())
		fSubsetWindows.RemoveWindow(window);

	_ChangeWindowWorkspaces(window, window->Workspaces(), 0);

	NotifyWindowRemoved(window);
	WindowListChanged();

	UnlockAllWindows();

	// make sure this window won't get any events anymore

	EventDispatcher().RemoveTarget(window->EventTarget());
}


bool
Desktop::AddWindowToSubset(Window* subset, Window* window)
{
	if (!subset->AddToSubset(window))
		return false;

	_ChangeWindowWorkspaces(subset, subset->Workspaces(),
		subset->SubsetWorkspaces());
	return true;
}


void
Desktop::RemoveWindowFromSubset(Window* subset, Window* window)
{
	subset->RemoveFromSubset(window);
	_ChangeWindowWorkspaces(subset, subset->Workspaces(),
		subset->SubsetWorkspaces());
}


void
Desktop::FontsChanged(Window* window)
{
	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	window->FontsChanged(&dirty);

	RebuildAndRedrawAfterWindowChange(window, dirty);

	fCursorManager.InitializeCursors(fSettings->DefaultBoldFont().Size() / 12.0f,
		HWInterface() != NULL ? HWInterface()->RenderScaleFactor() : 1.0f);
}


void
Desktop::ColorUpdated(Window* window, color_which which, rgb_color color)
{
	AutoWriteLocker _(fWindowLock);

	// A window just created has no views until its client sends them; they
	// take the colors as they are by then.
	if (window->TopView() != NULL)
		window->TopView()->ColorUpdated(which, color);

	switch (which) {
		case B_WINDOW_TAB_COLOR:
		case B_WINDOW_TEXT_COLOR:
		case B_WINDOW_INACTIVE_TAB_COLOR:
		case B_WINDOW_INACTIVE_TEXT_COLOR:
		case B_WINDOW_BORDER_COLOR:
		case B_WINDOW_INACTIVE_BORDER_COLOR:
			break;
		default:
			return;
	}

	BRegion dirty;
	window->ColorsChanged(&dirty);
	RebuildAndRedrawAfterWindowChange(window, dirty);
}


void
Desktop::SetWindowLook(Window* window, window_look newLook)
{
	if (window->Look() == newLook)
		return;

	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	window->SetLook(newLook, &dirty);
		// TODO: test what happens when the window
		// finds out it needs to resize itself...

	RebuildAndRedrawAfterWindowChange(window, dirty);

	NotifyWindowLookChanged(window, newLook);
}


void
Desktop::SetWindowFeel(Window* window, window_feel newFeel)
{
	if (window->Feel() == newFeel)
		return;

	LockAllWindows();

	bool wasNormal = window->IsNormal();

	window->SetFeel(newFeel);

	// move the window out of or into the subset window list as needed
	if (window->IsNormal() && !wasNormal)
		fSubsetWindows.RemoveWindow(window);
	else if (!window->IsNormal() && wasNormal)
		fSubsetWindows.AddWindow(window);

	// A normal window that was once a floating or modal window will
	// adopt the window's current workspaces

	if (!window->IsNormal()) {
		_ChangeWindowWorkspaces(window, window->Workspaces(),
			window->SubsetWorkspaces());
	}

	// make sure the window has the correct position in the window lists
	// (ie. all floating windows have to be on the top, ...)

	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		if (!workspace_in_workspaces(i, window->Workspaces()))
			continue;

		bool changed = false;
		BRegion visibleBefore;
		if (i == fCurrentWorkspace && window->IsVisible())
			visibleBefore = window->VisibleRegion();

		Window* backmost = window->Backmost(_Windows(i).LastWindow(), i);
		if (backmost != NULL) {
			// check if the backmost window is really behind it
			Window* previous = window->PreviousWindow(i);
			while (previous != NULL) {
				if (previous == backmost)
					break;

				previous = previous->PreviousWindow(i);
			}

			if (previous == NULL) {
				// need to reinsert window before its backmost window
				_Windows(i).RemoveWindow(window);
				_Windows(i).AddWindow(window, backmost->NextWindow(i));
				changed = true;
			}
		}

		Window* frontmost = window->Frontmost(_Windows(i).FirstWindow(), i);
		if (frontmost != NULL) {
			// check if the frontmost window is really in front of it
			Window* next = window->NextWindow(i);
			while (next != NULL) {
				if (next == frontmost)
					break;

				next = next->NextWindow(i);
			}

			if (next == NULL) {
				// need to reinsert window behind its frontmost window
				_Windows(i).RemoveWindow(window);
				_Windows(i).AddWindow(window, frontmost);
				changed = true;
			}
		}

		if (i == fCurrentWorkspace && changed) {
			BRegion dummy;
			_RebuildClippingForAllWindows(dummy);

			// mark everything dirty that is no longer visible, or
			// is now visible and wasn't before
			BRegion visibleAfter(window->VisibleRegion());
			BRegion dirty(visibleAfter);
			dirty.Exclude(&visibleBefore);
			visibleBefore.Exclude(&visibleAfter);
			dirty.Include(&visibleBefore);

			if (!fCompositor.IsSet())
				MarkDirty(dirty);
		}
	}

	_UpdateFronts();

	if (window == FocusWindow() && !window->IsVisible())
		SetFocusWindow();

	NotifyWindowFeelChanged(window, newFeel);
	WindowListChanged();

	UnlockAllWindows();
}


void
Desktop::SetWindowFlags(Window *window, uint32 newFlags)
{
	if (window->Flags() == newFlags)
		return;

	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	window->SetFlags(newFlags, &dirty);
		// TODO: test what happens when the window
		// finds out it needs to resize itself...

	RebuildAndRedrawAfterWindowChange(window, dirty);
}


void
Desktop::SetWindowTitle(Window *window, const char* title)
{
	AutoWriteLocker _(fWindowLock);

	BRegion dirty;
	window->SetTitle(title, dirty);

	RebuildAndRedrawAfterWindowChange(window, dirty);
	WindowListChanged();
}


/*!	Returns the window under the mouse cursor.
	You need to have acquired the All Windows lock when calling this method.
*/
Window*
Desktop::WindowAt(BPoint where)
{
	for (Window* window = CurrentWindows().LastWindow(); window;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (fCompositor.IsSet() && fCompositor->DesktopShown()) {
			if (!Compositor::Revealed(window))
				continue;
			if (window->Feel() == kDesktopWindowFeel && window->IsVisible()
				&& window->Frame().Contains(where))
				return window;
		}
		if (window->IsVisible() && window->VisibleRegion().Contains(where)
			&& window->ShapeContains(where)) {
			return window->StackedWindowAt(where);
		}
	}

	return NULL;
}


void
Desktop::SetMouseEventWindow(Window* window)
{
	fMouseEventWindow = window;
}


void
Desktop::SetViewUnderMouse(const Window* window, int32 viewToken)
{
	fWindowUnderMouse = window;
	fViewUnderMouse = viewToken;
}


int32
Desktop::ViewUnderMouse(const Window* window)
{
	if (window != NULL && fWindowUnderMouse == window)
		return fViewUnderMouse;

	return B_NULL_TOKEN;
}


/*!	Returns the current keyboard event target candidate - which is either the
	top-most window (in case it has the kAcceptKeyboardFocusFlag flag set), or
	the one having focus.
	The window lock must be held when calling this function.
*/
EventTarget*
Desktop::KeyboardEventTarget()
{
	// Get the top most non-hidden window
	Window* window = CurrentWindows().LastWindow();
	while (window != NULL && window->IsHidden()) {
		window = window->PreviousWindow(fCurrentWorkspace);
	}

	if (window != NULL && (window->Flags() & kAcceptKeyboardFocusFlag) != 0)
		return &window->EventTarget();

	if (FocusWindow() != NULL)
		return &FocusWindow()->EventTarget();

	return NULL;
}


/*!	Tries to set the focus to the specified \a focus window. It will make sure,
	however, that the window actually can have focus. You are allowed to pass
	in a NULL pointer for \a focus.

	Besides the B_AVOID_FOCUS flag, a modal window, or a BWindowScreen can both
	prevent it from getting focus.

	In any case, this method makes sure that there is a focus window, if there
	is any window at all, that is.
*/
void
Desktop::SetFocusWindow(Window* nextFocus)
{
	if (!LockAllWindows())
		return;

	// test for B_LOCK_WINDOW_FOCUS
	if (fLockedFocusWindow && nextFocus != fLockedFocusWindow) {
		UnlockAllWindows();
		return;
	}

	bool hasModal = _WindowHasModal(nextFocus);
	bool hasWindowScreen = false;

	if (!hasModal && nextFocus != NULL) {
		// Check whether or not a window screen is in front of the window
		// (if it has a modal, the right thing is done, anyway)
		Window* window = nextFocus;
		while (true) {
			window = window->NextWindow(fCurrentWorkspace);
			if (window == NULL || window->Feel() == kWindowScreenFeel)
				break;
		}
		if (window != NULL)
			hasWindowScreen = true;
	}

	if (nextFocus == fFocus && nextFocus != NULL && !nextFocus->IsHidden()
		&& (nextFocus->Flags() & B_AVOID_FOCUS) == 0
		&& !hasModal && !hasWindowScreen) {
		// the window that is supposed to get focus already has focus
		UnlockAllWindows();
		return;
	}

	uint32 listIndex = fCurrentWorkspace;
	WindowList* list = &_Windows(fCurrentWorkspace);
	if (!fSettings->NormalMouse()) {
		listIndex = kFocusList;
		list = &fFocusList;
	}

	if (nextFocus == NULL || hasModal || hasWindowScreen) {
		nextFocus = list->LastWindow();

		if (fSettings->NormalMouse()) {
			// If the last window having focus is a window that cannot make it
			// to the front, we use that as the next focus
			Window* lastFocus = fFocusList.LastWindow();
			if (lastFocus != NULL && !lastFocus->SupportsFront()
				&& _WindowCanHaveFocus(lastFocus)) {
				nextFocus = lastFocus;
			}
		}
	}

	// make sure no window is chosen that doesn't want focus or cannot have it
	while (nextFocus != NULL && !_WindowCanHaveFocus(nextFocus)) {
		nextFocus = nextFocus->PreviousWindow(listIndex);
	}

	if (fCompositor.IsSet() && nextFocus && !Compositor::Revealed(nextFocus))
		fCompositor->EndDesktop();
	if (fFocus == nextFocus) {
		// turns out the window that is supposed to get focus now already has it
		UnlockAllWindows();
		return;
	}

	team_id oldActiveApp = -1;
	team_id newActiveApp = -1;

	if (fFocus != NULL) {
		fFocus->SetFocus(false);
		oldActiveApp = fFocus->ServerWindow()->App()->ClientTeam();
	}

	fFocus = nextFocus;
	if (fCompositor.IsSet())
		fCompositor->FocusChanged(fFocus);

	if (fFocus != NULL) {
		fFocus->SetFocus(true);
		newActiveApp = fFocus->ServerWindow()->App()->ClientTeam();

		// move current focus to the end of the focus list
		fFocusList.RemoveWindow(fFocus);
		fFocusList.AddWindow(fFocus);
	}

	if (newActiveApp == -1) {
		// make sure the cursor is visible
		HWInterface()->SetCursorVisible(true);
	}

	UnlockAllWindows();

	// change the "active" app if appropriate
	if (oldActiveApp == newActiveApp)
		return;

	BAutolock locker(fApplicationsLock);

	for (int32 i = 0; i < fApplications.CountItems(); i++) {
		ServerApp* app = fApplications.ItemAt(i);

		if (oldActiveApp != -1 && app->ClientTeam() == oldActiveApp)
			app->Activate(false);
		else if (newActiveApp != -1 && app->ClientTeam() == newActiveApp)
			app->Activate(true);
	}
}


void
Desktop::SetFocusLocked(const Window* window)
{
	AutoWriteLocker _(fWindowLock);

	if (window != NULL) {
		// Don't allow this to be set when no mouse buttons
		// are pressed. (BView::SetMouseEventMask() should only be called
		// from mouse hooks.)
		if (fLastMouseButtons == 0)
			return;
	}

	fLockedFocusWindow = window;
}


Window*
Desktop::FindWindowByClientToken(int32 token, team_id teamID)
{
	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->ServerWindow()->ClientToken() == token
			&& window->ServerWindow()->ClientTeam() == teamID) {
			return window;
		}
	}

	return NULL;
}


::EventTarget*
Desktop::FindTarget(BMessenger& messenger)
{
	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->EventTarget().Messenger() == messenger)
			return &window->EventTarget();
	}

	return NULL;
}


void
Desktop::MarkDirty(BRegion& dirtyRegion, BRegion& exposeRegion)
{
	if (dirtyRegion.CountRects() == 0)
		return;

	if (LockAllWindows()) {
		// send redraw messages to all windows intersecting the dirty region
		_TriggerWindowRedrawing(dirtyRegion, exposeRegion);

		UnlockAllWindows();
	}
}


void
Desktop::Redraw()
{
	BRegion dirty(fVirtualScreen.Frame());
	MarkDirty(dirty);
}


/*!	The windows' shadows or rounded corners have been switched on or off. The
	windows on other workspaces follow when their clipping is rebuilt.
*/
void
Desktop::WindowShapesChanged()
{
	AutoWriteLocker _(fWindowLock);

	if (!fCompositor.IsSet())
		return;

	BRegion background;
	_RebuildClippingForAllWindows(background);
	_SetBackground(background);

	// Rounding a corner doesn't change the bounds of a window, so the compositor
	// can't see that anything has changed.
	BRegion dirty(fVirtualScreen.Frame());
	fCompositor->Composite(compositor_pixels(dirty,
			HWInterface()->RenderScaleFactor()));
}


/*!	\brief Redraws the background (ie. the desktop window, if any).
*/
void
Desktop::RedrawBackground()
{
	LockAllWindows();

	BRegion redraw;

	Window* window = CurrentWindows().FirstWindow();
	if (window != NULL && window->Feel() == kDesktopWindowFeel) {
		redraw = window->VisibleContentRegion();

		// look for desktop background view, and update its background color
		// TODO: is there a better way to do this?
		View* view = window->TopView();
		if (view != NULL)
			view = view->FirstChild();

		while (view != NULL) {
			if (view->IsDesktopBackground()) {
				view->SetViewColor(fWorkspaces[fCurrentWorkspace].Color());
				break;
			}
			view = view->NextSibling();
		}

		window->ProcessDirtyRegion(redraw);
	} else {
		redraw = BackgroundRegion();
		fBackgroundRegion.MakeEmpty();
		_SetBackground(redraw);
	}

	_WindowChanged(NULL);
		// update workspaces view as well

	UnlockAllWindows();
}


bool
Desktop::ReloadDecor(DecorAddOn* oldDecor)
{
	AutoWriteLocker _(fWindowLock);

	bool returnValue = true;

	if (oldDecor != NULL) {
		const DesktopListenerList* oldListeners
			= &oldDecor->GetDesktopListeners();
		for (int i = 0; i < oldListeners->CountItems(); i++)
			UnregisterListener(oldListeners->ItemAt(i));
	}

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		BRegion oldBorder;
		window->GetBorderRegion(&oldBorder);

		if (!window->ReloadDecor()) {
			// prevent unloading previous add-on
			returnValue = false;
		}

		BRegion border;
		window->GetBorderRegion(&border);

		border.Include(&oldBorder);
		RebuildAndRedrawAfterWindowChange(window, border);
	}

	// register new listeners
	const DesktopListenerList& newListeners
		= gDecorManager.GetDesktopListeners();
	for (int i = 0; i < newListeners.CountItems(); i++)
 		RegisterListener(newListeners.ItemAt(i));

 	return returnValue;
}


void
Desktop::MinimizeApplication(team_id team)
{
	AutoWriteLocker locker(fWindowLock);

	// Just minimize all windows of that application

	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->ServerWindow()->ClientTeam() != team)
			continue;

		window->ServerWindow()->NotifyMinimize(true);
	}
}


void
Desktop::BringApplicationToFront(team_id team)
{
	AutoWriteLocker locker(fWindowLock);

	// TODO: for now, just maximize all windows of that application
	// TODO: have the ability to lock the current workspace

	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->ServerWindow()->ClientTeam() != team)
			continue;

		window->ServerWindow()->NotifyMinimize(false);
	}
}


void
Desktop::WindowAction(int32 windowToken, int32 action, team_id requester)
{
	if (action == kWindowActionCaptureStart
		|| action == kWindowActionCaptureStop) {
		// Another application shows it is reading the window (screen
		// sharing): the window's tab turns green while it does.
		LockAllWindows();
		::ServerWindow* serverWindow;
		if (BPrivate::gDefaultTokens.GetToken(windowToken, B_SERVER_TOKEN,
				(void**)&serverWindow) == B_OK && serverWindow->Window() != NULL) {
			serverWindow->Window()->SetCaptured(
				action == kWindowActionCaptureStart, requester);
		}
		UnlockAllWindows();
		return;
	}

	if (action != B_MINIMIZE_WINDOW && action != B_BRING_TO_FRONT)
		return;

	LockAllWindows();

	::ServerWindow* serverWindow;
	Window* window;
	if (BPrivate::gDefaultTokens.GetToken(windowToken,
			B_SERVER_TOKEN, (void**)&serverWindow) != B_OK
		|| (window = serverWindow->Window()) == NULL) {
		UnlockAllWindows();
		return;
	}

	if (action == B_BRING_TO_FRONT && !window->IsMinimized()) {
		// the window is visible, we just need to make it the front window
		ActivateWindow(window);
	} else {
		// if not, ask the window if it wants to be unminimized
		serverWindow->NotifyMinimize(action == B_MINIMIZE_WINDOW);
	}

	UnlockAllWindows();
}


/*!	The content of a window others cover, drawn by the window into \a bitmap
	(screen sharing of one window). \a drawn is false when the caller can read
	the screen: nothing covers the window, or it draws into the frame buffer
	itself.
*/
status_t
Desktop::ReadWindowBitmap(int32 windowToken, ServerBitmap* bitmap,
	bigtime_t timeout, bool& drawn, bool thumbnail, bool offscreenOnly)
{
	drawn = false;
	if (bitmap == NULL)
		return B_BAD_VALUE;

	LockAllWindows();
	::ServerWindow* serverWindow;
	Window* window;
	if (BPrivate::gDefaultTokens.GetToken(windowToken, B_SERVER_TOKEN,
			(void**)&serverWindow) != B_OK
		|| (window = serverWindow->Window()) == NULL
		|| window->IsOffscreenWindow()) {
		UnlockAllWindows();
		return B_BAD_VALUE;
	}
	bool minimized = !offscreenOnly && thumbnail && window->CanCaptureMinimized();
	if (!window->IsVisible() && !minimized) {
		UnlockAllWindows();
		return B_BUSY;
	}
	if (offscreenOnly && serverWindow->HasDirectFrameBufferAccess()) {
		UnlockAllWindows();
		return B_NOT_SUPPORTED;
	}
	BRegion covered;
	window->GetContentRegion(&covered);
	covered.Exclude(&window->VisibleContentRegion());
	if ((!offscreenOnly && !minimized && covered.CountRects() == 0)
		|| serverWindow->HasDirectFrameBufferAccess()) {
		// Direct clients cannot redraw offscreen. A crop of the display
		// would put a different window's pixels on the card.
		bool unavailable = thumbnail && serverWindow->HasDirectFrameBufferAccess()
			&& (minimized || covered.CountRects() != 0);
		UnlockAllWindows();
		return unavailable ? B_BUSY : B_OK;
	}

	BReference<WindowCaptureRequest> request(
		new(std::nothrow) WindowCaptureRequest(bitmap, minimized), true);
	if (!request.IsSet() || request->done < B_OK) {
		UnlockAllWindows();
		return B_NO_MEMORY;
	}
	status_t status = window->QueueCapture(request.Get());
	if (status == B_OK
		&& serverWindow->PostMessage(AS_CAPTURE_WINDOW_CONTENT, 0) != B_OK) {
		window->CancelCapture(request.Get());
		status = B_BUSY;
	}
	UnlockAllWindows();
	if (status != B_OK)
		return status;

	status = acquire_sem_etc(request->done, 1, B_RELATIVE_TIMEOUT,
		std::min<bigtime_t>(std::max<bigtime_t>(timeout, 0), 2000000));
	if (status != B_OK) {
		// the window did not draw in time: give up the request, if the
		// window is still there
		LockAllWindows();
		if (BPrivate::gDefaultTokens.GetToken(windowToken, B_SERVER_TOKEN,
				(void**)&serverWindow) == B_OK
			&& (window = serverWindow->Window()) != NULL)
			window->CancelCapture(request.Get());
		UnlockAllWindows();
		return B_TIMED_OUT;
	}
	drawn = request->result == B_OK;
	return request->result;
}


/*!	An application that quit stops capturing the windows it was reading. */
void
Desktop::ClearWindowCaptures(team_id team)
{
	LockAllWindows();
	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		window->ClearCaptures(team);
	}
	UnlockAllWindows();
}


void
Desktop::WriteWindowList(team_id team, BPrivate::LinkSender& sender)
{
	AutoWriteLocker locker(fWindowLock);

	// compute the number of windows

	int32 count = 0;

	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (team < B_OK || window->ServerWindow()->ClientTeam() == team)
			count++;
	}

	// write list

	sender.StartMessage(B_OK);
	sender.Attach<int32>(count);

	// first write the windows of the current workspace correctly ordered
	for (Window *window = CurrentWindows().LastWindow(); window != NULL;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (team >= B_OK && window->ServerWindow()->ClientTeam() != team)
			continue;

		sender.Attach<int32>(window->ServerWindow()->ServerToken());
	}

	// then write all the other windows
	for (Window *window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if ((team >= B_OK && window->ServerWindow()->ClientTeam() != team)
			|| window->InWorkspace(fCurrentWorkspace))
			continue;

		sender.Attach<int32>(window->ServerWindow()->ServerToken());
	}

	sender.Flush();
}


/*!	Has a message written to the port each time WindowListChanged() is called,
	until the port is gone.
*/
status_t
Desktop::WatchWindowList(port_id port)
{
	port_info info;
	status_t status = get_port_info(port, &info);
	if (status != B_OK)
		return status;

	BAutolock _(fWindowListPortsLock);

	int32 freeIndex = -1;
	for (int32 i = 0; i < kMaxWindowListPorts; i++) {
		if (fWindowListPorts[i] == port)
			return B_OK;
		if (fWindowListPorts[i] < 0
			|| get_port_info(fWindowListPorts[i], &info) != B_OK) {
			fWindowListPorts[i] = -1;
			freeIndex = i;
		}
	}
	if (freeIndex < 0)
		return B_BUSY;

	fWindowListPorts[freeIndex] = port;
	return B_OK;
}


/*!	Has to be called after any change of what WriteWindowList() or
	WriteWindowInfo() tell about the windows, their positions excepted. Whoever
	asks for them in return waits for the window lock, if we still have it.
*/
void
Desktop::WindowListChanged()
{
	BAutolock _(fWindowListPortsLock);

	for (int32 i = 0; i < kMaxWindowListPorts; i++) {
		if (fWindowListPorts[i] < 0)
			continue;

		// A full port already has a message that was not read yet.
		status_t status = write_port_etc(fWindowListPorts[i],
			BPrivate::kWindowListChanged, NULL, 0, B_RELATIVE_TIMEOUT, 0);
		if (status == B_BAD_PORT_ID)
			fWindowListPorts[i] = -1;
	}
}


void
Desktop::WriteWindowInfo(int32 serverToken, BPrivate::LinkSender& sender)
{
	AutoWriteLocker locker(fWindowLock);
	PthreadMutexLocker tokenLocker(BPrivate::gDefaultTokens.GetLock());

	::ServerWindow* window;
	if (BPrivate::gDefaultTokens.GetToken(serverToken,
			B_SERVER_TOKEN, (void**)&window) != B_OK) {
		sender.StartMessage(B_ENTRY_NOT_FOUND);
		sender.Flush();
		return;
	}

	window_info info;
	window->GetInfo(info);

	float tabSize = 0.0;
	float borderSize = 0.0;
	::Window* tmp = window->Window();
	if (tmp) {
		BMessage message;
		if (tmp->GetDecoratorSettings(&message)) {
			BRect tabFrame;
			message.FindRect("tab frame", &tabFrame);
			tabSize = tabFrame.bottom - tabFrame.top;
			message.FindFloat("border width", &borderSize);
		}
	}

	int32 length = window->Title() ? strlen(window->Title()) : 0;

	sender.StartMessage(B_OK);
	sender.Attach<int32>(sizeof(client_window_info) + length + 1);
	sender.Attach(&info, sizeof(window_info));
	sender.Attach<float>(tabSize);
	sender.Attach<float>(borderSize);

	if (length > 0)
		sender.Attach(window->Title(), length + 1);
	else
		sender.Attach<char>('\0');

	sender.Flush();
}


void
Desktop::WriteWindowOrder(int32 workspace, BPrivate::LinkSender& sender)
{
	LockSingleWindow();

	if (workspace < 0)
		workspace = fCurrentWorkspace;
	else if (workspace >= kMaxWorkspaces) {
		sender.StartMessage(B_BAD_VALUE);
		sender.Flush();
		UnlockSingleWindow();
		return;
	}

	int32 count = _Windows(workspace).Count();

	// write list

	sender.StartMessage(B_OK);
	sender.Attach<int32>(count);

	for (Window *window = _Windows(workspace).LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		sender.Attach<int32>(window->ServerWindow()->ServerToken());
	}

	sender.Flush();

	UnlockSingleWindow();
}


void
Desktop::WriteApplicationOrder(int32 workspace, BPrivate::LinkSender& sender)
{
	fApplicationsLock.Lock();
	LockSingleWindow();

	int32 maxCount = fApplications.CountItems();

	fApplicationsLock.Unlock();
		// as long as we hold the window lock, no new window can appear

	if (workspace < 0)
		workspace = fCurrentWorkspace;
	else if (workspace >= kMaxWorkspaces) {
		sender.StartMessage(B_BAD_VALUE);
		sender.Flush();
		UnlockSingleWindow();
		return;
	}

	// compute the list of applications on this workspace

	team_id* teams = (team_id*)malloc(maxCount * sizeof(team_id));
	if (teams == NULL) {
		sender.StartMessage(B_NO_MEMORY);
		sender.Flush();
		UnlockSingleWindow();
		return;
	}

	int32 count = 0;

	for (Window *window = _Windows(workspace).LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		team_id team = window->ServerWindow()->ClientTeam();
		if (count > 1) {
			// see if we already have this team
			bool found = false;
			for (int32 i = 0; i < count; i++) {
				if (teams[i] == team) {
					found = true;
					break;
				}
			}
			if (found)
				continue;
		}

		ASSERT(count < maxCount);
		teams[count++] = team;
	}

	UnlockSingleWindow();

	// write list

	sender.StartMessage(B_OK);
	sender.Attach<int32>(count);

	for (int32 i = 0; i < count; i++) {
		sender.Attach<int32>(teams[i]);
	}

	sender.Flush();
	free(teams);
}


void
Desktop::_LaunchInputServer()
{
	BRoster roster;
	status_t status = roster.Launch("application/x-vnd.Be-input_server");
	if (status == B_OK || status == B_ALREADY_RUNNING)
		return;

	// Could not load input_server by signature, try well-known location

	BEntry entry;
	BPath inputServerPath;
	if (find_directory(B_SYSTEM_SERVERS_DIRECTORY, &inputServerPath) == B_OK
		&& inputServerPath.Append("input_server") == B_OK) {
		entry.SetTo(inputServerPath.Path());
	} else
		entry.SetTo("/system/servers/input_server");
	entry_ref ref;
	status_t entryStatus = entry.GetRef(&ref);
	if (entryStatus == B_OK)
		entryStatus = roster.Launch(&ref);
	if (entryStatus == B_OK || entryStatus == B_ALREADY_RUNNING) {
		syslog(LOG_ERR, "Failed to launch the input server by signature: %s!\n",
			strerror(status));
		return;
	}

	syslog(LOG_ERR, "Failed to launch the input server: %s!\n",
		strerror(entryStatus));
}


void
Desktop::_GetLooperName(char* name, size_t length)
{
	snprintf(name, length, "d:%d:%s", fUserID,
		fTargetScreen == NULL ? "baron" : fTargetScreen);
}


void
Desktop::_PrepareQuit()
{
	// let's kill all remaining applications

	fApplicationsLock.Lock();

	int32 count = fApplications.CountItems();
	for (int32 i = 0; i < count; i++) {
		ServerApp *app = fApplications.ItemAt(i);
		team_id clientTeam = app->ClientTeam();

		app->Quit();
		kill_team(clientTeam);
	}

	// wait for the last app to die
	if (count > 0) {
		acquire_sem_etc(fShutdownSemaphore, fShutdownCount, B_RELATIVE_TIMEOUT,
			250000);
	}

	fApplicationsLock.Unlock();
}


void
Desktop::_DispatchMessage(int32 code, BPrivate::LinkReceiver& link)
{
	switch (code) {
		case kMoveWindow:
		{
			// the window under the mouse is due to follow it
			AutoWriteLocker locker(fWindowLock);
			fWindowMoveAt = 0;
			if (fMouseEventWindow != NULL)
				fMouseEventWindow->PendingMouseMove();
			break;
		}

		case kRetryWindowBuffers:
		{
			AutoWriteLocker locker(fWindowLock);
			// The delayed sender may deliver up to half its minimum
			// delay early. Ignore obsolete wakes from an older schedule.
			bigtime_t due = system_time() + DM_MINIMUM_DELAY;
			if (!fCompositor.IsSet() || fBufferRetryAt > due)
				break;
			fBufferRetryAt = B_INFINITE_TIMEOUT;

			for (Window* window = CurrentWindows().LastWindow(); window != NULL;
					window = window->PreviousWindow(fCurrentWorkspace)) {
				if (window->IsHidden() || window->BufferRetryAt() == B_INFINITE_TIMEOUT)
					continue;
				if (window->BufferRetryAt() > due) {
					ScheduleBufferRetry(window->BufferRetryAt());
					continue;
				}

				// Recovery requests a full redraw and any missing direct
				// connection, just as on a normal clipping rebuild.
				window->SetClipping(&fBackgroundRegion, true);
				fBackgroundRegion.Exclude(&window->VisibleRegion());
			}
			break;
		}

		case AS_CREATE_APP:
		{
			// Create the ServerApp to node monitor a new BApplication

			// Attached data:
			// 1) port_id - receiver port of a regular app
			// 2) port_id - client looper port - for sending messages to the
			//		client
			// 2) team_id - app's team ID
			// 3) int32 - handler token of the regular app
			// 4) char * - signature of the regular app

			// Find the necessary data
			team_id	clientTeamID = -1;
			port_id	clientLooperPort = -1;
			port_id clientReplyPort = -1;
			int32 htoken = B_NULL_TOKEN;
			char* appSignature = NULL;

			link.Read<port_id>(&clientReplyPort);
			link.Read<port_id>(&clientLooperPort);
			link.Read<team_id>(&clientTeamID);
			link.Read<int32>(&htoken);
			if (link.ReadString(&appSignature) != B_OK)
				break;

			ObjectDeleter<ServerApp> app(new (std::nothrow) ServerApp(this, clientReplyPort,
				clientLooperPort, clientTeamID, htoken, appSignature));
			status_t status = B_OK;
			if (!app.IsSet())
				status = B_NO_MEMORY;
			if (status == B_OK)
				status = app->InitCheck();
			if (status == B_OK)
				status = app->Run();
			if (status == B_OK) {
				// add the new ServerApp to the known list of ServerApps
				fApplicationsLock.Lock();
				fApplications.AddItem(app.Detach());
				fApplicationsLock.Unlock();
			} else {
				// if everything went well, ServerApp::Run() will notify
				// the client - but since it didn't, we do it here
				BPrivate::LinkSender reply(clientReplyPort);
				reply.StartMessage(status);
				reply.Flush();
			}

			// This is necessary because BPortLink::ReadString allocates memory
			free(appSignature);
			break;
		}

		case AS_DELETE_APP:
		{
			// Delete a ServerApp. Received only from the respective ServerApp
			// when a BApplication asks it to quit.

			// Attached Data:
			// 1) thread_id - thread ID of the ServerApp to be deleted

			thread_id thread = -1;
			if (link.Read<thread_id>(&thread) < B_OK)
				break;

			fApplicationsLock.Lock();

			// Run through the list of apps and nuke the proper one

			int32 count = fApplications.CountItems();
			ServerApp* removeApp = NULL;

			for (int32 i = 0; i < count; i++) {
				ServerApp* app = fApplications.ItemAt(i);

				if (app->Thread() == thread) {
					fApplications.RemoveItemAt(i);
					removeApp = app;
					break;
				}
			}

			fApplicationsLock.Unlock();

			if (removeApp != NULL) {
				ClearWindowCaptures(removeApp->ClientTeam());
				removeApp->Quit(fShutdownSemaphore);
			}

			if (fQuitting && count <= 1) {
				// wait for the last app to die
				acquire_sem_etc(fShutdownSemaphore, fShutdownCount,
					B_RELATIVE_TIMEOUT, 500000);
				PostMessage(kMsgQuitLooper);
			}
			break;
		}

		case AS_ACTIVATE_APP:
		{
			// Someone is requesting to activation of a certain app.

			// Attached data:
			// 1) port_id reply port
			// 2) team_id team

			status_t status;

			// get the parameters
			port_id replyPort;
			team_id team;
			if (link.Read(&replyPort) == B_OK
				&& link.Read(&team) == B_OK)
				status = _ActivateApp(team);
			else
				status = B_ERROR;

			// send the reply
			BPrivate::PortLink replyLink(replyPort);
			replyLink.StartMessage(status);
			replyLink.Flush();
			break;
		}

		case AS_APP_CRASHED:
		case AS_DUMP_ALLOCATOR:
		case AS_DUMP_BITMAPS:
		{
			BAutolock locker(fApplicationsLock);

			team_id team;
			if (link.Read(&team) != B_OK)
				break;

			for (int32 i = 0; i < fApplications.CountItems(); i++) {
				ServerApp* app = fApplications.ItemAt(i);

				if (app->ClientTeam() == team)
					app->PostMessage(code);
			}
			break;
		}

		case AS_EVENT_STREAM_CLOSED:
			_LaunchInputServer();
			break;

		case B_QUIT_REQUESTED:
			// We've been asked to quit, so (for now) broadcast to all
			// test apps to quit. This situation will occur only when the
			// server is compiled as a regular Be application.

			fApplicationsLock.Lock();
			fShutdownSemaphore = create_sem(0, "desktop shutdown");
			fShutdownCount = fApplications.CountItems();
			fApplicationsLock.Unlock();

			fQuitting = true;
			BroadcastToAllApps(AS_QUIT_APP);

			// We now need to process the remaining AS_DELETE_APP messages.
			// We quit the looper when the last app is deleted.

			// if there are no apps to quit, shutdown directly
			if (fShutdownCount == 0)
				PostMessage(kMsgQuitLooper);

			break;

		case AS_ACTIVATE_WORKSPACE:
		{
			int32 index;
			link.Read<int32>(&index);
			if (index == -1)
				index = fPreviousWorkspace;

			bool moveFocusWindow;
			link.Read<bool>(&moveFocusWindow);

			SetWorkspace(index, moveFocusWindow);
			break;
		}

		case AS_TALK_TO_DESKTOP_LISTENER:
		{
			port_id clientReplyPort;
			if (link.Read<port_id>(&clientReplyPort) != B_OK)
				break;

			BPrivate::LinkSender reply(clientReplyPort);
			AutoWriteLocker locker(fWindowLock);
			if (MessageForListener(NULL, link, reply) != true) {
				// unhandled message, at least send an error if needed
				if (link.NeedsReply()) {
					reply.StartMessage(B_ERROR);
					reply.Flush();
				}
			}
			break;
		}

		case AS_SET_UI_COLOR:
		{
			color_which which;
			rgb_color color;

			if (link.Read<color_which>(&which) == B_OK
					&& link.Read<rgb_color>(&color) == B_OK) {

				const char* colorName = ui_color_name(which);
				fPendingColors.SetColor(colorName, color);

				DelayedMessage delayed(AS_SET_UI_COLORS, DM_60HZ_DELAY);
				delayed.AddTarget(MessagePort());
				delayed.SetMerge(DM_MERGE_CANCEL);

				delayed.Attach<bool>(true);
				delayed.Flush();
			}

			break;
		}

		case AS_SET_UI_COLORS:
		{
			bool flushPendingOnly = false;

			if (link.Read<bool>(&flushPendingOnly) != B_OK
				|| (flushPendingOnly &&
						fPendingColors.CountNames(B_RGB_32_BIT_TYPE) == 0)) {
				break;
			}

			if (!flushPendingOnly) {
				// Client wants to set a color map
				color_which which = B_NO_COLOR;
				rgb_color color;

				while (link.Read<color_which>(&which) == B_OK) {
					if (which == B_NO_COLOR) {
						// An optional style follows the color map.
						uint8 theme;
						if (link.Read<uint8>(&theme) == B_OK
							&& theme < BPrivate::kThemeCount) {
							fPendingColors.SetUInt8(BPrivate::kThemeField, theme);
						}
						break;
					}
					if (link.Read<rgb_color>(&color) != B_OK)
						break;

					fPendingColors.SetColor(ui_color_name(which), color);
				}
			}

			_FlushPendingColors();
			break;
		}

		case AS_SET_DARK_MODE:
		{
			bool dark;
			if (link.Read<bool>(&dark) != B_OK)
				break;

			// colors still waiting belong to the current palette
			_FlushPendingColors();

			BMessage colors;
			bool switched;
			{
				LockedDesktopSettings settings(this);
				switched = settings.SetDarkMode(dark, colors);
			}
			if (!switched)
				break;

			// set the other palette; everyone gets B_COLORS_UPDATED
			fPendingColors = colors;
			_FlushPendingColors();
			break;
		}

		// ToDo: Remove this again. It is a message sent by the
		// invalidate_on_exit kernel debugger add-on to trigger a redraw
		// after exiting a kernel debugger session.
		case 'KDLE':
		{
			BRegion dirty;
			dirty.Include(fVirtualScreen.Frame());
			MarkDirty(dirty);
			break;
		}

		default:
			printf("Desktop %d:%s received unexpected code %" B_PRId32 "\n", 0,
				"baron", code);

			if (link.NeedsReply()) {
				// the client is now blocking and waiting for a reply!
				fLink.StartMessage(B_ERROR);
				fLink.Flush();
			}
			break;
	}
}


WindowList&
Desktop::CurrentWindows()
{
	return fWorkspaces[fCurrentWorkspace].Windows();
}


WindowList&
Desktop::AllWindows()
{
	return fAllWindows;
}


Window*
Desktop::WindowForClientLooperPort(port_id port)
{
	ASSERT_MULTI_LOCKED(fWindowLock);

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->ServerWindow()->ClientLooperPort() == port)
			return window;
	}
	return NULL;
}


WindowList&
Desktop::_Windows(int32 index)
{
	ASSERT(index >= 0 && index < kMaxWorkspaces);
	return fWorkspaces[index].Windows();
}


void
Desktop::_FlushPendingColors()
{
	// Update all windows while we are holding the write lock.

	int32 count = fPendingColors.CountNames(B_RGB_32_BIT_TYPE);
	if (count == 0)
		return;

	bool changed[count];
	LockedDesktopSettings settings(this);

	// the colors being replaced, for views to recognize them (BTextView's
	// text in the old text color)
	BMessage previousColors;
	{
		int32 index = 0;
		char* name = NULL;
		type_code type;
		while (fPendingColors.GetInfo(B_RGB_32_BIT_TYPE, index++, &name,
				&type) == B_OK) {
			color_which which = which_ui_color(name);
			if (which != B_NO_COLOR)
				previousColors.AddColor(name, settings.UIColor(which));
		}
	}

	settings.SetUIColors(fPendingColors, &changed[0]);

	int32 index = 0;
	char* name = NULL;
	type_code type = B_RGB_32_BIT_TYPE;
	rgb_color color;
	color_which which = B_NO_COLOR;
	BMessage clientMessage(B_COLORS_UPDATED);
	BMessage clientPrevious;

	while (fPendingColors.GetInfo(type, index, &name, &type) == B_OK) {
		which = which_ui_color(name);
		if (which == B_NO_COLOR || fPendingColors.FindColor(name,
				&color) != B_OK || !changed[index]) {
			++index;
			continue;
		}

		for (Window* window = fAllWindows.FirstWindow(); window != NULL;
				window = window->NextWindow(kAllWindowList)) {
			ColorUpdated(window, which, color);
		}

		// Ensure client only gets list of changed colors
		clientMessage.AddColor(name, color);
		rgb_color previous;
		if (previousColors.FindColor(name, &previous) == B_OK)
			clientPrevious.AddColor(name, previous);
		++index;
	}
	if (!clientPrevious.IsEmpty())
		clientMessage.AddMessage("be:previous colors", &clientPrevious);

	// Notify client applications
	BAutolock appListLock(fApplicationsLock);
	for (int32 index = 0; index < fApplications.CountItems(); ++index) {
		fApplications.ItemAt(index)->SendMessageToClient(&clientMessage);
	}

	fPendingColors.MakeEmpty();

	// A window's shadow goes with how dark the colors are.
	WindowShapesChanged();
}


void
Desktop::_UpdateFloating(int32 previousWorkspace, int32 nextWorkspace,
	Window* mouseEventWindow)
{
	if (previousWorkspace == -1)
		previousWorkspace = fCurrentWorkspace;
	if (nextWorkspace == -1)
		nextWorkspace = previousWorkspace;

	for (Window* floating = fSubsetWindows.FirstWindow(); floating != NULL;
			floating = floating->NextWindow(kSubsetList)) {
		// we only care about app/subset floating windows
		if (floating->Feel() != B_FLOATING_SUBSET_WINDOW_FEEL
			&& floating->Feel() != B_FLOATING_APP_WINDOW_FEEL)
			continue;

		if (fFront != NULL && fFront->IsNormal()
			&& floating->HasInSubset(fFront)) {
			// is now visible
			if (_Windows(previousWorkspace).HasWindow(floating)
				&& previousWorkspace != nextWorkspace
				&& !floating->InSubsetWorkspace(previousWorkspace)) {
				// but no longer on the previous workspace
				_Windows(previousWorkspace).RemoveWindow(floating);
				floating->SetCurrentWorkspace(-1);
			}

			if (!_Windows(nextWorkspace).HasWindow(floating)) {
				// but wasn't before
				_Windows(nextWorkspace).AddWindow(floating,
					floating->Frontmost(_Windows(nextWorkspace).FirstWindow(),
					nextWorkspace));
				floating->SetCurrentWorkspace(nextWorkspace);
				if (mouseEventWindow != fFront)
					_ShowWindow(floating);

				// TODO: put the floating last in the floating window list to
				// preserve the on screen window order
			}
		} else if (_Windows(previousWorkspace).HasWindow(floating)
			&& !floating->InSubsetWorkspace(previousWorkspace)) {
			// was visible, but is no longer

			_Windows(previousWorkspace).RemoveWindow(floating);
			floating->SetCurrentWorkspace(-1);
			_HideWindow(floating);
			floating->ReleaseBuffer();

			if (FocusWindow() == floating)
				SetFocusWindow();
		}
	}
}


/*!	Search the visible windows for a valid back window
	(only desktop windows can't be back windows)
*/
void
Desktop::_UpdateBack()
{
	fBack = NULL;

	for (Window* window = CurrentWindows().FirstWindow(); window != NULL;
			window = window->NextWindow(fCurrentWorkspace)) {
		if (window->IsHidden() || window->Feel() == kDesktopWindowFeel)
			continue;

		fBack = window;
		break;
	}
}


/*!	Search the visible windows for a valid front window
	(only normal and modal windows can be front windows)

	The only place where you don't want to update floating windows is
	during a workspace change - because then you'll call _UpdateFloating()
	yourself.
*/
void
Desktop::_UpdateFront(bool updateFloating)
{
	fFront = NULL;

	for (Window* window = CurrentWindows().LastWindow(); window != NULL;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (window->IsHidden() || window->IsFloating()
			|| !window->SupportsFront())
			continue;

		fFront = window;
		break;
	}

	if (updateFloating)
		_UpdateFloating();
}


void
Desktop::_UpdateFronts(bool updateFloating)
{
	_UpdateBack();
	_UpdateFront(updateFloating);
}


bool
Desktop::_WindowHasModal(Window* window) const
{
	if (window == NULL)
		return false;

	for (Window* modal = fSubsetWindows.FirstWindow(); modal != NULL;
			modal = modal->NextWindow(kSubsetList)) {
		// only visible modal windows count
		if (!modal->IsModal() || modal->IsHidden())
			continue;

		if (modal->HasInSubset(window))
			return true;
	}

	return false;
}


/*!	Determines whether or not the specified \a window can have focus at all.
*/
bool
Desktop::_WindowCanHaveFocus(Window* window) const
{
	return window != NULL
		&& window->InWorkspace(fCurrentWorkspace)
		&& (window->Flags() & B_AVOID_FOCUS) == 0
		&& !_WindowHasModal(window)
		&& !window->IsHidden();
}


/*!	You must at least hold a single window lock when calling this method.
*/
void
Desktop::_WindowChanged(Window* window)
{
	ASSERT_MULTI_LOCKED(fWindowLock);

	BAutolock _(fWorkspacesLock);

	for (uint32 i = fWorkspacesViews.CountItems(); i-- > 0;) {
		WorkspacesView* view = fWorkspacesViews.ItemAt(i);
		view->WindowChanged(window);
	}
}


/*!	You must at least hold a single window lock when calling this method.
*/
void
Desktop::_WindowRemoved(Window* window)
{
	ASSERT_MULTI_LOCKED(fWindowLock);

	BAutolock _(fWorkspacesLock);

	for (uint32 i = fWorkspacesViews.CountItems(); i-- > 0;) {
		WorkspacesView* view = fWorkspacesViews.ItemAt(i);
		view->WindowRemoved(window);
	}
}


/*!	Shows the window on the screen - it does this independently of the
	Window::IsHidden() state.
*/
void
Desktop::_ShowWindow(Window* window, bool affectsOtherWindows)
{
	BRegion background;
	_RebuildClippingForAllWindows(background);
	_SetBackground(background);
	_WindowChanged(window);

	BRegion dirty(window->VisibleRegion());

	if (!affectsOtherWindows) {
		// everything that is now visible in the
		// window needs a redraw, but other windows
		// are not affected, we can call ProcessDirtyRegion()
		// of the window, and don't have to use MarkDirty()
		// When compositing, that is always the case.
		window->ProcessDirtyRegion(dirty);
	} else if (fCompositor.IsSet())
		window->ProcessDirtyRegion(dirty);
	else
		MarkDirty(dirty);

	if (window->ServerWindow()->HasDirectFrameBufferAccess()) {
		window->ServerWindow()->HandleDirectConnection(
			B_DIRECT_START | B_BUFFER_RESET);
	}
}


/*!	Hides the window from the screen - it does this independently of the
	Window::IsHidden() state.
*/
void
Desktop::_HideWindow(Window* window)
{
	if (window->ServerWindow()->IsDirectlyAccessing())
		window->ServerWindow()->HandleDirectConnection(B_DIRECT_STOP);

	// after rebuilding the clipping,
	// this window will not have a visible
	// region anymore, so we need to remember
	// it now
	// (actually that's not true, since
	// hidden windows are excluded from the
	// clipping calculation, but anyways)
	BRegion dirty(window->VisibleRegion());

	BRegion background;
	_RebuildClippingForAllWindows(background);
	_SetBackground(background);
	_WindowChanged(window);

	if (!fCompositor.IsSet())
		MarkDirty(dirty);
}


/*!	Updates the workspaces of all subset windows with regard to the
	specified window.
	If newIndex is not -1, it will move all subset windows that belong to
	the specified window to the new workspace; this form is only called by
	SetWorkspace().
*/
void
Desktop::_UpdateSubsetWorkspaces(Window* window, int32 previousIndex,
	int32 newIndex)
{
	STRACE(("_UpdateSubsetWorkspaces(window %p, %s)\n", window,
		window->Title()));

	// if the window is hidden, the subset windows are up-to-date already
	if (!window->IsNormal() || window->IsHidden())
		return;

	for (Window* subset = fSubsetWindows.FirstWindow(); subset != NULL;
			subset = subset->NextWindow(kSubsetList)) {
		if (subset->Feel() == B_MODAL_ALL_WINDOW_FEEL
			|| subset->Feel() == B_FLOATING_ALL_WINDOW_FEEL) {
			// These windows are always visible on all workspaces,
			// no need to update them.
			continue;
		}

		if (subset->IsFloating()) {
			// Floating windows are inserted and removed to the current
			// workspace as the need arises - they are not handled here
			// but in _UpdateFront()
			continue;
		}

		if (subset->HasInSubset(window)) {
			// adopt the workspace change
			SetWindowWorkspaces(subset, subset->SubsetWorkspaces());
		}
	}
}


/*!	\brief Adds or removes the window to or from the workspaces it's on.
*/
void
Desktop::_ChangeWindowWorkspaces(Window* window, uint32 oldWorkspaces,
	uint32 newWorkspaces)
{
	if (oldWorkspaces == newWorkspaces)
		return;

	// apply changes to the workspaces' window lists

	LockAllWindows();

	// NOTE: we bypass the anchor-mechanism by intention when switching
	// the workspace programmatically.

	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		if (workspace_in_workspaces(i, oldWorkspaces)) {
			// window is on this workspace, is it anymore?
			if (!workspace_in_workspaces(i, newWorkspaces)) {
				_Windows(i).RemoveWindow(window);
				if (fLastWorkspaceFocus[i] == window)
					fLastWorkspaceFocus[i] = NULL;

				if (i == CurrentWorkspace()) {
					// remove its appearance from the current workspace
					window->SetCurrentWorkspace(-1);
					window->ReleaseBuffer();

					if (!window->IsHidden())
						_HideWindow(window);
				}
			}
		} else {
			// window was not on this workspace, is it now?
			if (workspace_in_workspaces(i, newWorkspaces)) {
				_Windows(i).AddWindow(window,
					window->Frontmost(_Windows(i).FirstWindow(), i));

				if (i == CurrentWorkspace()) {
					// make the window visible in current workspace
					window->SetCurrentWorkspace(fCurrentWorkspace);

					if (!window->IsHidden()) {
						// This only affects other windows if this window has
						// floating or modal windows that need to be shown as
						// well
						// TODO: take care of this
						_ShowWindow(window, FrontWindow() == window);
					}
				}
			}
		}
	}

	// If the window is visible only on one workspace, we set it's current
	// position in that workspace (so that WorkspacesView will find us).
	int32 firstWorkspace = -1;
	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		if ((newWorkspaces & (1L << i)) != 0) {
			if (firstWorkspace != -1) {
				firstWorkspace = -1;
				break;
			}
			firstWorkspace = i;
		}
	}
	if (firstWorkspace >= 0)
		window->Anchor(firstWorkspace).position = window->Frame().LeftTop();

	// take care about modals and floating windows
	_UpdateSubsetWorkspaces(window);

	NotifyWindowWorkspacesChanged(window, newWorkspaces);
	WindowListChanged();

	UnlockAllWindows();
}


void
Desktop::_BringWindowsToFront(WindowList& windows, int32 list, bool wereVisible)
{
	// we don't need to redraw what is currently
	// visible of the window
	BRegion clean;

	for (Window* window = windows.FirstWindow(); window != NULL;
			window = window->NextWindow(list)) {
		if (wereVisible)
			clean.Include(&window->VisibleRegion());

		CurrentWindows().AddWindow(window,
			window->Frontmost(CurrentWindows().FirstWindow(),
				fCurrentWorkspace));

		_WindowChanged(window);
	}

	BRegion dummy;
	_RebuildClippingForAllWindows(dummy);

	// redraw what became visible of the window(s)

	BRegion dirty;
	for (Window* window = windows.FirstWindow(); window != NULL;
			window = window->NextWindow(list)) {
		dirty.Include(&window->VisibleRegion());
	}

	dirty.Exclude(&clean);
	// Windows that could be seen before have nothing new to draw.
	if (!fCompositor.IsSet() || !wereVisible)
		MarkDirty(dirty);

	_UpdateFront();

	if (windows.FirstWindow() == fBack || fBack == NULL)
		_UpdateBack();
}


/*!	Returns the last focussed non-hidden subset window belonging to the
	specified \a window.
*/
Window*
Desktop::_LastFocusSubsetWindow(Window* window)
{
	if (window == NULL)
		return NULL;

	for (Window* front = fFocusList.LastWindow(); front != NULL;
			front = front->PreviousWindow(kFocusList)) {
		if (front != window && !front->IsHidden()
			&& window->HasInSubset(front))
			return front;
	}

	return NULL;
}


/*!	\brief Checks whether or not a fake mouse moved message needs to be sent
	to the previous mouse window.

	You need to have the all window lock held when calling this method.
*/
bool
Desktop::_CheckSendFakeMouseMoved(const Window* lastWindowUnderMouse)
{
	Window* window = WindowAt(fLastMousePosition);
	return window != lastWindowUnderMouse;
}


/*!	\brief Sends a fake B_MOUSE_MOVED event to the window under the mouse,
		and also updates the current view under the mouse.

	This has only to be done in case the view changed without mouse movement,
	ie. because of a workspace change, a closing window, or programmatic window
	movement.

	You must not have locked any windows when calling this method.
*/
void
Desktop::_SendFakeMouseMoved(Window* window)
{
	int32 viewToken = B_NULL_TOKEN;
	EventTarget* target = NULL;

	LockAllWindows();

	if (window == NULL)
		window = WindowAt(fLastMousePosition);

	if (window != NULL) {
		BMessage message;
		window->MouseMoved(&message, fLastMousePosition, &viewToken, true,
			true);

		if (viewToken != B_NULL_TOKEN)
			target = &window->EventTarget();
	}

	if (viewToken != B_NULL_TOKEN)
		SetViewUnderMouse(window, viewToken);
	else {
		SetViewUnderMouse(NULL, B_NULL_TOKEN);
		SetCursor(NULL);
	}

	UnlockAllWindows();

	if (target != NULL)
		EventDispatcher().SendFakeMouseMoved(*target, viewToken);
}


Screen*
Desktop::_DetermineScreenFor(BRect frame)
{
	AutoReadLocker _(fScreenLock);

	// TODO: choose the screen depending on where most of the area is
	return fVirtualScreen.ScreenAt(0);
}


/*!	When a window that follows the mouse should do its next step, \a now or
	later. One step for each frame of the display that shows it is all that
	can be seen, and it should show where the mouse is as late as possible:
	shortly before the flush takes its picture. Where that time is not known,
	the steps are a frame apart.

	\param moveDuration How long the last step took.
	\param minInterval The least time between two steps.
*/
bigtime_t
Desktop::NextWindowMoveTime(Window* window, bigtime_t now, bigtime_t lastMove,
	bigtime_t moveDuration, bigtime_t minInterval)
{
	// The wake may come up to half the minimal delay early, and other threads
	// want the lock, too.
	const bigtime_t kSlack = DM_MINIMUM_DELAY;

	bigtime_t flipAt = 0;
	bigtime_t period = 0;
	// The compositor draws its picture a while after the windows moved: the
	// time of the flip does not tell when the step has to be made.
	const bool known = HWInterface()->NextFlip(window->Frame(), now, flipAt,
		period) && !fCompositor.IsSet();
	if (period <= 0)
		period = 13333;
			// 75 Hz

	// Overdue, as the last wake was late or had to wait for the lock? Then the
	// step isn't put off once more for a better time: it could go on like that.
	if (now - lastMove >= max_c(period * 3 / 2, minInterval))
		return now;

	bigtime_t due;
	if (known) {
		const bigtime_t lead = min_c(max_c(1500, moveDuration + 1000),
			period / 2);
		due = flipAt - lead;
		// A step already made for this flip? The next one is for the next.
		if (lastMove >= due - period / 2 && lastMove > flipAt - period)
			due += period;
		else if (due < now && flipAt - now < moveDuration
			&& now - lastMove < period) {
			// too late for this flip
			due += period;
		}
		while (due < lastMove + minInterval - kSlack)
			due += period;
	} else
		due = lastMove + max_c(period, minInterval);

	return due <= now + kSlack / 2 ? now : due;
}


/*!	The window that follows the mouse gets a PendingMouseMove() at that time.
	There is only one such window.
*/
void
Desktop::ScheduleWindowMove(bigtime_t when)
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);

	// There is one on its way already? (One that is long overdue is lost.)
	if (fWindowMoveAt != 0 && fWindowMoveAt <= when
		&& fWindowMoveAt > system_time() - 100000) {
		return;
	}

	DelayedMessage move(kMoveWindow, when, true);
	if (move.AddTarget(MessagePort()) && move.Flush() == B_OK)
		fWindowMoveAt = when;
}


// Each window gets its own retry budget. Share the earliest wake and
// keep no pointers to windows that might disappear before delivery.
void
Desktop::ScheduleBufferRetry(bigtime_t when, bool first)
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);
	if (when >= fBufferRetryAt)
		return;

	if (first && fCompositor.IsSet())
		fCompositor->RequestCacheTrim();

	DelayedMessage retry(kRetryWindowBuffers, when, true);
	if (retry.AddTarget(MessagePort()) && retry.Flush() == B_OK)
		fBufferRetryAt = when;
}


void
Desktop::_RebuildClippingForAllWindows(BRegion& stillAvailableOnScreen)
{
	// the available region on screen starts with the entire screen area
	// each window on the screen will take a portion from that area

	// figure out what the entire screen area is
	stillAvailableOnScreen = fScreenRegion;

	// set clipping of each window
	for (Window* window = CurrentWindows().LastWindow(); window != NULL;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (!window->IsHidden()) {
			window->SetClipping(&stillAvailableOnScreen);
			window->SetScreen(_DetermineScreenFor(window->Frame()));

			if (window->ServerWindow()->IsDirectlyAccessing()) {
				window->ServerWindow()->HandleDirectConnection(
					B_DIRECT_MODIFY | B_CLIPPING_MODIFIED);
			}

			// that windows region is not available on screen anymore
			stillAvailableOnScreen.Exclude(&window->VisibleRegion());
		}
	}

	if (fCompositor.IsSet())
		fCompositor->SceneChanged();
}


void
Desktop::_TriggerWindowRedrawing(BRegion& dirtyRegion, BRegion& exposeRegion,
	int32 previousWorkspace)
{
	// send redraw messages to all windows intersecting the dirty region
	for (Window* window = CurrentWindows().LastWindow(); window != NULL;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (window->IsHidden() || !dirtyRegion.Intersects(window->VisibleRegion().Frame()))
			continue;
		// Composited windows keep even their covered pixels. A common
		// wallpaper can otherwise block the first paint on the new desktop.
		// Clipping changes and content changes still invalidate themselves.
		if (previousWorkspace >= 0 && window->InWorkspace(previousWorkspace)
			&& window->IsBufferReady()
			&& window->Anchor(previousWorkspace).position == window->Frame().LeftTop()
			&& !window->ServerWindow()->HasDirectFrameBufferAccess())
			continue;
		window->ProcessDirtyRegion(dirtyRegion, exposeRegion);
	}
}


void
Desktop::_SetBackground(BRegion& background)
{
	// NOTE: the drawing operation is carried out
	// in the clipping region rebuild, but it is
	// ok actually, because it also avoids trails on
	// moving windows

	// remember the region not covered by any windows
	// and redraw the dirty background
	BRegion dirtyBackground(background);
	dirtyBackground.Exclude(&fBackgroundRegion);
	dirtyBackground.IntersectWith(&background);
	fBackgroundRegion = background;
	if (dirtyBackground.Frame().IsValid()) {
		if (fCompositor.IsSet())
			fCompositor->Composite(compositor_pixels(dirtyBackground,
			HWInterface()->RenderScaleFactor()));
		else if (GetDrawingEngine()->LockParallelAccess()) {
			GetDrawingEngine()->FillRegion(dirtyBackground,
				fWorkspaces[fCurrentWorkspace].Color());

			GetDrawingEngine()->UnlockParallelAccess();
		}
	}
}


//!	The all window lock must be held when calling this function.
void
Desktop::RebuildAndRedrawAfterWindowChange(Window* changedWindow,
	BRegion& dirty)
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);
	if (!changedWindow->IsVisible() || dirty.CountRects() == 0)
		return;

	// The following loop is pretty much a copy of
	// _RebuildClippingForAllWindows(), but will also
	// take care about restricting our dirty region.

	// figure out what the entire screen area is
	BRegion stillAvailableOnScreen(fScreenRegion);

	// set clipping of each window
	for (Window* window = CurrentWindows().LastWindow(); window != NULL;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (!window->IsHidden()) {
			if (window == changedWindow && !fCompositor.IsSet())
				dirty.IntersectWith(&stillAvailableOnScreen);

			window->SetClipping(&stillAvailableOnScreen);
			window->SetScreen(_DetermineScreenFor(window->Frame()));

			if (window->ServerWindow()->IsDirectlyAccessing()) {
				window->ServerWindow()->HandleDirectConnection(
					B_DIRECT_MODIFY | B_CLIPPING_MODIFIED);
			}

			// that windows region is not available on screen anymore
			stillAvailableOnScreen.Exclude(&window->VisibleRegion());
		}
	}

	if (fCompositor.IsSet()) {
		fCompositor->SceneChanged();
		_SetBackground(stillAvailableOnScreen);
		_WindowChanged(changedWindow);

		// Only this window has something new to draw. What it left behind
		// comes from the other windows' buffers.
		// In a stack, only the top window draws.
		changedWindow->TopLayerStackWindow()->ProcessDirtyRegion(dirty, dirty);
		fCompositor->Composite(compositor_pixels(dirty,
			HWInterface()->RenderScaleFactor()));
		return;
	}

	_SetBackground(stillAvailableOnScreen);
	_WindowChanged(changedWindow);

	_TriggerWindowRedrawing(dirty, dirty);
}


bool
Desktop::_IsSafeMode() const
{
	char buffer[32];
	size_t size = sizeof(buffer);
	if (_kern_get_safemode_option(B_SAFEMODE_SAFE_MODE, buffer, &size) != B_OK)
		return false;

	return !strncasecmp(buffer, "true", size) || !strncasecmp(buffer, "yes", size)
		|| !strncasecmp(buffer, "on", size)
		|| !strncasecmp(buffer, "enabled", size);
}


rgb_color
Desktop::CurrentBackgroundColor()
{
	return fWorkspaces[fCurrentWorkspace].Color();
}


//! Suspend all windows with direct access to the frame buffer
void
Desktop::_SuspendDirectFrameBufferAccess()
{
	ASSERT_MULTI_LOCKED(fWindowLock);

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->ServerWindow()->IsDirectlyAccessing())
			window->ServerWindow()->HandleDirectConnection(B_DIRECT_STOP);
	}
}


//! Resume all windows with direct access to the frame buffer
void
Desktop::_ResumeDirectFrameBufferAccess()
{
	ASSERT_MULTI_LOCKED(fWindowLock);

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->IsHidden() || !window->InWorkspace(fCurrentWorkspace))
			continue;

		if (window->ServerWindow()->HasDirectFrameBufferAccess()) {
			window->ServerWindow()->HandleDirectConnection(
				B_DIRECT_START | B_BUFFER_RESET, B_MODE_CHANGED);
		}
	}
}


/*!	The hardware reports a change: a monitor was plugged in or pulled out,
	or the display came back from suspend with its contents lost. The
	monitors are arranged again from what the settings remember, which also
	restores the mode after a resume.
*/
void
Desktop::ScreenChanged(Screen* screen)
{
	AutoWriteLocker windowLocker(fWindowLock);

	_SuspendDirectFrameBufferAccess();

	AutoWriteLocker screenLocker(fScreenLock);
	DisplayLayout before = fDisplays;
	if (screen->HWInterface()->HasDisplayLayout()) {
		if (_ConfigureDisplayLayout(screen->HWInterface(), true) != B_OK)
			screen->SetPreferredMode();
	} else
		screen->SetPreferredMode();
	_RememberScreenMode(screen);
	DisplayLayout after = fDisplays;
	screenLocker.Unlock();

	_MoveWindowsWithDisplays(before, after);
	_ScreenChanged(screen);
	_UpdateCursorDensity();

	_ResumeDirectFrameBufferAccess();
}


/*!	The system cursors are rendered for the screen's pixel density; when it
	changes they are rendered again. The window lock must be held.
*/
void
Desktop::_UpdateCursorDensity()
{
	if (HWInterface() == NULL)
		return;
	int32 renderScale = HWInterface()->RenderScale();
	if (renderScale == fCursorRenderScale)
		return;
	fCursorRenderScale = renderScale;
	fCursorManager.InitializeCursors(
		fSettings->DefaultBoldFont().Size() / 12.0f,
		HWInterface()->RenderScaleFactor());
	ServerCursor* cursor = fCursorManager.GetCursor(B_CURSOR_ID_SYSTEM_DEFAULT);
	if (cursor != NULL)
		HWInterface()->SetCursor(cursor);
}


void
Desktop::_ScreenChanged(Screen* screen)
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);

	// the entire screen is dirty, because we're actually
	// operating on an all new buffer in memory
	BRegion dirty(screen->Frame());

	// update our cached screen region
	BRegion previousScreen(fScreenRegion);
	fScreenRegion.Set(screen->Frame());
	{
		AutoWriteLocker screenLocker(fScreenLock);
		_UpdateDisplays();
		_UpdateInputBounds(screen->Frame());
	}

	if (fCompositor.IsSet())
		fCompositor->DisplaysChanged();

	// windows that would be left where no monitor is come along
	_KeepWindowsOnDisplays(previousScreen);

	BRegion background;
	_RebuildClippingForAllWindows(background);

	fBackgroundRegion.MakeEmpty();
		// makes sure that the complete background is redrawn
	_SetBackground(background);

	// figure out dirty region
	dirty.Exclude(&background);
	_TriggerWindowRedrawing(dirty, dirty);

	// send B_SCREEN_CHANGED to windows on that screen
	_PublishDeviceScale();
	BMessage update(B_SCREEN_CHANGED);
	update.AddInt64("when", real_time_clock_usecs());
	update.AddRect("frame", screen->Frame());
	update.AddInt32("mode", screen->ColorSpace());
	update.AddFloat("device scale", fServerReadOnlyMemory->device_scale);

	fVirtualScreen.UpdateFrame();

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->Screen() == screen)
			window->ServerWindow()->ScreenChanged(&update);
	}
}


// #pragma mark - display layout

/*!	Reads the monitors from the hardware, puts each where the settings say
	(or where a new one goes), and hands the arrangement to the accelerant.
	The screen lock must be held for writing.
*/
status_t
Desktop::_ConfigureDisplayLayout(::HWInterface* interface, bool switchMode)
{
	status_t status = fDisplays.ReadOutputs(interface);
	if (status != B_OK) {
		debug_printf("app_server: reading the displays failed: %s\n",
			strerror(status));
		return status;
	}

	fDisplays.Configure(*fSettings->DisplaysMessage(), false);

	status = _SetDisplayLayout(interface, fDisplays, switchMode);
	// Give custom timings their usual chance first. A missing saved mode
	// should not cost every other monitor its placement and scale. Retry
	// only automatic restoration, never a client's explicit mode change.
	if (status == B_BAD_VALUE
		&& fDisplays.Configure(*fSettings->DisplaysMessage(), false, interface))
		status = _SetDisplayLayout(interface, fDisplays, switchMode);
	if (status != B_OK) {
		debug_printf("app_server: arranging the displays failed: %s\n",
			strerror(status));
		fDisplays.ReadOutputs(interface);
		return status;
	}

	// What the accelerant made of it. This is not stored: the settings keep
	// what the user chose, and an arrangement worked out here may be missing
	// a monitor that is asleep or not answering yet, with the others moved up
	// to fill its place. Remembering that would lose the user's order once
	// the monitor is back.
	fDisplays.ReadOutputs(interface);
	return B_OK;
}


/*!	Hands \a layout to the accelerant, drawn at the densest render scale
	the hardware agrees to: the largest display scale first, which shrinks
	the less scaled displays' regions, down to the smallest, which only
	enlarges. The screen lock must be held for writing.
*/
status_t
Desktop::_SetDisplayLayout(::HWInterface* interface, DisplayLayout& layout,
	bool switchMode)
{
	if (layout.SoleEnabledIndex() < 0 && interface->SoftwareRotation() != 0) {
		status_t status = interface->SetSoftwareRotation(0);
		if (status != B_OK)
			return status;
	}
	std::vector<uint16> renderScales;
	layout.RenderScales(renderScales);

	status_t status = B_ERROR;
	for (size_t i = 0; i < renderScales.size(); i++) {
		layout.SetRenderScale(renderScales[i]);
		std::vector<display_output_config> configs;
		layout.GetConfigs(configs);
		status = interface->SetDisplayLayout(configs.data(), configs.size(),
			switchMode);
		if (status == B_OK)
			return B_OK;
		if (i + 1 < renderScales.size()) {
			debug_printf("app_server: the displays cannot be drawn at %u%%, "
				"trying %u%%\n", renderScales[i], renderScales[i + 1]);
		}
	}
	return status;
}


/*!	Brings the display list in line with the screen. The screen lock must be
	held for writing.
*/
void
Desktop::_UpdateDisplays()
{
	Screen* screen = fVirtualScreen.ScreenAt(0);
	if (screen == NULL || screen->HWInterface() == NULL)
		return;
	::HWInterface* interface = screen->HWInterface();

	if (interface->HasDisplayLayout()
		&& fDisplays.ReadOutputs(interface) == B_OK) {
		if (interface->CanRotateInSoftware())
			fDisplays.SetPanelRotation(interface->SoftwareRotation(), screen->Frame());
		if (fDisplays.Frame() == screen->Frame())
			return;
	}

	// Either the hardware knows nothing of layouts, or a program set a
	// classic mode that drives one monitor with the whole frame buffer.
	monitor_info info;
	bool hasInfo = screen->GetMonitorInfo(info) == B_OK;
	display_mode mode;
	interface->GetMode(&mode);
	fDisplays.SetSingle(screen->Frame(), interface->HasDisplayLayout()
			? 100 : interface->RenderScale(), hasInfo ? &info : NULL,
			&mode.timing);
	if (interface->CanRotateInSoftware())
		fDisplays.SetPanelRotation(interface->SoftwareRotation(), screen->Frame());
}


/*!	Tells input_server where the monitors are, and where the built-in panel
	is that a touch screen is part of (an enabled one, not the lid's while
	it is closed), with the angle its picture is turned by.
*/
void
Desktop::_UpdateInputBounds(BRect frame)
{
	BRegion displays = fDisplays.Region();
	BRect touchScreen;
	int32 rotation = 0;
	for (int32 i = 0; i < fDisplays.CountDisplays(); i++) {
		const DisplayInfo* display = fDisplays.DisplayAt(i);
		if ((display->IsInternal() || i == fDisplays.SoleEnabledIndex())
			&& display->IsEnabled() && !display->lidClosed) {
			touchScreen = display->frame;
			rotation = display->Rotation();
			break;
		}
	}
	gInputManager->UpdateScreenBounds(frame, &displays, touchScreen,
		rotation);
}


void
Desktop::_StoreDisplayLayout()
{
	BMessage saved = *fSettings->DisplaysMessage();
	fDisplays.Store(saved);
	fSettings->SetDisplaysMessage(saved);
}


/*!	Keeps the per-workspace screen configurations pointing at the mode the
	layout produced, so that nothing reverts to a mode remembered for one
	monitor alone.
*/
void
Desktop::_RememberScreenMode(Screen* screen)
{
	if (screen == NULL || !screen->HWInterface()->HasDisplayLayout())
		return;

	display_mode mode;
	screen->GetMode(mode);
	monitor_info info;
	bool hasInfo = screen->GetMonitorInfo(info) == B_OK;

	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		fWorkspaces[i].CurrentScreenConfiguration().Set(screen->ID(),
			hasInfo ? &info : NULL, screen->Frame(), mode);
		fWorkspaces[i].StoredScreenConfiguration().Set(screen->ID(),
			hasInfo ? &info : NULL, screen->Frame(), mode);
		BMessage settings;
		fWorkspaces[i].StoreConfiguration(settings);
		fSettings->SetWorkspacesMessage(i, settings);
	}
	fSettings->Save(kWorkspacesSettings);
}


/*!	After the monitors changed, a window can find itself where nothing is
	shown any more. Such windows are moved onto the monitor nearest to where
	they were. Windows that were out of sight before already stay there:
	programs put the windows they do not want seen far outside the screen.
	The window lock must be held for writing.
*/
void
Desktop::_KeepWindowsOnDisplays(const BRegion& previousScreen)
{
	BRegion displays;
	{
		AutoReadLocker screenLocker(fScreenLock);
		displays = fDisplays.Region();
	}
	if (displays.CountRects() == 0)
		return;

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->IsHidden() || !window->InWorkspace(fCurrentWorkspace)
			|| window->Feel() == kDesktopWindowFeel
			|| window->IsOffscreenWindow()
			|| window->TopLayerStackWindow() != window)
			continue;

		BRect frame = _DecoratedFrame(window);
		if (_IsOnDisplays(frame, displays)
			|| !previousScreen.Intersects(frame))
			continue;

		BRect area;
		{
			AutoReadLocker screenLocker(fScreenLock);
			const DisplayInfo* target = fDisplays.DisplayFor(frame);
			if (target == NULL)
				continue;
			area = target->frame;
		}
		_PlaceWindow(window, _FitOnDisplay(window, window->Frame(), area));
	}
}


/*!	A window about to be shown where no monitor is, but where one of the
	monitors the settings remember was, belongs on that monitor: it goes
	where that monitor is now, or, when it is not connected, onto the main
	display, to return once it is. This is how a window comes up that a
	program put back where it was last, on a monitor since unplugged.
	A window within the screen, but beside a smaller monitor where none
	shows it, goes onto the nearest one. Windows that are out of sight
	elsewhere stay there. The window lock must be held for writing.
*/
void
Desktop::_BringOntoDisplays(Window* window)
{
	if (window->Feel() == kDesktopWindowFeel || window->IsOffscreenWindow()
		|| window->TopLayerStackWindow() != window)
		return;

	BRect frame = window->Frame();
	BRect decorated = _DecoratedFrame(window);
	BString key;
	BRect remembered;
	BRect target = frame;
	BRect area;
	bool away = false;
	{
		AutoReadLocker screenLocker(fScreenLock);
		BRegion displays = fDisplays.Region();
		if (displays.CountRects() == 0 || _IsOnDisplays(decorated, displays))
			return;

		const DisplayInfo* display;
		if (DisplayLayout::RememberedDisplayFor(*fSettings->DisplaysMessage(),
				frame, key, remembered)) {
			display = fDisplays.DisplayByKey(key);
			if (display != NULL) {
				// that monitor is here, just somewhere else in the
				// arrangement
				target.OffsetBy(display->frame.LeftTop()
					- remembered.LeftTop());
			} else {
				display = fDisplays.PrimaryDisplay();
				away = true;
			}
		} else if (fDisplays.Frame().Intersects(decorated))
			display = fDisplays.DisplayFor(decorated);
		else
			return;
		if (display == NULL)
			return;
		area = display->frame;
	}

	if (away)
		_SendWindowAway(window, key, remembered, area);
	else
		_PlaceWindow(window, _FitOnDisplay(window, target, area));
}


/*!	When monitors are rearranged or rescaled, the windows on each one go
	along with it, keeping their place on it: swapping two monitors swaps
	their windows, and a monitor that got smaller in desktop pixels keeps
	its windows in proportion. The windows of a monitor that went away move
	onto the main display, and back once that monitor returns, unless they
	were moved meanwhile. Hidden windows and those of other workspaces are
	moved as well, so that they come up where they belong.
	The window lock must be held for writing.
*/
void
Desktop::_MoveWindowsWithDisplays(const DisplayLayout& before,
	const DisplayLayout& after)
{
	BRegion displaysBefore = before.Region();

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		if (window->Feel() == kDesktopWindowFeel
			|| window->IsOffscreenWindow()
			|| window->TopLayerStackWindow() != window)
			continue;

		BRect frame = window->Frame();

		if (window->HasHomeDisplay()) {
			const DisplayInfo* home = after.DisplayByKey(
				window->HomeDisplay());
			if (window->AwayFrame() != frame)
				window->ForgetHomeDisplay();
			else if (home != NULL) {
				BRect target = window->HomeFrame().OffsetByCopy(
					home->frame.LeftTop());
				_PlaceWindow(window,
					_FitOnDisplay(window, target, home->frame));
				window->ForgetHomeDisplay();
				continue;
			}
		}

		// windows nobody could see before stay out of sight
		if (!displaysBefore.Intersects(_DecoratedFrame(window)))
			continue;

		const DisplayInfo* was = before.DisplayFor(frame);
		if (was == NULL)
			continue;
		const DisplayInfo* now = after.DisplayByID(was->id);
		if (now != NULL && (!now->IsEnabled() || now->IsMirror()
				|| now->key != was->key))
			now = NULL;

		if (now == NULL) {
			// its monitor went away
			const DisplayInfo* target = after.PrimaryDisplay();
			if (target == NULL)
				continue;
			if (window->HasHomeDisplay()) {
				// away already, from another monitor, which it still
				// returns to
				BRect away = _FitOnDisplay(window,
					_Proportional(frame, was->frame, target->frame),
					target->frame);
				_PlaceWindow(window, away);
				window->SetAwayFrame(window->Frame());
			} else
				_SendWindowAway(window, was->key, was->frame, target->frame);
			continue;
		}

		if (now->frame == was->frame)
			continue;

		_PlaceWindow(window, _Proportional(frame, was->frame, now->frame));
		if (window->HasHomeDisplay())
			window->SetAwayFrame(window->Frame());
	}
}


/*!	Moves \a window from the monitor it was on, whose place in the desktop
	was \a from, onto \a to, at the same place in proportion, and remembers
	the monitor by its \a key, to return to it.
*/
void
Desktop::_SendWindowAway(Window* window, const BString& key, BRect from,
	BRect to)
{
	BRect frame = window->Frame();
	_PlaceWindow(window,
		_FitOnDisplay(window, _Proportional(frame, from, to), to));
	window->SetHomeDisplay(key, frame.OffsetByCopy(-from.left, -from.top),
		window->Frame());
}


/*!	Moves and sizes \a window to \a frame, also when it is hidden or on
	another workspace, where it keeps the new place too. The caller takes
	care of the screen. The window lock must be held for writing.
*/
void
Desktop::_PlaceWindow(Window* window, BRect frame)
{
	BPoint previous = window->Frame().LeftTop();

	int32 width = frame.IntegerWidth() - window->Frame().IntegerWidth();
	int32 height = frame.IntegerHeight() - window->Frame().IntegerHeight();
	if (width != 0 || height != 0) {
		BRegion dirty;
		window->ResizeBy(width, height, window->IsVisible() ? &dirty : NULL);
		NotifyWindowResized(window);
	}

	int32 dx = (int32)roundf(frame.left - window->Frame().left);
	int32 dy = (int32)roundf(frame.top - window->Frame().top);
	if (dx != 0 || dy != 0) {
		window->MoveBy(dx, dy);
		NotifyWindowMoved(window);
	}

	for (int32 i = 0; i < kMaxWorkspaces; i++) {
		if (window->InWorkspace(i) && window->Anchor(i).position == previous)
			window->Anchor(i).position = window->Frame().LeftTop();
	}
}


/*!	\a frame, moved, and shrunk if it has to be and the window's size limits
	allow it, so that the window with its border and tab lies within \a area.
	When it cannot, the tab, which it is moved by, stays on it.
*/
BRect
Desktop::_FitOnDisplay(Window* window, BRect frame, BRect area)
{
	BRect current = window->Frame();
	BRect decorated = _DecoratedFrame(window);
	float left = current.left - decorated.left;
	float top = current.top - decorated.top;
	float right = decorated.right - current.right;
	float bottom = decorated.bottom - current.bottom;

	int32 minWidth, maxWidth, minHeight, maxHeight;
	window->GetSizeLimits(&minWidth, &maxWidth, &minHeight, &maxHeight);
	float width = std::min(frame.Width(), area.Width() - left - right);
	float height = std::min(frame.Height(), area.Height() - top - bottom);
	frame.right = frame.left + roundf(std::max(width, (float)minWidth));
	frame.bottom = frame.top + roundf(std::max(height, (float)minHeight));

	float dx = 0, dy = 0;
	if (frame.right + right > area.right)
		dx = area.right - right - frame.right;
	if (frame.left - left + dx < area.left)
		dx = area.left + left - frame.left;
	if (frame.bottom + bottom > area.bottom)
		dy = area.bottom - bottom - frame.bottom;
	if (frame.top - top + dy < area.top)
		dy = area.top + top - frame.top;
	frame.OffsetBy(roundf(dx), roundf(dy));
	return frame;
}


// #pragma mark - sheets


/*!	Attaches \a sheet below the tab of \a parent, or detaches it from its
	parent when that is \c NULL. A window has one sheet at a time: a hidden
	one gives way to a new one. The window lock must be held for writing.
*/
status_t
Desktop::SetSheetParent(Window* sheet, Window* parent)
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);

	Window* previous = sheet->SheetParent();
	if (parent == previous)
		return B_OK;

	if (parent != NULL) {
		if (parent == sheet || sheet->Sheet() != NULL
			|| parent->SheetParent() != NULL || !parent->IsNormal()
			|| parent->IsOffscreenWindow() || sheet->IsOffscreenWindow()
			|| parent->ServerWindow()->App() != sheet->ServerWindow()->App())
			return B_BAD_VALUE;
		Window* other = parent->Sheet();
		if (other != NULL) {
			if (!other->IsHidden() || other->SheetAnimation() != 0)
				return B_BUSY;
			SetSheetParent(other, NULL);
		}
	}

	BRegion dirty(sheet->VisibleRegion());

	if (previous != NULL) {
		if (sheet->SheetAnimation() < 0 && sheet->ShowLevel() > 0
			&& !sheet->IsHidden()) {
			// it was on its way out: it is gone now
			sheet->SetSheetAnimation(0, 0);
			HideWindow(sheet);
		}
		bool hiddenWithParent = sheet->IsSheetHiddenWithParent();
		sheet->SetSheetParent(NULL);
		if (hiddenWithParent && sheet->ShowLevel() <= 0)
			ShowWindow(sheet);
		_UndimSheetParent(previous);
	}

	if (parent != NULL) {
		sheet->SetSheetParent(parent);
		if (!sheet->IsHidden()) {
			// attached while it is shown: in place at once
			_PlaceSheet(sheet, 1.0f);
			_DimSheetParent(sheet);
		}
	}

	if (!sheet->IsHidden()) {
		// it is clipped differently now
		BRegion background;
		_RebuildClippingForAllWindows(background);
		_SetBackground(background);
		dirty.Include(&sheet->VisibleRegion());
		MarkDirty(dirty);
	}
	return B_OK;
}


/*!	Starts the sheet sliding out (\a direction 1) or back in (-1): its
	ServerWindow takes the steps (AS_SHEET_ANIMATION_STEP), and hides it
	when it is all in. The window lock must be held for writing.
*/
void
Desktop::StartSheetAnimation(Window* sheet, int32 direction)
{
	bool running = sheet->SheetAnimation() != 0;
	sheet->SetSheetAnimation(direction,
		running ? sheet->SheetStepTime() : system_time());
	if (running)
		return;

	DelayedMessage step(AS_SHEET_ANIMATION_STEP, DM_MINIMUM_DELAY);
	step.AddTarget(sheet->ServerWindow()->MessagePort());
	step.SetMerge(DM_MERGE_CANCEL);
	step.Flush();
}


/*!	One frame of a sheet's slide: it moves on by as much as the time since
	the last one asks for, and the parent's dimming follows. A sheet coming
	out waits for its client to draw what the last step uncovered (for a
	while), so that its content slides down with it. The window lock must be
	held for writing.
*/
bigtime_t
Desktop::StepSheetAnimation(Window* sheet)
{
	int32 direction = sheet->SheetAnimation();
	if (direction == 0)
		return -1;

	Window* parent = sheet->SheetParent();
	if (parent == NULL || !sheet->IsVisible() || !parent->IsVisible()) {
		FinishSheetAnimation(sheet);
		return -1;
	}

	bigtime_t now = system_time();
	bigtime_t elapsed = now - sheet->SheetStepTime();
	if (direction > 0 && sheet->NeedsUpdate() && elapsed < kSheetClientWait)
		return kSheetClientPoll;
	if (elapsed > 2 * kSheetFrameTime)
		elapsed = 2 * kSheetFrameTime;
	sheet->SetSheetStepTime(now);

	// the slide decelerates as the sheet comes out (an ease-out cubic), and
	// goes back in along the same curve
	float linear = 1.0f - cbrtf(1.0f - sheet->SheetPosition());
	linear += direction * (float)elapsed / (direction > 0
		? kSheetOpenDuration : kSheetCloseDuration);
	bool done = false;
	if (linear >= 1.0f) {
		linear = 1.0f;
		done = direction > 0;
	} else if (linear <= 0.0f) {
		linear = 0.0f;
		done = direction < 0;
	}
	float remaining = 1.0f - linear;
	_PlaceSheet(sheet, 1.0f - remaining * remaining * remaining);
	_DimSheetParent(sheet);

	if (!done)
		return kSheetFrameTime;

	FinishSheetAnimation(sheet);
	return -1;
}


/*!	Ends the sheet's slide where it was going: out and attached, or in and
	hidden (unless its client wants it shown again by now). The window lock
	must be held for writing.
*/
void
Desktop::FinishSheetAnimation(Window* sheet)
{
	int32 direction = sheet->SheetAnimation();
	sheet->SetSheetAnimation(0, 0);

	Window* parent = sheet->SheetParent();
	if (direction == 0 || parent == NULL)
		return;

	if (direction < 0 && sheet->ShowLevel() > 0) {
		HideWindow(sheet);
		return;
	}

	_PlaceSheet(sheet, 1.0f);
	_DimSheetParent(sheet);
	if (parent->BufferInterface() == NULL && parent->IsVisible()) {
		// The dimming came in steps, each rounded: the parent draws once
		// more, dimmed exactly as everything it draws from now on.
		BRegion dirty(parent->VisibleContentRegion());
		parent->ProcessDirtyRegion(dirty, BRegion());
	}
}


/*!	Puts the sheet below the top of its parent's content, centered, as far
	out as \a position says: at 0 all of it is still above, under the tab.
*/
void
Desktop::_PlaceSheet(Window* sheet, float position)
{
	Window* parent = sheet->SheetParent();
	if (parent == NULL)
		return;

	if (position < 0)
		position = 0;
	else if (position > 1)
		position = 1;
	sheet->SetSheetPosition(position);

	BRect parentFrame = parent->Frame();
	BRect frame = sheet->Frame();
	BRect decorated = _DecoratedFrame(sheet);

	float left = roundf(parentFrame.left
		+ (parentFrame.Width() - frame.Width()) / 2);
	float shownTop = parentFrame.top;
	float hiddenTop = shownTop - (decorated.bottom - frame.top) - 1;
	float top = roundf(hiddenTop + (shownTop - hiddenTop) * position);

	bool placing = fPlacingSheet;
	fPlacingSheet = true;
	MoveWindowBy(sheet, left - frame.left, top - frame.top);
	fPlacingSheet = placing;
}


//!	The parent of the sheet is as dark as the sheet is far out.
void
Desktop::_DimSheetParent(Window* sheet)
{
	Window* parent = sheet->SheetParent();
	if (parent == NULL)
		return;

	// Never quite 256 while there is a sheet: that is for
	// _UndimSheetParent(), which restores the original colors.
	parent->SetContentDim(std::min((uint32)255, 256
		- (uint32)roundf((256 - kSheetDim) * sheet->SheetPosition())));
}


//!	Only the classic path needs a repaint to restore the original colors.
void
Desktop::_UndimSheetParent(Window* parent)
{
	if (parent->ContentDim() == 256)
		return;

	parent->SetContentDim(256);
	if (parent->BufferInterface() == NULL && parent->IsVisible()) {
		BRegion dirty(parent->VisibleContentRegion());
		parent->ProcessDirtyRegion(dirty, BRegion());
	}
}


/*!	The window's frame with its border and tab.
*/
/*static*/ BRect
Desktop::_DecoratedFrame(Window* window)
{
	BRect frame = window->Frame();
	::Decorator* decorator = window->Decorator();
	if (decorator != NULL) {
		if (decorator->TitleBarRect().IsValid())
			frame = frame | decorator->TitleBarRect();
		if (decorator->BorderRect().IsValid())
			frame = frame | decorator->BorderRect();
	}
	return frame;
}


/*!	Whether enough of a window is on the monitors to grab it: some of its
	title bar, or of its border.
*/
/*static*/ bool
Desktop::_IsOnDisplays(BRect decoratedFrame, const BRegion& displays)
{
	BRegion visible(decoratedFrame);
	visible.IntersectWith(&displays);
	BRect visibleFrame = visible.Frame();
	return visibleFrame.IsValid()
		&& visibleFrame.Width() >= std::min(64.0f, decoratedFrame.Width())
		&& visibleFrame.Height() >= std::min(32.0f, decoratedFrame.Height());
}


/*!	\a frame, which is on \a from, at the same place in proportion on \a to.
*/
/*static*/ BRect
Desktop::_Proportional(BRect frame, BRect from, BRect to)
{
	float scaleX = (to.Width() + 1) / (from.Width() + 1);
	float scaleY = (to.Height() + 1) / (from.Height() + 1);
	return frame.OffsetToCopy(
		roundf(to.left + (frame.left - from.left) * scaleX),
		roundf(to.top + (frame.top - from.top) * scaleY));
}


status_t
Desktop::GetDisplayLayout(BMessage& layout)
{
	AutoReadLocker _(fScreenLock);

	::HWInterface* interface = HWInterface();
	if (interface == NULL)
		return B_NO_INIT;

	status_t status = fDisplays.Archive(layout,
		interface->HasDisplayLayout() ? interface : NULL);
	if (status != B_OK)
		return status;

	layout.AddRect("screen frame", fVirtualScreen.Frame());
	layout.AddBool("has layout", interface->HasDisplayLayout());
	layout.AddBool("lid closed", fDisplays.LidClosed());
	layout.AddBool("zoom to display", fSettings->ZoomToDisplay());
	return B_OK;
}


/*!	Applies an arrangement a client asks for, see DisplayLayout::ApplyRequest
	for the message. It is remembered for the monitors involved.
	A request with a "lid closed" bool instead comes from power_daemon when
	the lid is closed or opened, see SetLidClosed().
*/
status_t
Desktop::SetDisplayLayout(const BMessage& request)
{
	bool lidClosed;
	if (request.FindBool("lid closed", &lidClosed) == B_OK) {
		SetLidClosed(lidClosed);
		return B_OK;
	}
	int32 rotation;
	if (request.FindInt32("rotation", &rotation) == B_OK) {
		// the built-in panel's, unless an "id" says which display
		return SetDisplayRotation((uint32)request.GetInt32("id", -1),
			rotation);
	}

	AutoWriteLocker _(fWindowLock);

	Screen* screen = fVirtualScreen.ScreenAt(0);
	if (screen == NULL || HWInterface() == NULL)
		return B_NO_INIT;

	_SuspendDirectFrameBufferAccess();

	status_t status;
	DisplayLayout before;
	DisplayLayout after;
	{
		AutoWriteLocker screenLocker(fScreenLock);
		before = fDisplays;

		DisplayLayout layout = fDisplays;
		status = layout.ApplyRequest(request);
		if (status == B_OK && !HWInterface()->HasDisplayLayout()) {
			// One monitor, scaled in software: the scale is all that can
			// change.
			const DisplayInfo* display = layout.DisplayAt(0);
			status = display != NULL
				? HWInterface()->SetRenderScale(display->scale)
				: B_BAD_VALUE;
			if (status == B_OK) {
				fVirtualScreen.UpdateFrame();
				fDisplays = layout;
				_UpdateDisplays();
				_StoreDisplayLayout();
			}
		} else if (status == B_OK) {
			status = _SetDisplayLayout(HWInterface(), layout, true);
			if (status == B_OK) {
				fDisplays = layout;
				fDisplays.ReadOutputs(HWInterface());
				_StoreDisplayLayout();
				_RememberScreenMode(screen);
			}
		}
		after = fDisplays;
	}

	if (status == B_OK) {
		_MoveWindowsWithDisplays(before, after);
		_ScreenChanged(screen);
		_UpdateCursorDensity();
	}

	_ResumeDirectFrameBufferAccess();
	return status;
}


/*!	Clamshell mode: while the lid is closed, the built-in panel is turned off
	and left out of the desktop as long as another monitor shows it; its
	windows go to the other monitors and come back when the lid is opened.
	Without another monitor nothing changes (the machine goes to sleep, or
	the panel is turned off, as the power settings say).
*/
void
Desktop::SetLidClosed(bool closed)
{
	Screen* screen;
	bool changed;
	{
		AutoWriteLocker screenLocker(fScreenLock);
		if (fDisplays.LidClosed() == closed)
			return;
		screen = fVirtualScreen.ScreenAt(0);
		if (screen == NULL || screen->HWInterface() == NULL
			|| !screen->HWInterface()->HasDisplayLayout()) {
			fDisplays.SetLidClosed(closed);
			return;
		}

		// Only rearrange when it leaves a panel out, or brings one back.
		DisplayLayout probe = fDisplays;
		probe.SetLidClosed(closed);
		changed = probe.ReadOutputs(screen->HWInterface()) == B_OK
			&& probe.HasClosedPanel() != fDisplays.HasClosedPanel();

		// The panel comes back to the place it has now when the lid is
		// opened, also when the arrangement was never saved.
		if (changed && closed
			&& !fDisplays.IsRemembered(*fSettings->DisplaysMessage()))
			_StoreDisplayLayout();
		fDisplays.SetLidClosed(closed);
	}

	syslog(LOG_INFO, "app_server: lid %s%s\n", closed ? "closed" : "opened",
		changed ? (closed ? ", built-in display off" : ", built-in display on")
			: "");
	if (changed)
		ScreenChanged(screen);
}


/*! Rotate the built-in or sole panel. Hardware half-turns also work in an
	extended desktop. The software path rotates a single scanout surface.
*/
status_t
Desktop::SetDisplayRotation(uint32 id, int32 degrees)
{
	if (degrees < 0 || degrees >= 360 || degrees % 90 != 0)
		return B_BAD_VALUE;

	AutoWriteLocker windowLocker(fWindowLock);
	Screen* screen = fVirtualScreen.ScreenAt(0);
	if (screen == NULL || screen->HWInterface() == NULL)
		return B_NO_INIT;
	::HWInterface* interface = screen->HWInterface();
	status_t status = B_UNSUPPORTED;
	{
		AutoWriteLocker screenLocker(fScreenLock);
		int32 sole = fDisplays.SoleEnabledIndex();
		const DisplayInfo* display = fDisplays.DisplayByID(id);
		if (id == ~(uint32)0) {
			display = sole >= 0 ? fDisplays.DisplayAt(sole) : NULL;
			if (display == NULL) {
				for (int32 i = 0; i < fDisplays.CountDisplays(); i++) {
					const DisplayInfo* candidate = fDisplays.DisplayAt(i);
					if (candidate->IsInternal() && candidate->IsEnabled()) {
						display = candidate;
						break;
					}
				}
			}
		}
		if (display == NULL)
			return degrees == 0 ? B_OK : B_ENTRY_NOT_FOUND;
		if (display->Rotation() == degrees)
			return B_OK;

		_SuspendDirectFrameBufferAccess();
		bool hardware = (display->flags & B_DISPLAY_OUTPUT_CAN_ROTATE) != 0;
		if (hardware && degrees % 180 == 0) {
			status = interface->SetDisplayOutputRotation(display->id, degrees);
			if (status == B_OK) {
				status = interface->SetSoftwareRotation(0);
				if (status != B_OK)
					interface->SetDisplayOutputRotation(display->id, 0);
			}
		}
		if (status != B_OK && sole >= 0 && display == fDisplays.DisplayAt(sole)) {
			bool inverted = (display->flags & B_DISPLAY_OUTPUT_ROTATED_180) != 0;
			if (!inverted || interface->SetDisplayOutputRotation(display->id, 0) == B_OK) {
				status = interface->SetSoftwareRotation(degrees);
				if (status != B_OK && inverted)
					interface->SetDisplayOutputRotation(display->id, 180);
			}
		}
	}
	if (status == B_OK)
		_ScreenChanged(screen);
	_ResumeDirectFrameBufferAccess();
	return status;
}


/*!	The frame of the monitor most of \a frame is on. With \a forZoom, the
	whole screen instead when the user turned zooming to one monitor off.
*/
BRect
Desktop::DisplayFrameFor(BRect frame, bool forZoom)
{
	AutoReadLocker _(fScreenLock);

	if (forZoom && !fSettings->ZoomToDisplay())
		return fVirtualScreen.Frame();

	// an invalid frame asks for the main display
	const DisplayInfo* display = frame.IsValid()
		? fDisplays.DisplayFor(frame) : fDisplays.PrimaryDisplay();
	if (display == NULL)
		return fVirtualScreen.Frame();
	return display->frame;
}


/*!	\brief activate one of the app's windows.
*/
status_t
Desktop::_ActivateApp(team_id team)
{
	// search for an unhidden window in the current workspace

	AutoWriteLocker locker(fWindowLock);

	for (Window* window = CurrentWindows().LastWindow(); window != NULL;
			window = window->PreviousWindow(fCurrentWorkspace)) {
		if (!window->IsHidden() && window->IsNormal()
			&& window->ServerWindow()->ClientTeam() == team) {
			ActivateWindow(window);
			return B_OK;
		}
	}

	// search for an unhidden window to give focus to

	for (Window* window = fAllWindows.FirstWindow(); window != NULL;
			window = window->NextWindow(kAllWindowList)) {
		// if window is a normal window of the team, and not hidden,
		// we've found our target
		if (!window->IsHidden() && window->IsNormal()
			&& window->ServerWindow()->ClientTeam() == team) {
			ActivateWindow(window);
			return B_OK;
		}
	}

	// TODO: we cannot maximize minimized windows here (with the window lock
	// write locked). To work-around this, we could forward the request to
	// the ServerApp of this team - it maintains its own window list, and can
	// therefore call ActivateWindow() without holding the window lock.
	return B_BAD_VALUE;
}


void
Desktop::_SetCurrentWorkspaceConfiguration()
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);

	status_t status = fDirectScreenLock.LockWithTimeout(1000000L);
	if (status != B_OK) {
		// The application having the direct screen lock didn't give it up in
		// time, make it crash
		syslog(LOG_ERR, "Team %" B_PRId32 " did not give up its direct screen "
			"lock.\n", fDirectScreenTeam);

		debug_thread(fDirectScreenTeam);
		fDirectScreenTeam = -1;
	} else
		fDirectScreenLock.Unlock();

	AutoWriteLocker _(fScreenLock);

	uint32 changedScreens;
	fVirtualScreen.SetConfiguration(*this,
		fWorkspaces[fCurrentWorkspace].StoredScreenConfiguration(),
		fWorkspaces[fCurrentWorkspace].CurrentScreenConfiguration(),
		&changedScreens);

	for (int32 i = 0; changedScreens != 0; i++, changedScreens /= 2) {
		if ((changedScreens & (1 << i)) != 0)
			_ScreenChanged(fVirtualScreen.ScreenAt(i));
	}
}


/*!	Changes the current workspace to the one specified by \a index.
	You must hold the all window lock when calling this method.
*/
void
Desktop::_SetWorkspace(int32 index, bool moveFocusWindow)
{
	ASSERT_MULTI_WRITE_LOCKED(fWindowLock);

	int32 previousIndex = fCurrentWorkspace;
	rgb_color previousColor = fWorkspaces[fCurrentWorkspace].Color();
	bool movedMouseEventWindow = false;
	Window* movedWindow = NULL;
	if (moveFocusWindow) {
		if (fMouseEventWindow != NULL)
			movedWindow = fMouseEventWindow;
		else
			movedWindow = FocusWindow();
	}

	if (movedWindow != NULL) {
		if (movedWindow->IsNormal()) {
			if (!movedWindow->InWorkspace(index)) {
				// The window currently being dragged will follow us to this
				// workspace if it's not already on it.
				// But only normal windows are following
				uint32 oldWorkspaces = movedWindow->Workspaces();

				WindowStack* stack = movedWindow->GetWindowStack();
				if (stack != NULL) {
					for (int32 s = 0; s < stack->CountWindows(); s++) {
						Window* stackWindow = stack->LayerOrder().ItemAt(s);

						_Windows(previousIndex).RemoveWindow(stackWindow);
						_Windows(index).AddWindow(stackWindow,
							stackWindow->Frontmost(
								_Windows(index).FirstWindow(), index));

						// send B_WORKSPACES_CHANGED message
						stackWindow->WorkspacesChanged(oldWorkspaces,
							stackWindow->Workspaces());
					}
				}
				// TODO: subset windows will always flicker this way

				movedMouseEventWindow = true;

				NotifyWindowWorkspacesChanged(movedWindow,
					movedWindow->Workspaces());
			} else {
				// make sure it's frontmost
				_Windows(index).RemoveWindow(movedWindow);
				_Windows(index).AddWindow(movedWindow,
					movedWindow->Frontmost(_Windows(index).FirstWindow(),
					index));
			}
		}

		movedWindow->Anchor(index).position = movedWindow->Frame().LeftTop();
	}

	if (movedWindow == NULL || movedWindow->InWorkspace(previousIndex))
		fLastWorkspaceFocus[previousIndex] = FocusWindow();
	else
		fLastWorkspaceFocus[previousIndex] = NULL;

	// build region of windows that are no longer visible in the new workspace

	BRegion dirty;

	for (Window* window = CurrentWindows().FirstWindow();
			window != NULL; window = window->NextWindow(previousIndex)) {
		// store current position in Workspace anchor
		window->Anchor(previousIndex).position = window->Frame().LeftTop();

		if (!window->IsHidden()
			&& window->ServerWindow()->IsDirectlyAccessing())
			window->ServerWindow()->HandleDirectConnection(B_DIRECT_STOP);

		window->WorkspaceActivated(previousIndex, false);

		if (window->InWorkspace(index))
			continue;

		if (!window->IsHidden()) {
			// this window will no longer be visible
			dirty.Include(&window->VisibleRegion());
		}

		window->SetCurrentWorkspace(-1);
		// Like a hidden window, it redraws when it can be seen again.
		window->ReleaseBuffer();
	}

	fPreviousWorkspace = fCurrentWorkspace;
	fCurrentWorkspace = index;
	WindowListChanged();

	// Change the display modes, if needed
	_SetCurrentWorkspaceConfiguration();

	// Show windows, and include them in the changed region - but only
	// those that were not visible before (or whose position changed)

	WindowList windows(kWorkingList);
	BList previousRegions;

	for (Window* window = _Windows(index).FirstWindow();
			window != NULL; window = window->NextWindow(index)) {
		BPoint position = window->Anchor(index).position;

		window->SetCurrentWorkspace(index);

		if (window->IsHidden())
			continue;

		if (position == kInvalidWindowPosition) {
			// if you enter a workspace for the first time, the position
			// of the window in the previous workspace is adopted
			position = window->Frame().LeftTop();
				// TODO: make sure the window is still on-screen if it
				//	was before!
		}

		if (!window->InWorkspace(previousIndex)) {
			// This window was not visible before, make sure its frame
			// is up-to-date
			if (window->Frame().LeftTop() != position) {
				BPoint offset = position - window->Frame().LeftTop();
				window->MoveBy((int32)offset.x, (int32)offset.y);
			}
			_BringOntoDisplays(window);
			continue;
		}

		if (window->Frame().LeftTop() != position) {
			// the window was visible before, but its on-screen location changed
			BPoint offset = position - window->Frame().LeftTop();
			MoveWindowBy(window, offset.x, offset.y);
				// TODO: be a bit smarter than this...
		} else {
			// We need to remember the previous visible region of the
			// window if they changed their order
			ObjectDeleter<BRegion> region(new (std::nothrow)
				BRegion(window->VisibleRegion()));
			if (region.IsSet()) {
				if (previousRegions.AddItem(region.Detach()))
					windows.AddWindow(window);
			}
		}
	}

	_UpdateFronts(false);
	_UpdateFloating(previousIndex, index,
		movedMouseEventWindow ? movedWindow : NULL);

	BRegion stillAvailableOnScreen;
	_RebuildClippingForAllWindows(stillAvailableOnScreen);
	_SetBackground(stillAvailableOnScreen);

	for (Window* window = _Windows(index).FirstWindow(); window != NULL;
			window = window->NextWindow(index)) {
		// send B_WORKSPACE_ACTIVATED message
		window->WorkspaceActivated(index, true);

		if (!window->IsHidden()
			&& window->ServerWindow()->HasDirectFrameBufferAccess()) {
			window->ServerWindow()->HandleDirectConnection(
				B_DIRECT_START | B_BUFFER_RESET, B_MODE_CHANGED);
		}

		if (window->InWorkspace(previousIndex) || window->IsHidden()
			|| (window == movedWindow && movedWindow->IsNormal())
			|| (!window->IsNormal()
				&& window->HasInSubset(movedWindow))) {
			// This window was visible before, and is already handled in the
			// above loop
			continue;
		}

		dirty.Include(&window->VisibleRegion());
	}

	// Catch order changes in the new workspaces window list
	int32 i = 0;
	for (Window* window = windows.FirstWindow(); window != NULL;
			window = window->NextWindow(kWorkingList), i++) {
		BRegion* region = (BRegion*)previousRegions.ItemAt(i);
		region->ExclusiveInclude(&window->VisibleRegion());
		dirty.Include(region);
		delete region;
	}

	// Set new focus, but keep focus to a floating window if still visible
	if (movedWindow != NULL)
		SetFocusWindow(movedWindow);
	else if (!_Windows(index).HasWindow(FocusWindow())
		|| (FocusWindow() != NULL && !FocusWindow()->IsFloating()))
		SetFocusWindow(fLastWorkspaceFocus[index]);

	_WindowChanged(NULL);
	if (fCompositor.IsSet()) {
		_TriggerWindowRedrawing(dirty, dirty, previousIndex);
		fCompositor->Composite(compositor_pixels(dirty, HWInterface()->RenderScaleFactor()));
	} else
		MarkDirty(dirty);

#if 0
	// Show the dirty regions of this workspace switch
	if (GetDrawingEngine()->LockParallelAccess()) {
		GetDrawingEngine()->FillRegion(dirty, (rgb_color){255, 0, 0});
		GetDrawingEngine()->UnlockParallelAccess();
		snooze(100000);
	}
#endif

	if (previousColor != fWorkspaces[fCurrentWorkspace].Color())
		RedrawBackground();
}
