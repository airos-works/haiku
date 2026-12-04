/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef SETTINGS_SYNC_WINDOW_H
#define SETTINGS_SYNC_WINDOW_H


#include <Messenger.h>
#include <Window.h>


class BButton;
class SettingsSyncView;


// To the window that opened it: the dialog closed.
static const uint32 kMsgSettingsSyncWindowClosed = 'sswc';
// To the dialog: the server's whole state, as the window gets it.
static const uint32 kMsgSettingsSyncWindowState = 'sswt';


/*!	Settings Sync in a dialog of its own, modal to the Cloud Storage window:
	turning it on (account, passphrase), and once it is on, which
	applications are synced and how that goes. It closes by itself when
	settings sync is turned off.
*/
class SettingsSyncWindow : public BWindow {
public:
								SettingsSyncWindow(BWindow* owner,
									const BMessage& state,
									const char* account);

	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();

private:
			void				_SetState(const BMessage& state);

			BMessenger			fOwner;
			SettingsSyncView*	fView;
			BButton*			fClose;
			bool				fEnabled;
			bool				fHaveState;
};


#endif	// SETTINGS_SYNC_WINDOW_H
