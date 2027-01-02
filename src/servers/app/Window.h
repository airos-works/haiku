/*
 * Copyright 2001-2020, Haiku, Inc.
 * Distributed under the terms of the MIT license.
 *
 * Authors:
 *		DarkWyrm, bpmagic@columbus.rr.com
 *		Adi Oanca, adioanca@gmail.com
 *		Stephan Aßmus, superstippi@gmx.de
 *		Axel Dörfler, axeld@pinc-software.de
 *		Brecht Machiels, brecht@mos6581.org
 *		Clemens Zeidler, haiku@clemens-zeidler.de
 *		Tri-Edge AI
 *		Jacob Secunda, secundja@gmail.com
 */
#ifndef WINDOW_H
#define WINDOW_H


#include "RegionPool.h"
#include "ServerWindow.h"
#include "View.h"
#include "WindowList.h"
#include "WindowShape.h"
#include "compositor/ColorRegion.h"

#include <atomic>
#include <math.h>

#include <AutoDeleter.h>
#include <ObjectList.h>
#include <Referenceable.h>
#include <Region.h>
#include <String.h>
#include <WindowEffects.h>
#include <vector>


class Window;
class WindowBufferHWInterface;


// How far a window's frame may go: clients send floats, but moves and
// resizes are int32 steps (Window::MoveBy(), ResizeBy()). A frame from a
// damaged settings file (7.2e22) could never be moved back, since no step
// could cover the distance. Within these limits every step fits.
static const float kMaxWindowCoordinate = 1048576.0f;


static inline float
limit_window_coordinate(float value)
{
	if (isnan(value))
		return 0;
	if (value < -kMaxWindowCoordinate)
		return -kMaxWindowCoordinate;
	if (value > kMaxWindowCoordinate)
		return kMaxWindowCoordinate;
	return value;
}


typedef	BObjectList<Window>	StackWindows;


class WindowStack : public BReferenceable {
public:
								WindowStack(::Decorator* decorator);
								~WindowStack();

			void				SetDecorator(::Decorator* decorator);
			::Decorator*		Decorator();

	const	StackWindows&		WindowList() const { return fWindowList; }
	const	StackWindows&		LayerOrder() const { return fWindowLayerOrder; }

			Window*				TopLayerWindow() const;

			int32				CountWindows();
			Window*				WindowAt(int32 index);
			bool				AddWindow(Window* window,
									int32 position = -1);
			bool				RemoveWindow(Window* window);

			bool				MoveToTopLayer(Window* window);
			bool				Move(int32 from, int32 to);
private:
			ObjectDeleter< ::Decorator>
								fDecorator;

			StackWindows		fWindowList;
			StackWindows		fWindowLayerOrder;
};


namespace BPrivate {
	class PortLink;
};

class ClickTarget;
class ClientLooper;
class Decorator;
class Desktop;
class DrawingEngine;
class ServerBitmap;
class EventDispatcher;
class Screen;
class WindowBehaviour;
class WorkspacesView;

// TODO: move this into a proper place
#define AS_REDRAW 'rdrw'


class BitmapHWInterface;
class UtilityBitmap;


// A capture of a window's whole content another thread waits for
// (Desktop::ReadWindowBitmap()): screen sharing of one window, parts other
// windows cover included.
class WindowCaptureRequest : public BReferenceable {
public:
								WindowCaptureRequest(ServerBitmap* target, bool minimized);
	virtual						~WindowCaptureRequest();

			BReference<ServerBitmap> target;
			bool				minimized;
			sem_id				done;
			status_t			result;
};


class Window {
public:
								Window(const BRect& frame, const char *name,
									window_look look, window_feel feel,
									uint32 flags, uint32 workspaces,
									::ServerWindow* window,
									DrawingEngine* drawingEngine);
	virtual						~Window();

			status_t			InitCheck() const;

			BRect				Frame() const { return fFrame; }
			void				RememberSnap(BRect previous, BRect snapped)
								{ fBeforeSnap = previous; fSnapped = snapped; }
			BRect				TakeSnapFrame()
								{
									BRect result = fFrame == fSnapped ? fBeforeSnap : BRect();
									fSnapped = BRect();
									return result;
								}
			const char*			Title() const { return fTitle.String(); }

