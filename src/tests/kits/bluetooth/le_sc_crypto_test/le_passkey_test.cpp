/*
 * Copyright 2026, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 * Exercise the server's native PIN prompt without a Bluetooth adapter.
 */

#include "LEPasskeyWindow.h"

#include <Application.h>
#include <Button.h>
#include <TextControl.h>
#include <TextView.h>
#include <Window.h>

#include <LESMPInitiator.h>

#include <stdio.h>


class PromptTest : public Bluetooth::LESMPUserAgent {
public:
	enum Action { ACCEPT, CANCEL, DISCONNECT, TIMEOUT };

	PromptTest(Action action)
		:
		fAction(action),
		fStep(0),
		fFailed(false)
	{
	}

	bool Confirm(Bluetooth::LESMPMethod, uint32, bigtime_t) override
		{ return false; }
	void DisplayPasskey(uint32) override {}

	bool Cancelled() override
	{
		if (fAction == DISCONNECT)
			return true;
		if (fAction == TIMEOUT || fStep == 5)
			return false;
		BWindow* window = be_app->WindowAt(0);
		if (window == NULL || !window->Lock())
			return false;
		BTextControl* input = dynamic_cast<BTextControl*>(
			window->FindView("passkey"));
		BButton* pair = window->DefaultButton();
		if (input == NULL || pair == NULL || !input->TextView()->IsTypingHidden()
			|| pair->IsEnabled() != (fStep == 4)) {
			fFailed = true;
		} else if (fAction == CANCEL) {
			window->PostMessage(B_QUIT_REQUESTED);
			fStep = 5;
		} else if (fStep == 4) {
			pair->Invoke();
			fStep++;
		} else {
			const char* samples[] = { "12345", "12345x", "1234567", "001234" };
			input->TextView()->SelectAll();
			input->TextView()->Delete();
			input->TextView()->Insert(samples[fStep++]);
		}
		window->Unlock();
		return fFailed;
	}

	bool Run()
	{
		uint32 pin = 0xffffffff;
		bigtime_t timeout = fAction == TIMEOUT ? 300000 : 5000000;
		bool accepted = RequestLEPasskey("Summit", "Test peripheral", *this,
			system_time() + timeout, pin);
		if (fFailed || be_app->CountWindows() != 0)
			return false;
		return fAction == ACCEPT ? accepted && pin == 1234
			: !accepted && pin == 0xffffffff;
	}

private:
	Action fAction;
	int fStep;
	bool fFailed;
};


static status_t
RunTests(void*)
{
	bool passed = true;
	for (int i = PromptTest::ACCEPT; i <= PromptTest::TIMEOUT; i++) {
		PromptTest test((PromptTest::Action)i);
		bool ok = test.Run();
		printf("Passkey prompt case %d: %s\n", i, ok ? "PASS" : "FAIL");
		passed &= ok;
	}
	be_app->PostMessage(B_QUIT_REQUESTED);
	return passed ? B_OK : B_ERROR;
}


int
main()
{
	BApplication app("application/x-vnd.Haiku-LEPasskeyTest");
	thread_id worker = spawn_thread(RunTests, "Pairing tests",
		B_NORMAL_PRIORITY, NULL);
	if (worker < 0 || resume_thread(worker) != B_OK)
		return 1;
	app.Run();
	status_t result;
	return wait_for_thread(worker, &result) == B_OK && result == B_OK ? 0 : 1;
}
