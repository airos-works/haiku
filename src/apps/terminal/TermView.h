/*
 * Copyright 2001-2026, Haiku, Inc. All rights reserved.
 * Copyright (c) 2003-4 Kian Duffy <myob@users.sourceforge.net>
 * Parts Copyright (C) 1998,99 Kazuho Okui and Takashi Murai.
 *
 * Distributed under the terms of the MIT license.
 * Authors:
 *		Stefano Ceccherini, stefano.ceccherini@gmail.com
 *		Kian Duffy, myob@users.sourceforge.net
 *		Simon South, simon@simonsouth.net
 *		Ingo Weinhold, ingo_weinhold@gmx.de
 *		Siarzhuk Zharski, zharik@gmx.li
 */
#ifndef TERMVIEW_H
#define TERMVIEW_H


#include <HashMap.h>
#include <InterfaceDefs.h>
#include <Locker.h>
#include <Messenger.h>
#include <String.h>
#include <View.h>

#include <atomic>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "FrameBuilder.h"
#include "GlyphCache.h"
#include "RenderFrame.h"
#include "Terminal.h"
#include "TerminalLinks.h"


class ActiveProcessInfo;
class BBitmap;
class BClipboard;
class BMessageRunner;
class BScrollBar;
class BScrollView;
class BString;
class BStringView;
class DefaultCharClassifier;
class FindBar;
class InlineInput;
class ShellInfo;
class ShellParameters;
class Shell;
class TermDragAndDrop;
class TermFileTransfer;
class TermAccessible;
class TermRenderer;


class TermView : public BView, private Terminal::Listener {
public:
			class Listener;

public:
								TermView(BRect frame,
									const ShellParameters& shellParameters,
									int32 historySize);
								TermView(int rows, int columns,
									const ShellParameters& shellParameters,
									int32 historySize);
								TermView(BMessage* archive);
								~TermView();

	static	BArchivable*		Instantiate(BMessage* data);
	virtual status_t			Archive(BMessage* data, bool deep = true) const;

	virtual void				GetPreferredSize(float* _width, float* _height);

			bool				IsShellBusy() const;
			bool				GetActiveProcessInfo(
									ActiveProcessInfo& _info) const;
			bool				GetShellInfo(ShellInfo& _info) const;

			const char*			TerminalName() const;

			void				GetTermFont(BFont* font) const;
			void				SetTermFont(const BFont* font);

			void				GetFontSize(float* width, float* height) const;
			int					Rows() const;
			int					Columns() const;
			BRect				SetTermSize(int rows, int columns,
									bool notifyShell);
			void				SetTermSize(BRect rect,
									bool notifyShell = false);
			void				GetTermSizeFromRect(const BRect &rect,
									int *rows, int *columns) const;

			void				SetTextColor(rgb_color fore, rgb_color back);
			void				SetCursorColor(rgb_color fore, rgb_color back);
			void				SetSelectColor(rgb_color fore, rgb_color back);
			void				SetTermColor(uint index, rgb_color color,
									bool dynamic = false);
			status_t			GetTermColor(uint index, rgb_color* color) const;

			int					Encoding() const;
			void				SetEncoding(int encoding);

			void				SetScrollBar(BScrollBar* scrollBar);
			BScrollBar*			ScrollBar() const { return fScrollBar; };

			void				SetKeymap(const key_map* keymap,
									const char* chars);
			void				SetUseOptionAsMetaKey(bool enable);

			void				SetMouseClipboard(BClipboard *);

			void				MakeDebugSnapshots();
			void				StartStopDebugCapture();

			void				SetBackgroundAlpha(uint8 alpha);
			void				SwitchCursorBlinking();
			void				SwitchCursorBlinking(bool blinkingOn);

			// edit functions
			void				Copy(BClipboard* clipboard);
			void				Paste(BClipboard* clipboard);
			void				SyncClipboard();
			void				SelectAll();
			void				Clear();

			// Other
			void				GetFrameSize(float* width, float* height) const;
			bool				Find(const BString& str, bool forwardSearch,
									bool matchCase, bool matchWord);
			void				GetSelection(BString& string) const;

