/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef TASK_SWITCHER_H
#define TASK_SWITCHER_H

#include "CardStacks.h"
#include "Overlay.h"
#include "WindowTracker.h"

#include <map>
#include <memory>


class TaskSwitcherView : public OverlayView {
public:
								TaskSwitcherView(BRect frame);
	virtual						~TaskSwitcherView();

	virtual	void				MessageReceived(BMessage* message);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit, const BMessage* drag);
	virtual	void				MouseUp(BPoint where);

			void				Update(const std::vector<TrackedWindow>& windows,
									int front);
			void				Open(const BBitmap* wallpaper);
			void				Close();
			void				ActivateCenter();
			int32				Adjacent(int direction) const;
			void				SetBadge(const char* signature, const char* badge);
			void				Capture(const TrackedWindow& window);

protected:
	virtual	void				RenderContent(BView* view);
	virtual	void				AnimationDone(bool opened);

private:
	struct Card {
		BMessenger window;
		BString title;
		BString signature;
		bool mobile;
		std::unique_ptr<BBitmap> icon;
		std::unique_ptr<BBitmap> preview;
		int64 pending = 0;
		BRect frame;
		BRect windowFrame;
		float angle = 0;
	};

	struct Drop {
		int target = -1;
		bool join = false;
		bool after = false;
	};
	enum Gesture { Idle, Press, Scroll, Lift, Drag };

			void				_Cancel();
			bool				_Capture(int token, BRect frame, bool minimized);
			void				_RefreshPreview();
			void				_Layout();
			void				_DrawCard(BView* view, int token, bool ghost);
			void				_Activate(int token);
			void				_Throw(int token);
			void				_Settle(float offset);
			void				_Edge();
			int					_Hit(BPoint where) const;
			bool				_Moving(int token) const;
			Drop				_DropAt(BPoint where) const;
			std::vector<int>	_Order() const;
			BRect				_CloseFrame(const Card& card) const;

			CardStacks			fStacks;
			std::map<int, Card>	fCards;
			std::map<BString, BString> fBadges;
			std::vector<int>	fOrder;
			std::vector<int>	fPaint;
			int					fFocus = -1;
			int					fFront = -1;
			int					fPressed = -1;
			bool				fPressedClose = false;
			bool				fWhole = false;
			int					fUndo = -1;
			int					fPressedUndo = -1;
			BRect				fUndoFrame;
			BRect				fHandle;
			Gesture				fGesture = Idle;
			BPoint				fDown;
			BPoint				fPoint;
			bigtime_t			fDownTime = 0;
			int64				fSerial = 0;
			int					fEdge = 0;
			float				fOffset = 0;
			float				fLift = 0;
			int					fFlying = -1;
			float				fFrom = 0;
			size_t				fRefresh = 0;
			bigtime_t			fStart = 0;
			std::unique_ptr<BMessageRunner> fTimer;
};


#endif // TASK_SWITCHER_H
