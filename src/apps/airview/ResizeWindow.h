/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef RESIZE_WINDOW_H
#define RESIZE_WINDOW_H


#include <Messenger.h>
#include <Window.h>


class BButton;
class BCheckBox;
class BTextControl;


// Asks for a new size of the image, as a sheet of its window.
class ResizeWindow : public BWindow {
public:
								ResizeWindow(BWindow* parent, int32 width,
									int32 height);

	virtual	void				MessageReceived(BMessage* message);

private:
			int32				_ValueOf(BTextControl* control) const;
			void				_SetValue(BTextControl* control, int32 value);

			BMessenger			fTarget;
			int32				fWidth;
			int32				fHeight;
			BTextControl*		fWidthControl;
			BTextControl*		fHeightControl;
			BCheckBox*			fKeepShape;
			BButton*			fResize;
};


#endif	// RESIZE_WINDOW_H
