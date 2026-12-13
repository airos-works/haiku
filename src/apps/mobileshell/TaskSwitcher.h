/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef TASK_SWITCHER_H
#define TASK_SWITCHER_H

/*	TaskSwitcher: a card for every open window. Tap a card to switch to it,
	tap its close button to close it, tap anywhere else to go back.

	Visible windows supply a screen crop or an offscreen redraw. Keep a
	thumbnail when minimizing a window and request a redraw if the shell
	started after it was minimized. The icon is a fallback when capture fails.
*/

#include "Overlay.h"
#include "WindowTracker.h"

#include <map>
#include <vector>


class BBitmap;


class TaskSwitcherView : public OverlayView {
public:
								TaskSwitcherView(BRect frame);
	virtual						~TaskSwitcherView();

	virtual	void				MessageReceived(BMessage* message);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit, const BMessage* drag);
	virtual	void				MouseUp(BPoint where);

			void				Open(const std::vector<TrackedWindow>& windows);
			void				Close();
			void SetBadge(const char* signature, const char* badge);
			void				Capture(const TrackedWindow& window);

protected:
	virtual	void				RenderContent(BView* view);

private:
	struct Card {
		int32		token;
		BMessenger	window;
		BString		title;
		BString		signature;
		bool		mobile;
		BBitmap*	icon;
		BRect		frame;
		BRect		previewFrame;
	};

			BRect				_CloseFrame(const Card& card) const;
			void				_Clear();


			std::vector<Card>	fCards;
			std::map<BString, BString> fBadges;
			// kept between openings, by window token
			std::map<int32, BBitmap*> fPreviews;

			int32				fPage;
			int32				fPageSize;
			bool			fTracking = false;
			BPoint			fDown;
			int32				fPressed;
			bool				fPressedClose;
			float				fLift = 0;
			int64				fSerial = 0;
			struct PendingClose {
				BMessenger window;
				int64 serial;
			};
			std::map<int32, PendingClose> fPending;
};


#endif	// TASK_SWITCHER_H