			window_anchor&		Anchor(int32 index);
			Window*				NextWindow(int32 index) const;
			Window*				PreviousWindow(int32 index) const;

			::Desktop*			Desktop() const { return fDesktop; }
			::Decorator*		Decorator() const;
			::ServerWindow*		ServerWindow() const { return fWindow; }
			::EventTarget&		EventTarget() const
									{ return fWindow->EventTarget(); }

			bool				ReloadDecor();
			// gDecorManager's generation when its decorator was made
			uint32				DecoratorGeneration() const
									{ return fDecoratorGeneration; }

			void				SetScreen(const ::Screen* screen);
			const ::Screen*		Screen() const;

			// setting and getting the "hard" clipping, you need to have
			// WriteLock()ed the clipping!
			void				SetClipping(BRegion* stillAvailableOnScreen,
									bool retry = false);
			// you need to have ReadLock()ed the clipping!
			// When compositing, this is all the window can draw to, whether
			// other windows are in front of it or not.
	inline	BRegion&			VisibleRegion() { return fVisibleRegion; }
			BRegion&			VisibleContentRegion();

			// When compositing, the window's own buffer. It takes ownership.
			void				SetBufferInterface(
									WindowBufferHWInterface* interface);
			WindowBufferHWInterface* BufferInterface() const
									{ return fBufferInterface.Get(); }
			// Nothing of the window can be shown until it has first been drawn.
			bool				IsBufferReady() const { return fBufferReady; }
			bigtime_t			ResizeStarted() const { return fResizeStarted.load(); }
			bigtime_t			BufferRetryAt() const { return fBufferRetryAt; }
			// What the compositor shows of this window, on or off screen.
			const BRegion&		CompositeRegion() const
									{ return fCompositeRegion; }
			// Device pixels the direct client can change without an invalidation.
			const BRegion&		DirectRegion() const { return fDirectRegion; }
			const WindowShape&	Shape() const { return fShape; }
			// When compositing, clicks go through what is cut off at a corner,
			// and through the clear pixels of a transparent window.
			bool				ShapeContains(const BPoint& where) const;
			// Whether the window's contents are mixed with what is behind it
			// by their own alpha: only on a composited desktop, and when the
			// window asked for it with B_TRANSPARENT_WINDOW.
			bool				IsTransparent() const
									{ return fBufferInterface.IsSet()
										&& (fFlags & B_TRANSPARENT_WINDOW)
											!= 0; }
			// The part of the window that is transparent, its content area.
			const BRegion&		TransparentRegion() const
									{ return fTransparentRegion; }
			// When the window can't be seen for a while, its buffer can go. It
			// comes back on its own when the window is shown and drawn again.
			void				ReleaseBuffer();
			// When compositing, how much of what is behind the window shows
			// through it: 255 is opaque. Used while the window is dragged.
			status_t			SetEffects(const window_effect* effects, int32 count);
			uint64				EffectsRevision() const { return fEffectsRevision; }
			bool				HasEffects(bigtime_t now) const
									{ return fContentDim < 256 || now < fEffectsEnd
										|| fEffectsEnd == B_INFINITE_TIMEOUT; }
			void				GetColorRegions(const BRegion& damage,
									std::vector<ColorRegion>& regions,
									bigtime_t now = B_INFINITE_TIMEOUT,
									BRegion* animation = NULL) const;
			void				SetCompositeAlpha(uint8 alpha);
			uint8				CompositeAlpha() const
									{ return fCompositeAlpha; }

			// TODO: not protected by a lock, but no one should need this anyways
			// make private? when used inside Window, it has the ReadLock()
			void				GetFullRegion(BRegion* region);
			void				GetBorderRegion(BRegion* region);
			void				GetContentRegion(BRegion* region);

			void				MoveBy(int32 x, int32 y, bool moveStack = true);
			void				ResizeBy(int32 x, int32 y,
									BRegion* dirtyRegion,
									bool resizeStack = true);
			void				SetOutlinesDelta(BPoint delta,
									BRegion* dirtyRegion);

			void				ScrollViewBy(View* view, int32 dx, int32 dy);

			void				SetTopView(View* topView);
			View*				TopView() const { return fTopView.Get(); }
			View*				ViewAt(const BPoint& where,
									IntRect* _area = NULL);

