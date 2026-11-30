/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef FOLDERS_VIEW_H
#define FOLDERS_VIEW_H


#include <ListItem.h>
#include <OutlineListView.h>
#include <String.h>
#include <StringList.h>


class FolderItem;


/*!	The folders of an account as a tree of check boxes: a folder that is
	checked syncs, with everything in it that is checked. The tree is read
	from the service as it is opened.
*/
class FoldersView : public BOutlineListView {
public:
								FoldersView(const char* name);
	virtual						~FoldersView();

			// Shows the account's folders with those of "excluded"
			// unchecked; an empty id empties the view.
			void				SetAccount(const char* id,
									const BStringList& excluded);
			const BString&		AccountID() const { return fAccount; }

			// The folders that do not sync, as the tree stands
			void				GetExcluded(BStringList& excluded) const;
			bool				IsModified() const;

			// what goes to the target when a check box changes
			void				SetModificationMessage(BMessage* message);

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);
	virtual	void				MouseDown(BPoint where);
	virtual	void				KeyDown(const char* bytes, int32 numBytes);
	virtual	BSize				MinSize();

protected:
	virtual	void				ExpandOrCollapse(BListItem* super,
									bool expand);

private:
			void				_Request(FolderItem* parent);
			void				_Loaded(BMessage* reply);
			FolderItem*			_FindItem(const char* path) const;
			bool				_IsEffectivelyChecked(
									const FolderItem* item) const;
			void				_Toggle(FolderItem* item);
			void				_UpdatePartial();
			void				_Clear();

			BString				fAccount;
			BStringList			fInitial;
			BMessage*			fModification;
			bool				fRootLoaded;
};


#endif	// FOLDERS_VIEW_H
