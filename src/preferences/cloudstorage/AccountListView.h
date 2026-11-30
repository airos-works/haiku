/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef ACCOUNT_LIST_VIEW_H
#define ACCOUNT_LIST_VIEW_H


#include <ListItem.h>
#include <ListView.h>
#include <Message.h>
#include <String.h>


/*!	An account in the list: its service's mark, its name and, below, how it
	is doing.
*/
class AccountItem : public BListItem {
public:
								AccountItem(const BMessage& account);

	virtual	void				DrawItem(BView* owner, BRect frame,
									bool complete = false);
	virtual	void				Update(BView* owner, const BFont* font);

			// true when what the item shows changed
			bool				SetAccount(const BMessage& account);
			const BMessage&		Account() const { return fAccount; }
			const char*			ID() const;

private:
			BMessage			fAccount;
			BString				fStatus;
			float				fBaseline;
			float				fLineHeight;
};


/*!	A service in the list of the services to choose from. */
class ProviderItem : public BListItem {
public:
								ProviderItem(int32 index);

	virtual	void				DrawItem(BView* owner, BRect frame,
									bool complete = false);
	virtual	void				Update(BView* owner, const BFont* font);

			int32				Index() const { return fIndex; }

private:
			int32				fIndex;
			float				fBaseline;
};


class AccountListView : public BListView {
public:
								AccountListView(const char* name);

			// Makes the list show the accounts of the server's state, and
			// keeps the selection on its account.
			void				SetAccounts(const BMessage& state);
			const char*			SelectedID() const;
			void				SelectID(const char* id);

	virtual	BSize				MinSize();
};


#endif	// ACCOUNT_LIST_VIEW_H