	virtual	bool				IsOffscreenWindow() const { return false; }

			void				GetEffectiveDrawingRegion(View* view,
									BRegion& region);
			bool				DrawingRegionChanged(View* view) const;

			// generic version, used by the Desktop
			void				ProcessDirtyRegion(const BRegion& dirtyRegion,
									const BRegion& exposeRegion);
			void				ProcessDirtyRegion(const BRegion& exposeRegion)
									{ ProcessDirtyRegion(exposeRegion, exposeRegion); }
			void				RedrawDirtyRegion();

			// can be used from inside classes that don't
			// need to know about Desktop (first version uses Desktop)
			void				MarkDirty(BRegion& regionOnScreen);
			// these versions do not use the Desktop
			void				MarkContentDirty(BRegion& dirtyRegion,
									BRegion& exposeRegion);
			void				MarkContentDirtyAsync(BRegion& dirtyRegion);
			// shortcut for invalidating just one view
			void				InvalidateView(View* view, BRegion& viewRegion);

			void				DisableUpdateRequests();
			void				EnableUpdateRequests();

			void				BeginUpdate(BPrivate::PortLink& link);
			void				EndUpdate();
			bool				InUpdate() const
									{ return fInUpdate; }

			bool				NeedsUpdate() const
									{ return fUpdateRequested; }

			bool				CanDraw() const { return fCaptureSession || IsVisible(); }
			DrawingEngine*		ScreenDrawingEngine() const
									// also while the window is captured
									{ return fDrawingEngine.Get(); }
			DrawingEngine*		GetDrawingEngine() const
									{ return fCaptureSession
										? fCaptureEngine.Get()
										: fDrawingEngine.Get(); }

			// Whole-content captures (screen sharing of a covered window):
			// QueueCapture() with the desktop write lock held, then
			// StartCapture() in the window thread (AS_CAPTURE_WINDOW_CONTENT)
			// asks the client for an update of the whole content, which is
			// drawn into fCaptureBitmap; EndUpdate() hands the content over
			// and asks the client to draw the visible part on screen again.
			status_t			QueueCapture(WindowCaptureRequest* request);
			void				CancelCapture(WindowCaptureRequest* request);
			void				StartCapture();
			bool				CanCaptureMinimized() const;

			// managing a region pool
			::RegionPool*		RegionPool()
									{ return &fRegionPool; }
	inline	BRegion*			GetRegion()
									{ return fRegionPool.GetRegion(); }
	inline	BRegion*			GetRegion(const BRegion& copy)
									{ return fRegionPool.GetRegion(copy); }
	inline	void				RecycleRegion(BRegion* region)
									{ fRegionPool.Recycle(region); }

			void				CopyContents(BRegion* region,
									int32 xOffset, int32 yOffset);

			void				MouseDown(BMessage* message, BPoint where,
									const ClickTarget& lastClickTarget,
									int32& clickCount,
									ClickTarget& _clickTarget);
			void				MouseUp(BMessage* message, BPoint where,
									int32* _viewToken);
			bool				CanSkipMouseMoved(int32 modifiers) const;
			void				MouseMoved(BMessage* message, BPoint where,
									int32* _viewToken, bool isLatestMouseMoved,
									bool isFake);

			void				PendingMouseMove();
			void				ModifiersChanged(int32 modifiers);

			// some hooks to inform the client window
			// TODO: move this to ServerWindow maybe?
			void				WorkspaceActivated(int32 index, bool active);
			void				WorkspacesChanged(uint32 oldWorkspaces,
									uint32 newWorkspaces);
			void				Activated(bool active);

			// changing some properties
			void				SetTitle(const char* name, BRegion& dirty);

			void				SetFocus(bool focus);
			bool				IsFocus() const { return fIsFocus; }

			void				SetHidden(bool hidden);
	inline	bool				IsHidden() const { return fHidden; }

			void				SetShowLevel(int32 showLevel);
	inline	int32				ShowLevel() const { return fShowLevel; }

			void				SetMinimized(bool minimized);
	inline	bool				IsMinimized() const { return fMinimized; }

