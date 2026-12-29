/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _NOTIFICATION_CENTER_WINDOW_H
#define _NOTIFICATION_CENTER_WINDOW_H

#include <Messenger.h>
#include <NotificationHistory.h>
#include <Window.h>

#include <vector>


class BButton;
class BListView;
class BMenuField;
class BPopUpMenu;
class BStringView;
class BTextView;


class NotificationCenterWindow : public BWindow {
public:
								NotificationCenterWindow(BMessenger owner);
	virtual						~NotificationCenterWindow();

	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

			void				Refresh(const NotificationHistory::Entries& entries,
									bool quiet);

private:
	struct Row {
		int64 serial;
		BString signature;
		BString source;
		BString title;
		BString detail;
		BString time;
		std::vector<BString> buttons;
	};

			const Row*			_Selected() const;
			void				_Filter();
			void				_Select();

			BMessenger			fOwner;
			BPopUpMenu*			fApps;
			BStringView*		fStatus;
			BListView*			fList;
			BTextView*			fDetail;
			BButton*			fClear;
			BButton*			fDismiss;
			BButton*			fOpen;
			BMenuField*			fActions;
			BString				fFilter;
			std::vector<Row>	fRows;
};

#endif
