/*
 * Copyright 2003-2026, Haiku, Inc.
 * Distributed under the terms of the MIT license.
 *
 * Authors:
 *		Sikosis, Jérôme Duval
 *		yourpalal, Alex Wilson
 */
#ifndef MEDIA_WINDOW_H
#define MEDIA_WINDOW_H


#include <String.h>
#include <Window.h>

#include <MobileKit.h>

#include "MediaModel.h"


class BButton;
class BGroupView;
class BMessageRunner;
class Page;
class Sidebar;


//! The pages that are not in the sidebar: services stopped or restarting.
static const char* const kRestartPageKey = "restarting";
static const char* const kServerPageKey = "server";


class MediaWindow : public BWindow {
public:
								MediaWindow(BRect frame, const char* page);
	virtual						~MediaWindow();

	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

	virtual	BHandler*			ResolveSpecifier(BMessage* message,
									int32 index, BMessage* specifier,
									int32 what, const char* property);
	virtual	status_t			GetSupportedSuites(BMessage* data);

			const BString&		PageKey() const { return fPageKey; }

	//! Before Show(): lets air/OS Mobile show the touch layout.
			void				PrepareMobile();

private:
			void				_InitWindow();
			void				_StartWatching();
			void				_Rescan(bool force);
			void				_ScheduleRescan();
			void				_RebuildSidebar();
			void				_ShowPage(const char* key);
			Page*				_CreatePage(const char* key);
			void				_ShowServerDown();
			void				_SetDefault(BMessage* message);
			bool				_HandleScripting(BMessage* message);

			// touch layout (MediaWindowMobile.cpp)
			void				_SetMobileView(bool mobile);
			BMobileKit::Settings::FormPage* _MobileRoot();
			BMobileKit::Settings::FormPage* _MobilePage(const BString& key,
									const BString& title);
			void				_MobileOpen(const char* key);
			void				_MobileClaim(BMobileKit::Settings::FormPage* page,
									const BString& key);
			void				_MobileRelease();
			void				_MobileSidebarChanged();

	static	status_t			_RestartThread(void* data);
	static	bool				_RestartProgress(int stage,
									const char* message, void* cookie);

			Sidebar*			fSidebar;
			BGroupView*			fPageHolder;
			Page*				fPage;
			BString				fPageKey;
			BString				fWantedKey;
			BString				fPendingKey;
			BButton*			fRestartButton;

			MediaModel			fModel;
			bool				fServerRunning;
			bool				fWatching;
			thread_id			fRestartThread;
			BMessageRunner*		fRescanRunner;

			BGroupView*			fDesktopSlot;
			BMobileKit::Settings::WindowPresentation fMobileMode;
			BMobileKit::Settings::FormNavigator* fNavigator;
			BString				fMobileKeys;
};


#endif	// MEDIA_WINDOW_H