			// Set while the content was moved by a whole number of buffer
			// pixels that is not exactly the scaled move, see
			// Desktop::MoveWindowBy(); redrawing all of it puts it right.
			void				SetContentApproximate(bool approximate)
									{ fContentApproximate = approximate; }
	inline	bool				IsContentApproximate() const
									{ return fContentApproximate; }

			// Where the window was when the monitor it was on went away: the
			// monitor's key, and the frame relative to the monitor's left
			// top. The Desktop brings it back there when the monitor returns,
			// as long as the window is still where it was put meanwhile, the
			// away frame.
			void				SetHomeDisplay(const BString& key,
									BRect homeFrame, BRect awayFrame)
									{ fHomeDisplay = key;
									  fHomeFrame = homeFrame;
									  fAwayFrame = awayFrame; }
			void				SetAwayFrame(BRect awayFrame)
									{ fAwayFrame = awayFrame; }
			void				ForgetHomeDisplay()
									{ fHomeDisplay = ""; }
			bool				HasHomeDisplay() const
									{ return !fHomeDisplay.IsEmpty(); }
			const BString&		HomeDisplay() const { return fHomeDisplay; }
			BRect				HomeFrame() const { return fHomeFrame; }
			BRect				AwayFrame() const { return fAwayFrame; }

			void				SetCurrentWorkspace(int32 index)
									{ fCurrentWorkspace = index; fPriorWorkspace = index; }
			int32				CurrentWorkspace() const
									{ return fCurrentWorkspace; }
			bool				IsVisible() const;

			void				SetPriorWorkspace(int32 index)
									{ fPriorWorkspace = index; }
			int32				PriorWorkspace() const
									{ return fPriorWorkspace; }

			bool				IsDragging() const;
			bool				IsResizing() const;

			void				SetSizeLimits(int32 minWidth, int32 maxWidth,
									int32 minHeight, int32 maxHeight);

			void				GetSizeLimits(int32* minWidth, int32* maxWidth,
									int32* minHeight, int32* maxHeight) const;

								// 0.0 -> left .... 1.0 -> right
			bool				SetTabLocation(float location, bool isShifting,
									BRegion& dirty);
			float				TabLocation() const;

			bool				SetDecoratorSettings(const BMessage& settings,
													 BRegion& dirty);
			bool				GetDecoratorSettings(BMessage* settings);

			void				HighlightDecorator(bool active);

			void				FontsChanged(BRegion* updateRegion);
			void				ColorsChanged(BRegion* updateRegion);

			void				SetLook(window_look look,
									BRegion* updateRegion);
			void				SetFeel(window_feel feel);
			void				SetFlags(uint32 flags, BRegion* updateRegion);

			window_look			Look() const { return fLook; }
			window_feel			Feel() const { return fFeel; }
			uint32				Flags() const { return fFlags; }

			// window manager stuff
			uint32				Workspaces() const { return fWorkspaces; }
			void				SetWorkspaces(uint32 workspaces)
									{ fWorkspaces = workspaces; }
			bool				InWorkspace(int32 index) const;

			bool				SupportsFront();

			bool				IsModal() const;
			bool				IsFloating() const;
			bool				IsNormal() const;

			bool				HasModal() const;

			Window*				Frontmost(Window* first = NULL,
									int32 workspace = -1);
			Window*				Backmost(Window* first = NULL,
									int32 workspace = -1);

			bool				AddToSubset(Window* window);
			void				RemoveFromSubset(Window* window);
			bool				HasInSubset(const Window* window) const;
			bool				SameSubset(Window* window);
			uint32				SubsetWorkspaces() const;
			bool				InSubsetWorkspace(int32 index) const;

			bool				HasWorkspacesViews() const
									{ return fWorkspacesViewCount != 0; }
			void				AddWorkspacesView()
									{ fWorkspacesViewCount++; }
			void				RemoveWorkspacesView()
									{ fWorkspacesViewCount--; }
			void				FindWorkspacesViews(
									BObjectList<WorkspacesView>& list) const;

	static	bool				IsValidLook(window_look look);
	static	bool				IsValidFeel(window_feel feel);
	static	bool				IsModalFeel(window_feel feel);
	static	bool				IsFloatingFeel(window_feel feel);

