/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef FINGERPRINT_WINDOW_H
#define FINGERPRINT_WINDOW_H


#include <String.h>
#include <Window.h>

#include <vector>

#include <Fingerprint.h>
#include <MobileKit.h>

#include "FingerprintView.h"


class BBitmap;
class BButton;
class BListView;
class BStringView;
class ActivityPage;


const char* finger_label(int32 finger);
const char* result_text(status_t status);


struct PrintInfo {
	BString		id;
	int32		finger;
	BString		name;
	time_t		created;
};


class FingerprintWindow : public BWindow {
public:
								FingerprintWindow();
	virtual						~FingerprintWindow();
	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

			// the touch layout (FingerprintMobile.cpp)
			void				LeavingPage(BMobileKit::Settings::ListPage* page);

private:
			status_t			_Send(BMessage& request, BMessage& reply);
			void				_Refresh();
			void				_UpdateButtons();
			void				_Start(BMessage& request, const char* text);
			void				_Event(BMessage* message);
			void				_Activity(const char* text,
									FingerprintView::state state,
									bool active);
			void				_SetStatus(const char* text);
			void				_SetGlyph(FingerprintView::state state);
			void				_SetProgress(int32 done, int32 total);
			void				_Enroll(int32 finger);
			void				_Test();
			void				_Cancel();
			void				_Remove(const char* id);
	static	status_t			_RemoveThread(void* data);
			const PrintInfo*	_FindPrint(const char* id) const;

			// the touch layout (FingerprintMobile.cpp)
			void				_BuildMobile();
			void				_SetMobileView(bool mobile);
			bool				_MobileMessage(BMessage* message);
			void				_RefreshMobile();
			void				_BuildPage(BMobileKit::Settings::ListPage* page);
			ActivityPage*		_NewActivityPage(bool enroll, int32 finger);
			ActivityPage*		_ActivityPage();
			void				_UpdateActivityPage(ActivityPage* page);
			void				_AskRemove(const char* id);
			void				_Rename(const char* id, const char* name);

			BGroupView*			fDesktop;
			BStringView*		fReader;
			BListView*			fList;
			BButton*			fAddButton;
			BButton*			fRemoveButton;
			BButton*			fTestButton;
			BButton*			fCancelButton;
			FingerprintView*	fGlyph;
			BStringView*		fStatus;

			bool				fAvailable;
			BString				fReaderName;
			std::vector<PrintInfo> fPrints;
			int32				fEnrolled[B_FINGER_RIGHT_LITTLE + 1];
			int32				fRequest;
			uint32				fRequestWhat;
			int32				fRequestFinger;
			int32				fStages;

			// what the reader is doing, for the touch layout's pages
			BString				fActivityText;
			FingerprintView::state fActivityState;
			int32				fProgressDone;
			int32				fProgressTotal;

			BMobileKit::Settings::ListNavigator* fMobile;
			BBitmap*			fPrintIcon;
			BMobileKit::Settings::WindowPresentation fPresentation;
};


#endif	// FINGERPRINT_WINDOW_H
