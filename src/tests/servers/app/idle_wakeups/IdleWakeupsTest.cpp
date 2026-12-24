/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Checks what replaced timers that woke up an idle desktop: window pulses
	that start and stop with the views that need them, the app_server telling
	about changes of the window list, and the registrar's retry of messages
	that could not be delivered at first.

	Needs a running desktop. Every wait has a deadline.
*/


#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <Looper.h>
#include <Roster.h>
#include <TextView.h>
#include <View.h>
#include <Window.h>

#include <WindowInfo.h>


static const char* kSignature = "application/x-vnd.Haiku-IdleWakeupsTest";
static const char* kOtherSignature = "application/x-vnd.Haiku-DeskCalc";

static int sFailures = 0;


static void
check(const char* what, bool ok, const char* detail = "")
{
	printf("%s: %s%s%s\n", ok ? "ok  " : "FAIL", what, *detail ? ", " : "",
		detail);
	if (!ok)
		sFailures++;
}


// #pragma mark - pulses


class PulseWindow : public BWindow {
public:
	PulseWindow()
		:
		BWindow(BRect(100, 100, 300, 200), "pulses", B_TITLED_WINDOW, 0),
		fPulses(0),
		fElapsed(0)
	{
	}

	virtual void DispatchMessage(BMessage* message, BHandler* handler)
	{
		if (message->what == B_PULSE)
			atomic_add(&fPulses, 1);
		BWindow::DispatchMessage(message, handler);
	}

	int32 CountPulses(bigtime_t time)
	{
		const bigtime_t start = system_time();
		atomic_set(&fPulses, 0);
		snooze(time);
		const int32 count = atomic_get(&fPulses);
		fElapsed = system_time() - start;
		return count;
	}

	/*!	Whether a \a count from CountPulses() fits the \a rate. A busy machine
		can take much longer over it than it was asked to.
	*/
	bool IsRate(int32 count, bigtime_t rate) const
	{
		const int32 expected = fElapsed / rate;
		return count >= expected / 2 && count <= expected + 2;
	}

private:
	int32		fPulses;
	bigtime_t	fElapsed;
};


static void
check_pulses(PulseWindow* window, const char* what, bool expected)
{
	// one may still be on its way
	snooze(300000);
	const int32 count = window->CountPulses(1000000);
	char detail[64];
	snprintf(detail, sizeof(detail), "%d pulses in 1 s", (int)count);
	check(what, expected ? window->IsRate(count, 100000) : count == 0, detail);
}


static void
test_pulses()
{
	PulseWindow* window = new PulseWindow();
	window->Lock();
	window->SetPulseRate(100000);
	window->Unlock();
	window->Show();
	check_pulses(window, "pulses the application asked for", true);

	window->Lock();
	window->SetPulseRate(0);
	window->Unlock();
	check_pulses(window, "rate 0 stops them", false);
	window->PostMessage(B_QUIT_REQUESTED);

	// a rate alone starts pulses, so take the default one (two per second)
	window = new PulseWindow();
	BView* view = new BView(BRect(0, 0, 10, 10), "pulse", 0, B_WILL_DRAW);
	window->AddChild(view);
	window->Show();
	check_pulses(window, "no view needs pulses", false);

	window->Lock();
	view->SetFlags(view->Flags() | B_PULSE_NEEDED);
	window->Unlock();
	int32 count = window->CountPulses(2300000);
	check("a view needs pulses", window->IsRate(count, 500000));

	window->Lock();
	view->SetFlags(view->Flags() & ~B_PULSE_NEEDED);
	window->Unlock();
	snooze(700000);
	check("the view needs them no longer", window->CountPulses(1200000) == 0);

	window->Lock();
	view->SetFlags(view->Flags() | B_PULSE_NEEDED);
	window->Unlock();
	count = window->CountPulses(2300000);
	check("the view needs them again", window->IsRate(count, 500000));
	window->PostMessage(B_QUIT_REQUESTED);

	// a view that found the pulses off gets them once a text view, which sets
	// a rate of its own, comes along
	window = new PulseWindow();
	window->SetPulseRate(0);
	view = new BView(BRect(0, 0, 10, 10), "pulse", 0, B_PULSE_NEEDED);
	window->AddChild(view);
	window->Show();
	check_pulses(window, "rate 0, although a view needs pulses", false);
	window->Lock();
	window->AddChild(new BTextView(BRect(20, 0, 100, 50), "text",
		BRect(0, 0, 80, 50), B_FOLLOW_ALL, B_WILL_DRAW));
	window->Unlock();
	count = window->CountPulses(2300000);
	check("a text view turns them on for the others",
		window->IsRate(count, 500000));
	window->PostMessage(B_QUIT_REQUESTED);

	// a text view needs them for its blinking caret only
	window = new PulseWindow();
	BTextView* text = new BTextView(BRect(0, 0, 100, 50), "text",
		BRect(0, 0, 100, 50), B_FOLLOW_ALL, B_WILL_DRAW | B_PULSE_NEEDED);
	window->AddChild(text);
	window->Show();
	window->Activate();
	snooze(700000);
	check("a text view without the focus", window->CountPulses(1200000) == 0);
	window->Lock();
	text->MakeFocus();
	const bool active = window->IsActive();
	window->Unlock();
	count = window->CountPulses(2300000);
	check("a text view with the focus", !active || count >= 3,
		active ? "" : "skipped, the window is not active");
	window->Lock();
	text->MakeFocus(false);
	window->Unlock();
	snooze(700000);
	check("a text view that lost the focus",
		window->CountPulses(1200000) == 0);
	window->PostMessage(B_QUIT_REQUESTED);
}


