/*
 * Copyright 2003-2016 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The views of the ScreenSaver window, shared by its desktop and touch
 * presentations.
 */
#ifndef SCREEN_SAVER_VIEWS_H
#define SCREEN_SAVER_VIEWS_H


#include <Box.h>
#include <Button.h>
#include <CheckBox.h>
#include <ListView.h>
#include <Slider.h>
#include <String.h>
#include <TabView.h>
#include <TextView.h>

#include "ScreenCornerSelector.h"
#include "ScreenSaverSettings.h"


class BScreenSaver;
class PreviewView;
class ScreenSaverRunner;


const uint32 kPreviewMonitorGap = 16;
const uint32 kMinSettingsWidth = 230;
const uint32 kMinSettingsHeight = 120;

const int32 kMsgSaverSelected = 'SSEL';
const int32 kMsgPasswordCheckBox = 'PWCB';
const int32 kMsgRunSliderChanged = 'RSch';
const int32 kMsgRunSliderUpdate = 'RSup';
const int32 kMsgPasswordSliderChanged = 'PWch';
const int32 kMsgPasswordSliderUpdate = 'PWup';
const int32 kMsgChangePassword = 'PWBT';
const int32 kMsgEnableScreenSaverBox = 'ESCH';

const int32 kMsgTurnOffCheckBox = 'TUOF';
const int32 kMsgTurnOffSliderChanged = 'TUch';
const int32 kMsgTurnOffSliderUpdate = 'TUup';

const int32 kMsgFadeCornerChanged = 'fdcc';
const int32 kMsgNeverFadeCornerChanged = 'nfcc';

const float kWindowWidth = 446.0f;
const float kWindowHeight = 325.0f;
const float kDefaultItemSpacingAt12pt = 12.0f * 0.85;


class TimeSlider : public BSlider {
public:
								TimeSlider(const char* name,
									uint32 changedMessage,
									uint32 updateMessage);
	virtual						~TimeSlider();

	virtual	void				SetValue(int32 value);

			void				SetTime(bigtime_t useconds);
			bigtime_t			Time() const;
	static	bigtime_t			TimeAt(int32 value);

private:
			void				_TimeToString(bigtime_t useconds,
									BString& string);
};


class TabView : public BTabView {
public:
								TabView();

	virtual	void				MouseDown(BPoint where);
};


class FadeView : public BView {
public:
								FadeView(const char* name,
									ScreenSaverSettings& settings);

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

			void				UpdateTurnOffScreen();
			void				UpdateStatus();

private:
			void				_UpdateColors();
			ScreenSaverSettings&	fSettings;
			uint32				fTurnOffScreenFlags;

			BCheckBox*			fEnableCheckBox;
			TimeSlider*			fRunSlider;

			BTextView*			fTurnOffNotSupported;
			BCheckBox*			fTurnOffCheckBox;
			TimeSlider*			fTurnOffSlider;

			BTextView*			fFadeNeverText;
			BTextView*			fFadeNowText;

			BCheckBox*			fPasswordCheckBox;
			TimeSlider*			fPasswordSlider;
			BButton*			fPasswordButton;

			ScreenCornerSelector*	fFadeNow;
			ScreenCornerSelector*	fFadeNever;

	friend class ScreenSaverWindow;
};


class ModulesView : public BView {
public:
								ModulesView(const char* name,
									ScreenSaverSettings& settings);
	virtual						~ModulesView();

	virtual	void				DetachedFromWindow();
	virtual	void				AttachedToWindow();
	virtual	void				AllAttached();
	virtual	void				MessageReceived(BMessage* message);

			void				EmptyScreenSaverList();
			void				PopulateScreenSaverList();

			void				SaveState();

			BScreenSaver*		ScreenSaver();

private:
	friend class TabView;
	friend class ScreenSaverWindow;

	static	int					_CompareScreenSaverItems(const void* left,
									const void* right);

			void				_CloseSaver();
			void				_OpenSaver();
			void				_AddNewScreenSaverToList(const char* name,
								BPath* path);
			void				_RemoveScreenSaverFromList(const char* name);

private:
		ScreenSaverSettings&	fSettings;

			BListView*			fScreenSaversListView;
			BButton*			fTestButton;

			ScreenSaverRunner*	fSaverRunner;
			BString				fCurrentName;

			BBox*				fSettingsBox;
			BView*				fSettingsView;

			PreviewView*		fPreviewView;

			team_id				fScreenSaverTestTeam;
};


#endif	// SCREEN_SAVER_VIEWS_H