			bool				CheckShellGone() const;

			void				InitiateDrag();

			void				DisableResizeView(int32 disableCount = 1);

			void				SetListener(Listener* listener)
									{ fListener = listener; }

			//! How the terminal is drawn: "OpenGL: <renderer>" or
			//! "software".
			const char*			RendererName() const;

			//! One of the view's notifications was clicked (\a button 0) or
			//! one of its buttons; or it went away.
			void				NotificationActivated(const char* identifier,
									int32 button = 0);
			void				NotificationClosed(const char* identifier);

			//! In a split tab, the panes that are not the active one are
			//! drawn dimmed (as iTerm2 does).
			void				SetDimmed(bool dimmed);

			//! The window was minimized or restored.
			void				SetWindowHidden(bool hidden);

	virtual	void				MakeFocus(bool focusState = true);
			bool				IsDimmed() const	{ return fDimmed; }
			bool				HasSelection() const
									{ return _HasSelection(); }

			// the search bar (iTerm2's find bar): shows it with \a text
			// (or what was searched last), and goes to the match above or
			// below
			void				ShowFindBar(const char* text = NULL);
			void				HideFindBar();
			bool				IsFindBarVisible() const
									{ return fFindBar != NULL; }
			void				FindAgain(bool up);

			//! What the program reported while the view was in a tab that
			//! is not shown (detached): the window hands it over.
			void				HandleDetachedEvents();

			// iTerm2's "Alert on next mark": a notification when the
			// running command finishes, or the next mark is set
			void				SetAlertOnNextMark(bool alert);
			bool				AlertOnNextMark() const
									{ return fAlertOnNextMark; }

			// kitty's remote control: TermWindow carries the commands out
			int32				RemoteControlID() const
									{ return fRemoteControlID; }
			void				RemoteControlReply(const BString& json);
			bool				RemoteCommand(const char* command,
									const BMessage& payload, BString& _data,
									BString& _error);

protected:
	virtual void				AttachedToWindow();
	virtual void				DetachedFromWindow();
	virtual void				Draw(BRect updateRect);
	virtual void				WindowActivated(bool active);
	virtual void				KeyDown(const char* bytes, int32 numBytes);
	virtual void				KeyUp(const char* bytes, int32 numBytes);

	virtual void				MouseDown(BPoint where);
	virtual void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* message);
	virtual void				MouseUp(BPoint where);

	virtual void				FrameResized(float width, float height);
	virtual void				MessageReceived(BMessage* message);

	virtual void				ScrollTo(BPoint where);
	virtual void				TargetedByScrollView(BScrollView *scrollView);

	virtual status_t			GetSupportedSuites(BMessage* message);
	virtual BHandler*			ResolveSpecifier(BMessage* message, int32 index,
									BMessage* specifier, int32 form,
									const char* property);

private:
			class State;
			class StandardBaseState;
			class DefaultState;
			class SelectState;
			class HyperLinkState;
			class HyperLinkMenuState;
			class LinkClickState;

			friend class State;
			friend class StandardBaseState;
			friend class DefaultState;
			friend class SelectState;
			friend class HyperLinkState;
			friend class HyperLinkMenuState;
			friend class LinkClickState;

			struct Highlight {
				TermPoint	start;
				TermPoint	end;		// exclusive
				bool		IsEmpty() const	{ return start == end; }
			};

			struct Event;

			BBitmap*			_NotificationIcon(
									const TermNotification& notification);
			void				_SendNotification(
									const TermNotification& notification);
			void				_Notify(const char* title, const char* body,
									bool important);
			bool				_IsSeen() const;
			void				_ShellMark(char mark, int32 status,
									const char* command);
			void				_AskDownload(const std::string& name,
									const std::string& data);
			void				_SaveDownload(int32 id);

			// searching
			void				_SearchChanged();
			void				_RunSearch(bool keepCurrent);
			void				_GoToMatch(int32 index);
			void				_UpdateFindStatus();
			void				_AddSearchHighlights(FrameState& state,
									bool current);

