/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef SETTINGS_SYNC_VIEW_H
#define SETTINGS_SYNC_VIEW_H


#include <Message.h>
#include <ObjectList.h>
#include <String.h>
#include <View.h>


class BBitmap;
class BButton;
class BCardLayout;
class BGroupLayout;
class BMenuField;
class BPopUpMenu;
class BRadioButton;
class BStringView;
class BTextControl;
class BTextView;
class SettingsItemRow;
class SyncHeaderView;


// What the window and the mobile pages show about settings sync and its
// items ("settings_sync" of the server's state, and its "item" messages).
BString		SettingsSyncStatusText(const BMessage& sync);
BString		SettingsItemStatusText(const BMessage& item);
// The application's icon (a generic one when it is not installed); the
// caller owns it.
BBitmap*	SettingsItemIcon(const BMessage& item, float size);
// The accounts settings sync can use, as "account" messages with "id" and
// "name"
void		SettingsSyncAccounts(const BMessage& state, BMessage& _accounts);
// The account's name, or its id when it is gone
BString		SettingsSyncAccountName(const BMessage& state, const char* id);
// The other computers and this one, in one line
BString		SettingsSyncDevicesText(const BMessage& sync);


// What the view asks of the server, with the reply to this handler: the
// mobile pages send the same.
enum {
	kMsgSettingsSyncSelected	= 'sssl'
};


/*!	Settings sync, in the window's right side when "Settings Sync" is
	selected in its sidebar: turning it on (account, passphrase), and once it
	is on, what is synced, how each application is doing, and the computers
	that take part.
*/
class SettingsSyncView : public BView {
public:
								SettingsSyncView();
	virtual						~SettingsSyncView();

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

			// The server's whole state.
			void				SetState(const BMessage& state);
			// Shows the account (when it is off): from the window's
			// question about an account with settings of other computers.
			void				SelectAccount(const char* id);

private:
			BView*				_MakeOff();
			BView*				_MakeOn();
			void				_UpdateOff();
			void				_UpdateOn();
			void				_Probe();
			void				_TurnOn();
			void				_Send(BMessage& request);
			void				_Alert(const char* text);
			BString				_SelectedAccount() const;

			BMessage			fState;
			BMessage			fSync;

			SyncHeaderView*		fHeader;
			BCardLayout*		fCards;

			// off
			BPopUpMenu*			fAccountMenu;
			BMenuField*			fAccountField;
			BTextView*			fFoundText;
			BTextControl*		fPassphrase;
			BTextControl*		fRepeat;
			BStringView*		fPreferLabel;
			BRadioButton*		fPreferCloud;
			BRadioButton*		fPreferLocal;
			BButton*			fTurnOn;
			bool				fTurningOn;
			BString				fProbing;
			BString				fProbed;
			bool				fProbedExists;

			// on
			BStringView*		fWhere;
			BTextControl*		fDeviceName;
			BStringView*		fDevices;
			BTextView*			fProblem;
			BButton*			fSyncNow;
			BButton*			fTurnOff;
			BGroupLayout*		fItemsLayout;
			BObjectList<SettingsItemRow, false> fRows;
};


#endif	// SETTINGS_SYNC_VIEW_H