	static	uint32				ValidWindowFlags();
	static	uint32				ValidWindowFlags(window_feel feel);

			// Window stack methods.
			WindowStack*		GetWindowStack();

			bool				DetachFromWindowStack(
									bool ownStackNeeded = true);
			bool				AddWindowToStack(Window* window);
			Window*				StackedWindowAt(const BPoint& where);
			Window*				TopLayerStackWindow();

			int32				PositionInStack() const;
			bool				MoveToTopStackLayer();

			// Another application reading the window (screen sharing):
			// counted, by team, and shown on the tab. Desktop write lock held.
			void				SetCaptured(bool captured, team_id team);
			void				ClearCaptures(team_id team);
			bool				IsCaptured() const
									{ return fCaptureCount > 0; }

			// Sheets: a modal window attached below the tab of its parent,
			// which it slides out from under (see Desktop::SetSheetParent()).
			// All windows write locked to change them.
			Window*				SheetParent() const { return fSheetParent; }
			Window*				Sheet() const { return fSheet; }
			void				SetSheetParent(Window* parent);
									// links both ways, NULL unlinks

			// How far the sheet is out: 0 is all hidden above the parent's
			// content, 1 attached. The slide's direction: 1 opening, -1
			// closing, 0 still.
			float				SheetPosition() const
									{ return fSheetPosition; }
			void				SetSheetPosition(float position)
									{ fSheetPosition = position; }
			int32				SheetAnimation() const
									{ return fSheetAnimation; }
			void				SetSheetAnimation(int32 direction,
									bigtime_t when);
			bigtime_t			SheetStepTime() const
									{ return fSheetStepTime; }
			void				SetSheetStepTime(bigtime_t when)
									{ fSheetStepTime = when; }
			bool				IsSheetHiddenWithParent() const
									{ return fSheetHiddenWithParent; }
			void				SetSheetHiddenWithParent(bool hidden)
									{ fSheetHiddenWithParent = hidden; }

			// Dim a sheet's parent by ContentDim() / 256 during composition
			// or, on a classic desktop, at the end of each update.
			uint32				ContentDim() const { return fContentDim; }
			void				SetContentDim(uint32 dim);
			bool				MoveToStackPosition(int32 index,
									bool isMoving);
protected:
			void				_ShiftPartOfRegion(BRegion* region,
									BRegion* regionToShift, int32 xOffset,
									int32 yOffset);

			bool				_CopyContentsApproximately(
									const BRegion& region, int32 xOffset,
									int32 yOffset);

			// different types of drawing
			void				_TriggerContentRedraw(BRegion& dirty,
									const BRegion& expose = BRegion());
			void				_DrawBorder();

			// handling update sessions
			void				_TransferToUpdateSession(
									BRegion* contentDirtyRegion);
			void				_SendUpdateMessage();

			void				_UpdateContentRegion();

			void				_ObeySizeLimits();
			void				_PropagatePosition();

			BString				fTitle;
			// TODO: no fp rects anywhere
			BRect				fFrame;
			const ::Screen*		fScreen;

			window_anchor		fAnchor[kListCount];

			// the visible region is only recalculated from the
			// Desktop thread, when using it, Desktop::ReadLockClipping()
			// has to be called

			BRegion				fVisibleRegion;
			BRegion				fVisibleContentRegion;

			// Our part of the "global" dirty region (what needs to be redrawn).
			// It is calculated from the desktop thread, but we can write to it when we read locked
			// the clipping, since it is local and the desktop thread is blocked.
			BRegion				fDirtyRegion;

			// Subset of the dirty region that is newly exposed. While the dirty region is merely
			// showing out of date data on screen, this subset of it is showing remains of other
			// windows. To avoid glitches, it must be set to a reasonable state as fast as possible,
			// without waiting for a roundtrip to the window's Draw() methods. So it will be filled
			// using background color and view bitmap, which can all be done without leaving
			// app_server.
			BRegion				fExposeRegion;

			// caching local regions
			BRegion				fContentRegion;
			BRegion				fEffectiveDrawingRegion;

			bool				fVisibleContentRegionValid : 1;
			bool				fContentRegionValid : 1;
			bool				fEffectiveDrawingRegionValid : 1;

			::RegionPool		fRegionPool;

			BObjectList<Window> fSubsets;

