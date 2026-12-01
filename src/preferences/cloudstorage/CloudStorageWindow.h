/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLOUD_STORAGE_WINDOW_H
#define CLOUD_STORAGE_WINDOW_H


#include <Message.h>
#include <Messenger.h>
#include <String.h>
#include <Window.h>


class AccountListView;
class AccountView;
class BButton;
class BCardLayout;
class BCheckBox;
class BFilePanel;
class BGroupLayout;
class BMenuField;
class BMessageRunner;
class BPopUpMenu;
class BStringView;
class BTextView;
class SignInWindow;


class CloudStorageWindow : public BWindow {
public:
								CloudStorageWindow();
	virtual						~CloudStorageWindow();

	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();

private:
			BView*				_MakeEmptyCard();
			BView*				_MakeSettings();
			BMenuField*			_MakeMenu(const char* name, const char* label,
									const char* field, const int32* values,
									const char* const* labels, int32 count,
									BPopUpMenu** _menu);
			void				_Connect();
			void				_StateChanged(BMessage* state);
			void				_UpdateSelection();
			void				_UpdateSettings(const BMessage& settings);
			bool				_FindAccount(const char* id,
									BMessage& account) const;
			void				_OpenSignIn(const char* accountID);
			void				_Alert(const char* text);
			void				_LoadFrame();
			void				_SaveFrame();

			BMessage			fState;
			bool				fConnected;
			team_id				fServerTeam;
			BMessageRunner*		fRetry;

			BGroupLayout*		fSidebar;
			AccountListView*	fList;
			BButton*			fAdd;
			BButton*			fRemove;
			BCardLayout*		fCards;
			AccountView*		fAccountView;
			BStringView*		fEmptyTitle;
			BTextView*			fEmptyText;
			BButton*			fEmptyAdd;

			BPopUpMenu*			fIntervalMenu;
			BPopUpMenu*			fUploadMenu;
			BPopUpMenu*			fDownloadMenu;
			BCheckBox*			fWatch;
			BCheckBox*			fAutostart;
			BCheckBox*			fNotify;

			BFilePanel*			fPanel;
			BString				fPendingID;
			BString				fPendingFolder;
			BMessenger			fSignIn;
};


#endif	// CLOUD_STORAGE_WINDOW_H
