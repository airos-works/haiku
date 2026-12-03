/*
 * Copyright 2003-2013 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 *		Jérôme Duval, jerome.duval@free.fr
 *		Michael Phipps
 *		John Scipione, jscipione@gmail.com
 */
#ifndef SCREEN_SAVER_WINDOW_H
#define SCREEN_SAVER_WINDOW_H


#include <DirectWindow.h>

#include "PasswordWindow.h"
#include "ScreenSaverSettings.h"

#include <MobilePrefsKit.h>


class BMessage;
class BRect;
class BTextControl;

class FadeView;
class ModulesView;
class TabView;


class ScreenSaverWindow : public BWindow {
public:
								ScreenSaverWindow();
	virtual						~ScreenSaverWindow();

	virtual	void				MessageReceived(BMessage* message);
	virtual	void				ScreenChanged(BRect frame, color_space space);
	virtual	bool				QuitRequested();

			void				LoadSettings();

	virtual	void				FrameResized(float width, float height);

private:
			// Touch presentation (end of ScreenSaverWindow.cpp)
			enum MobilePage {
				kMobileNoPage,
				kMobileRunTime,
				kMobileOffTime,
				kMobileLockTime,
				kMobileModules,
				kMobileOptions,
				kMobilePassword
			};

			void				_SetMobileView(bool mobile);
			void				_RebuildMobile();
			BView*				_BuildMobileView();
			BView*				_BuildMobilePage(MobilePage page,
									bool phone);
			void				_ShowMobilePage(MobilePage page);
			void				_UpdateMobile();
			void				_RestoreSettingsBox();
			bool				_HandleMobileMessage(BMessage* message);

			float				fMinWidth;
			float				fMinHeight;
			ScreenSaverSettings	fSettings;
			PasswordWindow*		fPasswordWindow;

			FadeView*			fFadeView;
			ModulesView*		fModulesView;
			TabView*			fTabView;

			BPrivate::MobilePrefs::WindowPresentation fPresentation;
			BMobileKit::NavigationView* fMobileNavigation;
			BMobileKit::TableView* fMobileTable;
			BMobileKit::TableView* fMobilePageTable;
			BGroupView*			fMobileOptions;
			BTextControl*		fMobilePassword;
			BTextControl*		fMobileConfirm;
			MobilePage			fMobilePage;
};


static const int32 kMsgUpdateList = 'UPDL';


#endif	// SCREEN_SAVER_WINDOW_H
