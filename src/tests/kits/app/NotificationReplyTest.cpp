/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 */


#include <Application.h>
#include <MessageRunner.h>
#include <Notification.h>
#include <StringList.h>

#include <stdio.h>
#include <string.h>


// On the desktop, run without arguments for the automatic timeout test.
// On either shell, pass "open", "button" or "dismiss" and follow the prompt.
class ReplyTest : public BApplication {
public:
	ReplyTest(int32 expected, bool byUser)
		:
		BApplication("application/x-vnd.airOS-notification-reply-test"),
		fExpected(expected),
		fByUser(byUser),
		fButton(-1),
		fPassed(false)
	{
	}

	virtual void ReadyToRun()
	{
		if (!_Send()) {
			fprintf(stderr, "Could not send test notifications\n");
			PostMessage(B_QUIT_REQUESTED);
		}
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case 'open':
				if (fButton >= 0 || message->FindInt32("button", &fButton) != B_OK
					|| fButton < 0) {
					PostMessage(B_QUIT_REQUESTED);
				}
				return;
			case 'done':
			{
				bool byUser;
				fPassed = message->FindBool("by_user", &byUser) == B_OK
					&& byUser == fByUser && fButton == fExpected;
				printf("button = %" B_PRId32 ", by_user = %d\n", fButton,
					message->GetBool("by_user", false));
				break;
			}
			case 'gone':
				fprintf(stderr, "Replaced notification sent a close reply\n");
				break;
			case 'time':
				fprintf(stderr, "No reply\n");
				break;
			default:
				BApplication::MessageReceived(message);
				return;
		}
		PostMessage(B_QUIT_REQUESTED);
	}

	bool Passed() const { return fPassed; }

private:
	bool _Send()
	{
		BMessage watchdog('time');
		if (BMessageRunner::StartSending(this, &watchdog, 65000000, 1) != B_OK)
			return false;

		BNotification notice(B_INFORMATION_NOTIFICATION);
		notice.SetGroup("Reply test");
		BString id;
		id.SetToFormat("replacement-%" B_PRId32, Team());
		notice.SetMessageID(id);
		notice.SetTitle("Original");
		notice.SetContent("Waiting for replacement");

		BMessage old('gone');
		BMessage activated('open');
		BMessage closed('done');
		BStringList buttons;
		buttons.Add("First");
		buttons.Add("Second");
		if (notice.SendWithReply(BMessenger(), &activated) != B_BAD_HANDLER
			|| notice.SendWithReply(this, NULL) != B_BAD_VALUE
			|| notice.SendWithReply(this, NULL, &closed, &buttons) != B_BAD_VALUE) {
			return false;
		}

		if (notice.SendWithReply(this, NULL, &old, NULL, 60000000) != B_OK)
			return false;

		notice.SetTitle("Updated");
		const char* instructions = !fByUser ? "Wait for timeout"
			: fExpected == 2 ? "Choose Second"
			: fExpected == 0 ? "Open the notification" : "Dismiss the notification";
		notice.SetContent(instructions);
		puts(instructions);
		fflush(stdout);
		return notice.SendWithReply(this, &activated, &closed, &buttons,
			fByUser ? 60000000 : 1500000) == B_OK;
	}

	int32 fExpected;
	bool fByUser;
	int32 fButton;
	bool fPassed;
};


int
main(int argc, char** argv)
{
	int32 expected = -1;
	if (argc == 2) {
		if (strcmp(argv[1], "open") == 0)
			expected = 0;
		else if (strcmp(argv[1], "button") == 0)
			expected = 2;
		else if (strcmp(argv[1], "dismiss") != 0)
			return 2;
	} else if (argc != 1)
		return 2;

	ReplyTest test(expected, argc == 2);
	test.Run();
	return test.Passed() ? 0 : 1;
}
