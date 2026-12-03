/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef ACCOUNT_VIEW_H
#define ACCOUNT_VIEW_H


#include <Message.h>
#include <String.h>
#include <View.h>


class BButton;
class BCardLayout;
class BColumnListView;
class BMenuField;
class BPopUpMenu;
class BStatusBar;
class BStringView;
class BTabView;
class BTextControl;
class BTextView;
class FoldersView;
class HeaderView;


/*!	Everything about the account that is selected in the list: how it is
	doing and what it syncs to (Overview), which of its folders sync
	(Folders), and what its syncs did (Activity).
*/
class AccountView : public BView {
public:
	friend class CloudAccountPage;

								AccountView();

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

			// An "account" message of the server's state, and the serial
			// of its newest activity entry.
			void				SetAccount(const BMessage& account,
									int64 serial);
			const char*			ID() const;
			void				ShowFolders();

private:
			BView*				_MakeOverview();
			BView*				_MakeFolders();
			BView*				_MakeActivity();
			void				_UpdateOverview(bool newAccount);
			void				_UpdateFolders(bool newAccount);
			void				_UpdateActivity();
			void				_Send(BMessage& request);
			void				_ApplyFolders();

			BMessage			fAccount;
			int64				fSerial;
			int64				fShownSerial;

			HeaderView*			fHeader;
			BTabView*			fTabs;

			BTextControl*		fName;
			BCardLayout*		fUsageCards;
			BStatusBar*			fUsage;
			BStringView*		fUsageText;
			BStringView*		fFolder;
			BButton*			fOpen;
			BButton*			fChange;
			BPopUpMenu*			fModeMenu;
			BMenuField*			fMode;
			BStringView*		fModeHelp;
			BStringView*		fLastSync;
			BCardLayout*		fNotice;
			BStatusBar*			fProgress;
			BStringView*		fCurrent;
			BTextView*			fProblem;
			BButton*			fProblemAction;
			BButton*			fSyncNow;
			BButton*			fPause;

			FoldersView*		fFolders;
			BStringView*		fFoldersNote;
			BButton*			fApply;
			BButton*			fRevert;

			BColumnListView*	fActivity;
};


#endif	// ACCOUNT_VIEW_H
