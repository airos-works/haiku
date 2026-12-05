/*
 * Copyright 2019, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 *
 * Author:
 *		Preetpal Kaur <preetpalok123@gmail.com>
 */


#ifndef INPUT_WINDOW_H
#define INPUT_WINDOW_H


#include <CardView.h>
#include <Input.h>
#include <ListView.h>
#include <Message.h>
#include <Window.h>

#include "MouseSettings.h"

#include <MobileKit.h>


class InputWindow : public BWindow
{
public:
							InputWindow(BRect rect);
		void				MessageReceived(BMessage* message);
		void				Show();
		void				Hide();

private:
		status_t			FindDevice();
		void				AddDevice(BInputDevice* device);

		// touch layout (InputWindowMobile.cpp)
		void				_SetMobileView(bool mobile);
		BMobileKit::Settings::FormPage* _MobileRoot();
		BMobileKit::Settings::FormPage* _MobileDevicePage(const char* name);
		BMobileKit::Settings::FormPage* _MobileButtonsPage(const char* name);
		int32				_DeviceIndex(const char* name);
		void				_ShowDevice(const char* name);

private:
		BListView*			fDeviceListView;
		BCardView*			fCardView;

		MultipleMouseSettings 	fMultipleMouseSettings;

		BMobileKit::Settings::WindowPresentation fMobileMode;
		BMobileKit::Settings::FormNavigator* fNavigator;
		BString				fMobileTypingTest;
};

#endif /* INPUT_WINDOW_H */
