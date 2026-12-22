/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef AIR_VIEW_APP_H
#define AIR_VIEW_APP_H


#include <Application.h>

#include "AppSettings.h"


class BFilePanel;


class AirViewApp : public BApplication {
public:
								AirViewApp();
	virtual						~AirViewApp();

	virtual	void				ArgvReceived(int32 argc, char** argv);
	virtual	void				ReadyToRun();
	virtual	void				RefsReceived(BMessage* message);
	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();
	virtual	void				AboutRequested();

			AppSettings*		Settings() { return &fSettings; }

	static	bool				IsDesktopComposited();
									// whether windows can be seen through

private:
			void				_ShowOpenPanel();
			void				_QuitWhenDone();

			AppSettings			fSettings;
			BFilePanel*			fOpenPanel;
			bool				fPanelOpen;
			int32				fWindowCount;
};


#define my_app dynamic_cast<AirViewApp*>(be_app)


#endif	// AIR_VIEW_APP_H
