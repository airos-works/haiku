/*
 * Copyright 2026, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */

#include "LEPasskeyWindow.h"

#include <string.h>

#include <Button.h>
#include <LayoutBuilder.h>
#include <String.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>
#include <Window.h>

#include <LESMPInitiator.h>


namespace {

const uint32 kChanged = 'leCh';
const uint32 kPair = 'leOK';


class PasskeyWindow : public BWindow {
public:
	PasskeyWindow(const char* application, const char* device, sem_id answer)
		:
		BWindow(BRect(0, 0, 1, 1), "Bluetooth pairing", B_TITLED_WINDOW,
			B_ASYNCHRONOUS_CONTROLS | B_NOT_RESIZABLE | B_NOT_ZOOMABLE
				| B_AUTO_UPDATE_SIZE_LIMITS | B_CLOSE_ON_ESCAPE),
		fAnswer(answer),
		fPasskey(-1)
	{
		BString question(application);
		question << " wants to pair with";
		fInput = new BTextControl("passkey", "Six-digit PIN:", "", NULL);
		fInput->TextView()->HideTyping(true);
		// Keep one extra character so an overlong paste can't silently
		// become a valid PIN.
		fInput->TextView()->SetMaxBytes(7);
		fInput->SetModificationMessage(new BMessage(kChanged));
		fPair = new BButton("Pair", new BMessage(kPair));
		fPair->SetEnabled(false);

		BLayoutBuilder::Group<>(this, B_VERTICAL)
			.SetInsets(B_USE_WINDOW_SPACING)
			.Add(new BStringView("question", question.String()))
			.Add(new BStringView("device", device))
			.AddStrut(B_USE_SMALL_SPACING)
			.Add(fInput)
			.AddGroup(B_HORIZONTAL)
				.AddGlue()
				.Add(new BButton("Cancel", new BMessage(B_QUIT_REQUESTED)))
				.Add(fPair)
			.End();
		fPair->MakeDefault(true);
		fInput->MakeFocus();
		CenterOnScreen();
	}

	void MessageReceived(BMessage* message) override
	{
		switch (message->what) {
			case kChanged:
				fPair->SetEnabled(_Valid());
				break;
			case kPair:
				if (fAnswer >= 0 && _Valid()) {
					const char* text = fInput->Text();
					fPasskey = 0;
					for (int i = 0; i < 6; i++)
						fPasskey = fPasskey * 10 + (text[i] - '0');
					_Finish();
				}
				break;
			default:
				BWindow::MessageReceived(message);
		}
	}

	bool QuitRequested() override
	{
		// The worker owns the window through timeout and link loss too.
		_Finish();
		return false;
	}

	bool TakePasskey(uint32& passkey) const
	{
		if (fPasskey < 0)
			return false;
		passkey = fPasskey;
		return true;
	}

private:
	void _Finish()
	{
		if (fAnswer >= 0) {
			release_sem(fAnswer);
			fAnswer = -1;
		}
	}

	bool _Valid() const
	{
		const char* text = fInput->Text();
		return fInput->TextView()->TextLength() == 6
			&& strspn(text, "0123456789") == 6;
	}

	sem_id fAnswer;
	int32 fPasskey;
	BTextControl* fInput;
	BButton* fPair;
};

} // unnamed namespace


bool
RequestLEPasskey(const char* application, const char* device,
	Bluetooth::LESMPUserAgent& agent, bigtime_t deadline, uint32& passkey)
{
	sem_id answer = create_sem(0, "LE passkey");
	if (answer < 0)
		return false;
	PasskeyWindow* window = new PasskeyWindow(application, device, answer);
	window->Show();
	status_t status = B_TIMED_OUT;
	while (system_time() < deadline && !agent.Cancelled()) {
		status = acquire_sem_etc(answer, 1, B_RELATIVE_TIMEOUT, 100000);
		if (status != B_TIMED_OUT && status != B_INTERRUPTED)
			break;
	}
	bool accepted = false;
	if (window->Lock()) {
		accepted = status == B_OK && system_time() < deadline
			&& !agent.Cancelled() && window->TakePasskey(passkey);
		window->Quit();
	}
	delete_sem(answer);
	return accepted;
}
