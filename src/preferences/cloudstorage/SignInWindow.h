/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef SIGN_IN_WINDOW_H
#define SIGN_IN_WINDOW_H


#include <Message.h>
#include <Messenger.h>
#include <ObjectList.h>
#include <String.h>
#include <Window.h>

#include <MobileKit.h>


class BarberPole;
class BButton;
class BCardLayout;
class BFilePanel;
class BGridLayout;
class BLayoutItem;
class BListView;
class BScrollView;
class BStringView;
class BTextControl;
class BTextView;
class FoldersView;
struct cloud_provider;


/*!	Adds an account, or signs an account in again: choose the service and
	what it wants to know, sign in (on the service's page in the browser, or
	with the password and what the service asks next), and, for a new
	account, choose the folders to sync.
*/
class SignInWindow : public BWindow {
public:
								// For a new account, or for the account
								// accountID of state to sign in again.
								SignInWindow(BWindow* owner,
									const BMessage& state,
									const char* accountID = NULL);
	virtual						~SignInWindow();

	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();

private:
			struct Field {
				BString			key;
				BTextControl*	control;
				BLayoutItem*	label;
				BLayoutItem*	text;
			};

			BView*				_MakeChooseCard();
			BView*				_MakeWaitingCard();
			BView*				_MakeQuestionCard();
			BView*				_MakeFoldersCard();
			void				_ProviderSelected();
			void				_SignIn();
			void				_StateChanged(BMessage* state);
			void				_ShowWaiting(const BMessage& account);
			void				_ShowQuestion(const BMessage& question);
			void				_Answer();
			void				_Start();
			void				_Fail(const char* text);
			void				_ShowCard(int32 card);
			const cloud_provider* _Provider() const;

			BMessenger			fOwner;
			BMessage			fState;
			BString				fAccountID;		// once the sign-in runs
			bool				fAgain;
			bool				fSigningIn;
			// what the window last put into the name and the folder: the
			// user's own text is left alone
			BString				fAutoName;
			BString				fAutoFolder;
			int32				fCard;

			BCardLayout*		fCards;

			BListView*			fProviders;
			BStringView*		fServiceName;
			BTextView*			fDescription;
			BTextControl*		fName;
			BTextControl*		fFolder;
			BButton*			fChoose;
			BGridLayout*		fGrid;
			BObjectList<Field, true> fFields;
			BButton*			fHelp;
			BButton*			fSignIn;
			BFilePanel*			fPanel;

			BarberPole*			fPole;
			BTextView*			fWaitingText;
			BButton*			fOpenAgain;
			BButton*			fCopyLink;
			BString				fAuthURL;

			BTextView*			fQuestionText;
			BStringView*		fQuestionError;
			BListView*			fChoices;
			BScrollView*		fChoicesScroll;
			BTextControl*		fAnswer;
			BButton*			fContinue;
			BMessage			fQuestion;

			FoldersView*		fFolders;
			BStringView*		fFoldersNote;
			BButton*			fStart;

			BMobileKit::Settings::DialogFitter	fFitter;
};


#endif	// SIGN_IN_WINDOW_H
