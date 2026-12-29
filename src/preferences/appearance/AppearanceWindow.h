/*
 * Copyright 2002-2025, Haiku. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		DarkWyrm (darkwyrm@earthlink.net)
 *		Alexander von Gluck, kallisti5@unixzen.com
 *		Stephan Aßmus <superstippi@gmx.de>
 */
#ifndef APPEARANCE_WINDOW_H
#define APPEARANCE_WINDOW_H


#include <Application.h>
#include <Button.h>
#include <Window.h>
#include <Message.h>
#include <TabView.h>

#include <MobileKit.h>

class ColorsView;
class CompositorSettingsView;
class AntialiasingSettingsView;
class FontView;
class LookAndFeelSettingsView;


class AppearanceWindow : public BWindow {
public:
									AppearanceWindow(BRect frame);
			void					MessageReceived(BMessage *message);

private:
			void					_UpdateButtons();
			bool					_IsDefaultable() const;
			bool					_IsRevertable() const;

			// the touch layout (AppearanceMobile.cpp)
			void					_BuildMobile();
			void					_SetMobileView(bool mobile);
			void					_RefreshMobile();
			void					_BuildPage(
										BMobileKit::Settings::ListPage* page);
			BMobileKit::Settings::ListPage* _NewPage(const char* id);
			bool					_MobileMessage(BMessage* message);

		BGroupView*					fDesktop;
		BMobileKit::Settings::ListNavigator* fMobile;
		BMobileKit::Settings::WindowPresentation fPresentation;

		ColorsView*					fColorsView;
		BButton*					fDefaultsButton;
		BButton*					fRevertButton;

		AntialiasingSettingsView* 	fAntialiasingSettings;
		CompositorSettingsView*		fCompositorSettings;
		FontView*					fFontSettings;
		LookAndFeelSettingsView*	fLookAndFeelSettings;
};


static const uint32 kMsgSetTheme = 'thme';
static const int32 kMsgUpdate = 'updt';
static const uint32 kMsgSetDefaults = 'dflt';
static const uint32 kMsgRevert = 'rvrt';


#endif /* APPEARANCE_WINDOW_H */
