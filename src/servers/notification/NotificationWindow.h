/*
 * Copyright 2010-2017, Haiku, Inc. All Rights Reserved.
 * Copyright 2008-2009, Pier Luigi Fiorini. All Rights Reserved.
 * Copyright 2004-2008, Michael Davidson. All Rights Reserved.
 * Copyright 2004-2007, Mikael Eiman. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _NOTIFICATION_WINDOW_H
#define _NOTIFICATION_WINDOW_H

#include <cmath>
#include <list>
#include <map>

#include <AppFileInfo.h>
#include <NotificationHistory.h>
#include <NotificationQuietMode.h>
#include <Path.h>
#include <String.h>
#include <Window.h>

#include "NotificationView.h"


class AppGroupView;
class AppUsage;
class NotificationCenterWindow;

struct property_info;

typedef std::pair<BString, BString> group_key;
typedef std::map<group_key, AppGroupView*> appview_t;
typedef std::map<BString, AppUsage*> appfilter_t;

extern const char* kSoundNames[];


class NotificationWindow : public BWindow {
public:
									NotificationWindow();
	virtual							~NotificationWindow();

	virtual	bool					QuitRequested();
	virtual	void					MessageReceived(BMessage*);
	virtual	void					WorkspaceActivated(int32, bool);
	virtual	void					FrameResized(float width, float height);
	virtual	void					ScreenChanged(BRect frame, color_space mode);

			int32					Timeout();
			float					Width();

			void					_ShowHide();

private:
	friend class AppGroupView;

			void					SetPosition();
			void					_Deliver(BMessage& request, BNotification* notification,
										const AppUsage* policy);
			void					_RemoveBanner(int64 serial);
			void					_QueueRefresh();
			void					_UpdateCenter(bool show = false);
			void					_ForgetApp(const BString& signature);
			void					_LoadSettings(bool startMonitor = false);
			void					_LoadAppFilters(BMessage& settings);
			void					_LoadGeneralSettings(BMessage& settings);
			void					_LoadDisplaySettings(BMessage& settings);

			std::list<std::pair<BString, BString> > fRecentApps;
			NotificationHistory		fHistory;
			NotificationCenterWindow* fCenter;
			NotificationQuietMode	fQuiet;
			bool					fRefreshPending;
			appview_t				fAppViews;
			appfilter_t				fAppFilters;

			float					fWidth;
			int32					fIconSize;
			int32					fTimeout;
			uint32					fPosition;
			bool					fShouldRun;
			BPath					fCachePath;
};

extern property_info main_prop_list[];

#endif	// _NOTIFICATION_WINDOW_H