private:
	// Terminal::Listener, called on the reader thread with the terminal
	// locked
	virtual	void				TerminalContentsChanged();
	virtual	void				TerminalTitleChanged(const char* title);
	virtual	void				TerminalIconTitleChanged(const char* title);
	virtual	void				TerminalBell();
	virtual	void				TerminalSetClipboard(const char* selections,
									const void* data, size_t length);
	virtual	void				TerminalRequestClipboard(
									const char* selections);
	virtual	void				TerminalClipboardWrite(bool primary,
									const ClipboardData& data,
									const char* identifier);
	virtual	void				TerminalClipboardRead(bool primary,
									const std::vector<std::string>& types,
									const char* identifier,
									const char* programName);
	virtual	void				TerminalNotify(
									const TermNotification& notification);
	virtual	void				TerminalRemoteControl(const char* json);
	virtual	void				TerminalDragAndDrop(const char* data);
	virtual	void				TerminalFileTransfer(const char* data);
	virtual	void				TerminalCloseNotification(
									const char* identifier);
	virtual	void				TerminalPointerShapeChanged(
									const char* shape);
	virtual	void				TerminalColorsChanged();
	virtual	void				TerminalWorkingDirectoryChanged(
									const char* url);
	virtual	void				TerminalModesChanged();
	virtual	void				TerminalProgressChanged(int32 state,
									int32 percent);
	virtual	void				TerminalShellMark(char mark, int32 status,
									const char* command);
	virtual	void				TerminalRequestAttention(const char* value);
	virtual	void				TerminalStealFocus();
	virtual	void				TerminalDownload(const char* name,
									const std::string& data);

private:
			status_t			_InitObject(
									const ShellParameters& shellParameters);
			void				_GetArgumentsFromMessage(const BMessage* message,
									const char**& argv, int32& argc);

			status_t			_AttachShell(Shell* shell,
									const ShellParameters& shellParameters);
			Shell*				_DetachShell();
			status_t			_StartReader();
			void				_StopReader();
	static	status_t			_ReaderThread(void* data);
			void				_ReadLoop();
	static	status_t			_WriterThread(void* data);
			void				_WriteLoop();

			void				_Activate();
			void				_Deactivate();

			// geometry
			void				_EndResize();
			void				_UpdateShellSize(bool force);
			float				_DeviceScale() const;
			void				_UpdateMetrics();
			int32				_FirstRow() const;
			TermPoint			_ConvertToTerminal(const BPoint& point) const;
			BPoint				_ConvertFromTerminal(const TermPoint& pos)
									const;
			void				_PixelPosition(const BPoint& point,
									int32& x, int32& y) const;

			// drawing
			void				_ScheduleFrame();
			void				_RenderFrame(bool evenIfHidden = false);
			bool				_Render(BBitmap& target, int32& _firstRow,
									int32& _lastRow);
			void				_InvalidateAll();
			void				_LoadRenderer();
			void				_PostEvent(Event* event);
			void				_HandleEvents();
			void				_UpdateScrollBarRange();

			// cursor
			bool				_IsCursorVisible() const;
			void				_BlinkCursor();
			void				_ActivateCursor(bool invalidate);

			// writing to the shell
			void				_WritePTY(const char* text, int32 numBytes);
			void				_Send(const std::string& data);
			size_t				_WriteBacklog();
			void				_SendKey(const TermKeyEvent& event);
			bool				_TranslateKey(const BMessage* message,
									bool keyUp, TermKeyEvent& event,
									BString& text);
			void				_SendMouseEvent(int32 type, int32 button,
									BPoint where, int32 modifiers);
			bool				_ReportsMouse() const;

			// scrolling
			void				_ScrollTo(float y, bool scrollGfx);
			void				_ScrollToRows(int32 rows);
			void				_ScrollToRange(TermPoint start, TermPoint end);
			void				_ScrollToBottom();
			void				_ScrollToPrompt(bool forward);

			// selection
			float				_MouseDistanceSinceLastClick(BPoint where);
			void				_Select(TermPoint start, TermPoint end,
									bool inclusive, bool setInitialSelection);
			void				_ExtendSelection(TermPoint, bool inclusive,
									bool useInitialSelection);
			void				_Deselect();
			bool				_HasSelection() const;
			void				_SelectWord(BPoint where, bool extend,
									bool useInitialSelection);
			void				_SelectLine(BPoint where, bool extend,
									bool useInitialSelection);
			bool				_FindWord(TermPoint position,
									DefaultCharClassifier* classifier,
									bool findNonWords, TermPoint& start,
									TermPoint& end) const;
			void				_GetText(TermPoint start, TermPoint end,
									BString& text) const;
			void				_SetLinkHighlight(TermPoint start,
									TermPoint end);
			void				_SetLinkHighlight(const TermLinkRange& link);
			void				_ClearLinkHighlight();
			bool				_LinkAt(BPoint where, TermLinkRange& _link);
			bool				_ClicksOpenLinks() const;
			bool				_IsActivatingClick(bigtime_t when) const;
			void				_UpdateHoverLink(BPoint where);
			void				_ClearHoverLink();

			// drag and drop, clipboard
			void				_SecondaryMouseButtonDropped(BMessage* message);
			void				_DoSecondaryMouseDropAction(BMessage* message);
			void				_DoFileDrop(entry_ref &ref);
			void				_PasteText(const char* text, size_t length);
			void				_PutOnClipboard(BClipboard* clipboard,
									const char* text, size_t length);

			// input methods
			void				_DrawInlineMethodString();
			void				_HandleInputMethodChanged(BMessage* message);
			void				_HandleInputMethodLocationRequest();
			void				_CancelInputMethod();

			void				_UpdateModifiers();
			void				_NextState(State* state);
			void				_SetPointerShape(const char* shape);

