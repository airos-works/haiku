/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef VERIFY_WINDOW_H
#define VERIFY_WINDOW_H


#include <Window.h>

#include "FingerprintView.h"


class BButton;
class BStringView;
class BTextView;


static const uint32 kMsgPromptCancel = 'fpPC';
	// "request": the user closed the prompt
static const uint32 kMsgPromptStatus = 'fpPS';
	// "text", "state" (FingerprintView::state)
static const uint32 kMsgPromptClose = 'fpPX';


/*!	The server's own prompt for a verification, unless the application asked
	for none: who asks and why, and what the reader wants.
*/
class VerifyWindow : public BWindow {
public:
								VerifyWindow(int32 request, team_id team,
									const char* appName, const char* reason);

	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

			void				SetStatus(const char* text,
									FingerprintView::state state);
				// locks the window itself

private:
			int32				fRequest;
			FingerprintView*	fFingerprint;
			BStringView*		fStatus;
			BButton*			fCancelButton;
};


#endif	// VERIFY_WINDOW_H
