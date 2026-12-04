/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "SettingsSyncWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <SeparatorView.h>

#include "SettingsSyncView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SettingsSyncWindow"


SettingsSyncWindow::SettingsSyncWindow(BWindow* owner, const BMessage& state,
	const char* account)
	:
	BWindow(BRect(0, 0, 559, 579), B_TRANSLATE("Settings Sync"),
		B_TITLED_WINDOW_LOOK, B_MODAL_SUBSET_WINDOW_FEEL,
		B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS
			| B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE | B_CLOSE_ON_ESCAPE),
	fOwner(owner),
	fEnabled(false),
	fHaveState(false)
{
	AddToSubset(owner);

	fView = new SettingsSyncView;
	// room for the applications' rows and their notes
	float unit = be_plain_font->Size();
	fView->SetExplicitMinSize(BSize(unit * 38, unit * 34));
	fClose = new BButton("close", B_TRANSLATE("Cancel"),
		new BMessage(B_QUIT_REQUESTED));

	BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
		.AddGroup(B_VERTICAL, B_USE_DEFAULT_SPACING)
			.SetInsets(B_USE_WINDOW_INSETS)
			.Add(fView, 1)
		.End()
		.Add(new BSeparatorView(B_HORIZONTAL))
		.AddGroup(B_HORIZONTAL)
			.SetInsets(B_USE_WINDOW_INSETS)
			.AddGlue()
			.Add(fClose)
		.End();

	_SetState(state);
	if (account != NULL && account[0] != '\0')
		fView->SelectAccount(account);

	CenterIn(owner->Frame());
}


void
SettingsSyncWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgSettingsSyncWindowState:
			_SetState(*message);
			break;

		default:
			BWindow::MessageReceived(message);
	}
}


bool
SettingsSyncWindow::QuitRequested()
{
	BMessage closed(kMsgSettingsSyncWindowClosed);
	fOwner.SendMessage(&closed);
	return true;
}


void
SettingsSyncWindow::_SetState(const BMessage& state)
{
	BMessage sync;
	bool enabled = state.FindMessage("settings_sync", &sync) == B_OK
		&& sync.GetBool("enabled", false);
	fView->SetState(state);

	// Turned off (here or elsewhere): there is nothing left to show.
	if (fHaveState && fEnabled && !enabled) {
		PostMessage(B_QUIT_REQUESTED);
		return;
	}
	fEnabled = enabled;
	fHaveState = true;
	fClose->SetLabel(enabled ? B_TRANSLATE("Done") : B_TRANSLATE("Cancel"));
	if (enabled)
		SetDefaultButton(fClose);
}