private:
	friend class TermAccessible;

			Listener*			fListener;
			Shell*				fShell;
			Terminal*			fTerminal;
			TermAccessible*		fAccessible;

			thread_id			fReaderThread;
			std::atomic<bool>	fReaderQuit;
			thread_id			fWriterThread;
			std::atomic<bool>	fWriterQuit;
			sem_id				fWriteSemaphore;
			BLocker				fWriteLock;
			std::deque<std::string> fWriteQueue;
			size_t				fWriteQueueSize;
			std::atomic<bool>	fFramePending;
			int32				fConverterState;	// non-UTF-8 encodings

			std::vector<Event*>	fEvents;		// guarded by the terminal
			bool				fEventsPosted;

			BMessageRunner*		fCursorBlinkRunner;
			BMessageRunner*		fAutoScrollRunner;
			BMessageRunner*		fResizeRunner;
			BMessageRunner*		fFrameRunner;
			BMessageRunner*		fAnimationRunner;
			BMessageRunner*		fStagingRunner;
			BStringView*		fResizeView;
			DefaultCharClassifier* fCharClassifier;

			// the font and the cells
			BFont				fFont;
			bool				fEmulateBold;
			bool				fAllowBold;
			float				fFontWidth;		// view coordinates
			float				fFontHeight;
			float				fScale;

			// drawing
			GlyphCache*			fGlyphs;		// shared with other views
			int32				fGlyphConsumer;
			int32				fLigatureMode;
			FrameBuilder		fBuilder;
			RenderFrame			fFrame;
			TermRenderer*		fRenderer;
			TermRenderer*		fSoftwareRenderer;
			TermRenderer*		fGPURenderer;
			bool				fChooseRenderer;
			int32				fRendererGeneration;
			bool				fGPUStale;
			int32				fWarmUpFrames;
			int32				fMeasuredFrames;
			float				fCost[2];		// software, GPU: microseconds
												// per megapixel
			bigtime_t			fMeasured[2];
			BBitmap*			fBitmap;
			bool				fWindowHidden;	// minimized
			bigtime_t			fLastFrameTime;
			bool				fFrameNeeded;

			// live resize
			bigtime_t			fLastResizeTime;
			bool				fShellSizePending;
			bigtime_t			fLastShellResize;
			int32				fResizeViewDisableCount;

			// cursor blinking
			bigtime_t			fLastActivityTime;
			int32				fCursorState;
			bool				fCursorBlinking;

			// terminal rows and columns
			int					fColumns;
			int					fRows;

			int					fEncoding;
			bool				fActive;

			BScrollBar*			fScrollBar;
			InlineInput*		fInline;

			// colors
			rgb_color			fTextForeColor;
			rgb_color			fTextBackColor;
			rgb_color			fCursorForeColor;
			rgb_color			fCursorBackColor;
			rgb_color			fSelectForeColor;
			rgb_color			fSelectBackColor;

			// scrolling: rows scrolled back into the history
			int32				fScrollRows;
			// what a finger on a touch screen scrolled short of a row
			float				fWheelPixels;
			uint64				fLinesScrolled;
			int32				fHistorySize;
			int32				fScrBufSize;
			float				fAutoScrollSpeed;

			// selection
			Highlight			fSelection;
			TermPoint			fInitialSelectionStart;
			TermPoint			fInitialSelectionEnd;
			BPoint				fLastClickPoint;
			std::vector<Highlight> fLinkHighlights;
				// the link under the pointer, one range per row
			bool				fHoverLink;
				// the highlight is the link under the pointer, without
				// a modifier
			TermPoint			fHoverCell;
			uint64				fHoverGeneration;
			bigtime_t			fActivatedTime;

			// keyboard
			const key_map*		fKeymap;
			const char*			fKeymapChars;
			HashMap<HashKey32<int32>, const int32(*)[128]>
								fKeymapTableForModifiers;
			bool				fUseOptionAsMetaKey;
			int32				fPressedModifierKeys;

			// mouse
			int32				fMouseButtons;
			int32				fReportedMouseButtons;
				// pressed buttons the program was told about
			int32				fModifiers;
			TermPoint			fPrevPos;
			BClipboard*			fMouseClipboard;
			BString				fPointerShape;
			int32				fRemoteControlID;
			TermDragAndDrop*	fDragAndDrop;
			TermFileTransfer*	fFileTransfer;
			bool				fDragGesture;
			std::map<std::string, BBitmap*> fNotificationIcons;
									// icon data programs sent, by key

			// notifications the program sent, by our id
			std::map<std::string, std::string> fNotifications;
			int32				fNotificationCounter;

			// the window, also while the view is detached (a hidden tab)
			BMessenger			fWindowMessenger;
			bool				fDimmed;

			// searching
			FindBar*			fFindBar;
			std::vector<std::pair<TermPoint, TermPoint> > fMatches;
			int32				fCurrentMatch;
			BString				fSearchText;
			bool				fSearchMatchCase;
			bool				fSearchWholeWords;
			bool				fSearchRegularExpression;
			bool				fSearchValid;
			bool				fSearchPending;
			uint64				fSearchGeneration;
			bigtime_t			fLastSearchTime;
			bigtime_t			fSearchCost;

			// alerts
			bool				fAlertOnNextMark;
			bigtime_t			fLastBellNotification;
			bigtime_t			fCommandStart;
			BString				fCommandText;
			std::map<int32, std::pair<std::string, std::string> >
								fPendingDownloads;
			int32				fDownloadCounter;

			// states
			DefaultState*		fDefaultState;
			SelectState*		fSelectState;
			HyperLinkState*		fHyperLinkState;
			HyperLinkMenuState*	fHyperLinkMenuState;
			LinkClickState*		fLinkClickState;
			State*				fActiveState;
};


class TermView::Listener {
public:
	virtual						~Listener();

	// all hooks called in the window thread
	virtual	void				NotifyTermViewQuit(TermView* view,
									int32 reason);
	virtual	void				SetTermViewTitle(TermView* view,
									const char* title);
	virtual	void				PreviousTermView(TermView* view);
	virtual	void				NextTermView(TermView* view);
	//! The view got the keyboard focus (a click, or the keyboard).
	virtual	void				TermViewFocused(TermView* view);
	//! Whether the view is the active pane of its tab: only that one
	//! takes the focus when its tab is shown.
	virtual	bool				IsActiveTermView(TermView* view);
	//! Bring the view to the front: its window, tab and pane.
	virtual	void				ShowTermView(TermView* view);
	//! The title of the view's tab, for notifications.
	virtual	void				GetTermViewTitle(TermView* view,
									BString& title);
};


#endif // TERMVIEW_H