// #pragma mark - window list


static bool
window_list_changed(port_id port)
{
	int32 code;
	return read_port_etc(port, &code, NULL, 0, B_RELATIVE_TIMEOUT, 2000000)
			>= 0 && code == BPrivate::kWindowListChanged;
}


static void
drain(port_id port)
{
	int32 code;
	while (read_port_etc(port, &code, NULL, 0, B_RELATIVE_TIMEOUT, 300000)
			>= 0) {
	}
}


static void
test_window_list()
{
	port_id port = create_port(1, "window list");
	check("watch the window list", BPrivate::watch_window_list(port) == B_OK);
	check("watch it again", BPrivate::watch_window_list(port) == B_OK);
	drain(port);

	BWindow* window = new BWindow(BRect(150, 150, 300, 250), "list",
		B_TITLED_WINDOW, 0);
	window->Show();
	check("a new window", window_list_changed(port));
	drain(port);

	window->Lock();
	window->SetTitle("another title");
	window->Unlock();
	check("a new title", window_list_changed(port));
	drain(port);

	window->Lock();
	window->Minimize(true);
	window->Unlock();
	check("a minimized window", window_list_changed(port));
	drain(port);

	window->Lock();
	window->Minimize(false);
	window->Unlock();
	check("a window shown again", window_list_changed(port));
	drain(port);

	window->Lock();
	window->SetWorkspaces(1 << 1);
	window->Unlock();
	check("a window in another workspace", window_list_changed(port));
	drain(port);

	window->PostMessage(B_QUIT_REQUESTED);
	check("a closed window", window_list_changed(port));

	delete_port(port);
	check("a port that is gone",
		BPrivate::watch_window_list(port) != B_OK);
}


// #pragma mark - undelivered messages


class RosterLooper : public BLooper {
public:
	RosterLooper()
		:
		BLooper("roster looper", B_NORMAL_PRIORITY, 1),
		fLaunched(0),
		fQuit(0)
	{
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == B_SOME_APP_LAUNCHED)
			atomic_add(&fLaunched, 1);
		else if (message->what == B_SOME_APP_QUIT)
			atomic_add(&fQuit, 1);
		else
			BLooper::MessageReceived(message);
	}

	int32	fLaunched;
	int32	fQuit;
};


static void
test_message_retry()
{
	RosterLooper* looper = new RosterLooper();
	looper->Run();
	be_roster->StartWatching(BMessenger(looper),
		B_REQUEST_LAUNCHED | B_REQUEST_QUIT);

	// While the looper is busy its port has room for a single message.
	looper->Lock();
	const int32 kRounds = 3;
	int32 rounds = 0;
	for (int32 i = 0; i < kRounds; i++) {
		team_id team;
		if (be_roster->Launch(kOtherSignature, (BMessage*)NULL, &team) != B_OK)
			break;
		snooze(500000);
		BMessenger(kOtherSignature, team).SendMessage(B_QUIT_REQUESTED);
		app_info info;
		for (int32 j = 0; j < 100; j++) {
			if (be_roster->GetRunningAppInfo(team, &info) != B_OK)
				break;
			snooze(50000);
		}
		rounds++;
	}
	looper->Unlock();

	const bigtime_t start = system_time();
	while ((atomic_get(&looper->fLaunched) < rounds
			|| atomic_get(&looper->fQuit) < rounds)
		&& system_time() - start < 5000000) {
		snooze(10000);
	}

	char detail[80];
	snprintf(detail, sizeof(detail), "%d launched, %d quit of %d, %d ms",
		(int)looper->fLaunched, (int)looper->fQuit, (int)rounds,
		(int)((system_time() - start) / 1000));
	check("messages to a full port arrive later", rounds == kRounds
		&& looper->fLaunched >= rounds && looper->fQuit >= rounds, detail);

	be_roster->StopWatching(BMessenger(looper));
	looper->PostMessage(B_QUIT_REQUESTED);
}


static status_t
run_tests(void*)
{
	test_pulses();
	test_window_list();
	test_message_retry();
	be_app->PostMessage(B_QUIT_REQUESTED);
	return B_OK;
}


int
main()
{
	setvbuf(stdout, NULL, _IOLBF, 0);

	BApplication app(kSignature);
	thread_id thread = spawn_thread(run_tests, "tests", B_NORMAL_PRIORITY,
		NULL);
	resume_thread(thread);
	app.Run();

	printf("%s\n", sFailures == 0 ? "all tests passed" : "some tests failed");
	return sFailures == 0 ? 0 : 1;
}