			ObjectDeleter<WindowBehaviour>
								fWindowBehaviour;
			ObjectDeleter<View>	fTopView;
			::ServerWindow*		fWindow;
			ObjectDeleter<DrawingEngine>
								fDrawingEngine;
			::Desktop*			fDesktop;

			// The synchronization, which client drawing commands
			// belong to the redraw of which dirty region is handled
			// through an UpdateSession. When the client has
			// been informed that it should redraw stuff, then
			// this is the current update session. All new
			// redraw requests from the Desktop will go
			// into the pending update session.
	class UpdateSession {
	public:
									UpdateSession();

				void				Include(BRegion* additionalDirty);
				void				Exclude(BRegion* dirtyInNextSession);

		inline	BRegion&			DirtyRegion()
										{ return fDirtyRegion; }

				void				MoveBy(int32 x, int32 y);

				void				SetUsed(bool used);
		inline	bool				IsUsed() const
										{ return fInUse; }

	private:
				BRegion				fDirtyRegion;
				bool				fInUse;
	};

			UpdateSession		fUpdateSessions[2];
			UpdateSession*		fCurrentUpdateSession;
			UpdateSession*		fPendingUpdateSession;
			// these two flags are supposed to ensure a sane
			// and consistent update session
			bool				fUpdateRequested : 1;
			bool				fInUpdate : 1;
			bool				fUpdatesEnabled : 1;

			bool				fHidden : 1;
			int32				fShowLevel;
			bool				fMinimized : 1;
			bool				fIsFocus : 1;
			bool				fContentApproximate : 1;

			window_look			fLook;
			window_feel			fFeel;
			uint32				fOriginalFlags;
			uint32				fFlags;
			uint32				fWorkspaces;
			int32				fCurrentWorkspace;
			int32				fPriorWorkspace;

			int32				fMinWidth;
			int32				fMaxWidth;
			int32				fMinHeight;
			int32				fMaxHeight;

			int32				fWorkspacesViewCount;

			BString				fHomeDisplay;
			BRect				fHomeFrame;
			BRect				fAwayFrame;

		friend class DecorManager;

private:
			WindowStack*		_InitWindowStack();
			void				_UpdateCaptureTab();

			BReference<WindowStack>		fCurrentStack;

			int32				fCaptureCount;
			team_id				fCaptureTeam;

			void				_FinishCapture(const BRegion& drawn);
			void				_FreeCaptureEngine();
			BRegion&			_DrawableContentRegion();

			Window*				fSheetParent;
			Window*				fSheet;
			float				fSheetPosition;
			int32				fSheetAnimation;
			bigtime_t			fSheetStepTime;
			bool				fSheetHiddenWithParent;
			uint32				fContentDim;

			BReference<WindowCaptureRequest> fCaptureRequest;
			bool				fCaptureSessionPending;
			bool				fCaptureSession;
			BReference<UtilityBitmap> fCaptureBitmap;
			BRegion				fCaptureContentRegion;
			ObjectDeleter<BitmapHWInterface> fCaptureHWInterface;
			ObjectDeleter<DrawingEngine> fCaptureEngine;

			// gDecorManager's generation when the decorator was made
			uint32				fDecoratorGeneration;
			// Only used when compositing. Last, to keep the place of the others
			// for decorator add-ons built against older headers.
			ObjectDeleter<WindowBufferHWInterface>
								fBufferInterface;
			BRegion				fCompositeRegion;
			WindowShape			fShape;
			BPoint				fBufferOffset;
			bool				fBufferReady;
			bool				fBufferLost;
			int32				fBufferRetryPass = 0;
			bigtime_t			fBufferRetryAt = B_INFINITE_TIMEOUT;
			bool				fHasRoundedCorners;
			uint8				fCompositeAlpha;
			std::vector<window_effect> fEffects;
			bigtime_t			fEffectsStart = 0;
			bigtime_t			fEffectsEnd = 0;
			uint64				fEffectsRevision = 0;
			BRegion				fTransparentRegion;
			BRegion				fDirectRegion;
			BRect				fBeforeSnap;
			BRect				fSnapped;
			std::atomic<bigtime_t> fResizeStarted{0};
};


#endif // WINDOW_H
