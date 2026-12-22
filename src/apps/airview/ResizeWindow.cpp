/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ResizeWindow.h"

#include <math.h>
#include <stdlib.h>

#include <algorithm>

#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <LayoutBuilder.h>
#include <String.h>
#include <StringView.h>
#include <TextControl.h>

#include "Constants.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "ResizeWindow"


enum {
	kMsgWidthChanged	= 'wdch',
	kMsgHeightChanged	= 'htch',
	kMsgKeepShape		= 'kpsh',
	kMsgAccept			= 'acpt'
};

static const int32 kMaxSize = 30000;


ResizeWindow::ResizeWindow(BWindow* parent, int32 width, int32 height)
	:
	BWindow(BRect(0, 0, 200, 100), B_TRANSLATE("Resize image"),
		B_TITLED_WINDOW_LOOK, B_MODAL_SUBSET_WINDOW_FEEL,
		B_NOT_ZOOMABLE | B_NOT_RESIZABLE | B_ASYNCHRONOUS_CONTROLS
			| B_AUTO_UPDATE_SIZE_LIMITS | B_CLOSE_ON_ESCAPE),
	fTarget(parent),
	fWidth(width),
	fHeight(height)
{
	fWidthControl = new BTextControl("width", B_TRANSLATE("Width:"), "",
		new BMessage(kMsgWidthChanged));
	fHeightControl = new BTextControl("height", B_TRANSLATE("Height:"), "",
		new BMessage(kMsgHeightChanged));
	for (BTextControl* control : { fWidthControl, fHeightControl }) {
		for (uint32 i = 0; i < 256; i++) {
			if (i >= ' ' && (i < '0' || i > '9'))
				control->TextView()->DisallowChar(i);
		}
		control->TextView()->SetMaxBytes(5);
	}
	_SetValue(fWidthControl, width);
	_SetValue(fHeightControl, height);
	fWidthControl->SetModificationMessage(new BMessage(kMsgWidthChanged));
	fHeightControl->SetModificationMessage(new BMessage(kMsgHeightChanged));
	fKeepShape = new BCheckBox("keep", B_TRANSLATE("Keep proportions"),
		new BMessage(kMsgKeepShape));
	fKeepShape->SetValue(B_CONTROL_ON);
	BButton* cancel = new BButton("cancel", B_TRANSLATE("Cancel"),
		new BMessage(B_QUIT_REQUESTED));
	fResize = new BButton("resize", B_TRANSLATE("Resize"),
		new BMessage(kMsgAccept));

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.AddGrid(B_USE_DEFAULT_SPACING, B_USE_SMALL_SPACING)
			.AddTextControl(fWidthControl, 0, 0)
			.Add(new BStringView(NULL, B_TRANSLATE("pixels")), 2, 0)
			.AddTextControl(fHeightControl, 0, 1)
			.Add(new BStringView(NULL, B_TRANSLATE("pixels")), 2, 1)
			.Add(fKeepShape, 1, 2, 2)
		.End()
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(cancel)
			.Add(fResize)
		.End();
	SetDefaultButton(fResize);
	fWidthControl->MakeFocus(true);
	AddToSubset(parent);
	SetSheetParent(parent);
	CenterIn(parent->Frame());
}


int32
ResizeWindow::_ValueOf(BTextControl* control) const
{
	return atoi(control->Text());
}


void
ResizeWindow::_SetValue(BTextControl* control, int32 value)
{
	BString text;
	text << value;
	if (text != control->Text()) {
		// must not tell that it changed
		BMessage* message = control->ModificationMessage();
		if (message != NULL)
			message = new BMessage(*message);
		control->SetModificationMessage(NULL);
		control->SetText(text.String());
		control->SetModificationMessage(message);
	}
}


void
ResizeWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgWidthChanged:
		case kMsgKeepShape:
			if (fKeepShape->Value() == B_CONTROL_ON) {
				_SetValue(fHeightControl, std::max((int32)1, (int32)round(
					(double)_ValueOf(fWidthControl) * fHeight / fWidth)));
			}
			break;

		case kMsgHeightChanged:
			if (fKeepShape->Value() == B_CONTROL_ON) {
				_SetValue(fWidthControl, std::max((int32)1, (int32)round(
					(double)_ValueOf(fHeightControl) * fWidth / fHeight)));
			}
			break;

		case kMsgAccept:
		{
			BMessage resize(kMsgApplyResize);
			resize.AddInt32("width", _ValueOf(fWidthControl));
			resize.AddInt32("height", _ValueOf(fHeightControl));
			fTarget.SendMessage(&resize);
			PostMessage(B_QUIT_REQUESTED);
			return;
		}

		default:
			BWindow::MessageReceived(message);
			return;
	}
	int32 width = _ValueOf(fWidthControl);
	int32 height = _ValueOf(fHeightControl);
	fResize->SetEnabled(width > 0 && height > 0 && width <= kMaxSize
		&& height <= kMaxSize && (width != fWidth || height != fHeight));
}
