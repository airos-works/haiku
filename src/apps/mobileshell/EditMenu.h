/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */
#ifndef EDIT_MENU_H
#define EDIT_MENU_H

/*	The edit menu: the row of Cut, Copy, Paste and Select all that comes up
	over an application's window when a long press has selected something
	there (the touch filter says so), as on a phone. Its buttons type the
	shortcuts through the on-screen keyboard's add-on, so they work in any
	application, and the window never takes the focus from it. The last
	button, "...", clicks the secondary button where the finger was held:
	the application's own context menu.

	It goes away when a button is used (but Select all), and when a finger
	comes down anywhere else.

	Paste is there only while the clipboard holds text. A Mobile Kit
	application can add its own items after Select all (Define, Replace…,
	Bold): the shell asks the window in front, and a tap on one goes back
	to it as B_MOBILE_KEYBOARD_ITEM with "edit item".
*/

#include <Message.h>
#include <Messenger.h>
#include <String.h>
#include <View.h>
#include <Window.h>

#include <vector>


class EditMenuView : public BView {
public:
								EditMenuView(BRect frame);

	virtual	void				AttachedToWindow();
	virtual	void				Draw(BRect updateRect);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* dragMessage);
	virtual	void				MouseUp(BPoint where);

			// the size it wants
			BRect				PreferredFrame() const;
			void				SetHeld(BPoint held) { fHeld = held; }
			// Paste only with text to paste; the application's own items,
			// for \a target
			void				SetItems(bool canPaste,
									const std::vector<BString>& extra,
									BMessenger target, float maxWidth, const BMessage* commands,
									const BMessage& available);

private:
			struct Item {
				BString		label;
				char		shortcut;	// typed with Command; 0: the
										// context menu, or the
										// application's own
				int32		code;		// its key on the US layout
				bool		stays;		// the menu stays up after it
				bool		application;	// one of the application's
			};

			int32				_ItemAt(BPoint where) const;
			BRect				_ItemFrame(int32 index) const;
			void				_Invoke(int32 index);

			std::vector<Item>	fItems;
			std::vector<BRect>	fFrames;
			BMessage			fCommands;
			int32				fPressed;
			BPoint				fHeld;
			BMessenger			fTarget;
};


class EditMenuWindow : public BWindow {
public:
								EditMenuWindow();

			// Shows the menu by the selection the finger made, from \a held
			// to \a lifted, inside \a area (screen coordinates).
			void				ShowAt(BPoint held, BPoint lifted, BRect area,
									const std::vector<BString>& extra
										= std::vector<BString>(),
									BMessenger target = BMessenger(),
									const BMessage* commands = NULL,
									const BMessage& available = BMessage());
			void				Dismiss();

private:
			EditMenuView*		fView;
};


// A magnified crop of the text under a moving finger.
class CaretLoupeWindow : public BWindow {
public:
								CaretLoupeWindow();
			void				ShowAt(BPoint point, BRect area);
			void				Dismiss();

private:
			BView*				fContents;
};

#endif	// EDIT_MENU_H
