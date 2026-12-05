/*
 * Copyright 2006, Axel Dörfler, axeld@pinc-software.de. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLICATION_TYPES_WINDOW_H
#define APPLICATION_TYPES_WINDOW_H


#include <Alert.h>
#include <Mime.h>
#include <String.h>
#include <Window.h>

#include <MobilePrefsKit.h>

class BButton;
class BListView;
class BMenuField;
class BMimeType;
class BOutlineListView;
class BStringView;
class BTextView;

class MimeTypeListView;
class StringView;


class ApplicationTypesWindow : public BWindow {
	public:
		ApplicationTypesWindow(const BMessage& settings);
		virtual ~ApplicationTypesWindow();

		virtual void MessageReceived(BMessage* message);
		virtual bool QuitRequested();
		virtual void FrameResized(float width, float height);

	private:
		BRect _Frame(const BMessage& settings) const;
		void _SetType(BMimeType* type, int32 forceUpdate = 0);
		void _UpdateCounter();
		void _RemoveUninstalled();

		// Touch presentation (ApplicationTypesWindowMobile.cpp)
		void _SetMobileView(bool mobile);
		void _RebuildMobile();
		void _SelectMobileApp();
		BView* _BuildMobileList(bool phone);
		BView* _BuildMobileApp(bool phone);
		void _UpdateMobile();
		bool _HandleMobileMessage(BMessage* message);

	private:
		BMimeType		fCurrentType;

		MimeTypeListView* fTypeListView;
		BButton*		fRemoveTypeButton;

		StringView*		fNameView;
		StringView*		fSignatureView;
		StringView*		fPathView;

		StringView*		fVersionView;
		StringView*		fDescriptionLabel;
		BTextView*		fDescriptionView;

		BButton*		fTrackerButton;
		BButton*		fLaunchButton;
		BButton*		fEditButton;

		BPrivate::MobilePrefs::WindowPresentation fPresentation;
		BMobileKit::NavigationView* fMobileNavigation;
		BMobileKit::TableView* fMobileList;
		BMobileKit::TableView* fMobileApp;
		BString			fMobileSignature;
};

#endif	// APPLICATION_TYPES_WINDOW_H
