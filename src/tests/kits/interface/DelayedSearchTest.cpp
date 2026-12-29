/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 */


#include <Application.h>
#include <MessageDebouncer.h>
#include <MobileKit.h>

#include <stdio.h>


using namespace BMobileKit;


static const bigtime_t kDelay = 150000;


class TestWindow : public BWindow {
public:
	TestWindow()
		:
		BWindow(BRect(50, 50, 520, 380), "Delayed search", B_TITLED_WINDOW, 0),
		trigger(this, 'wake')
	{
		field = new BTextControl("Filter", "", new BMessage('done'));
		field->SetModificationMessage(new BMessage('edit'));
		search = new SearchField("query", "Search", new BMessage('find'));
		bar = new SearchBar("bar", "Filter", new BMessage('live'),
			new BMessage('send'), new BMessage('stop'));
		const char* labels[] = { "All", "Unread", NULL };
		bar->SetScopes(labels);
		BLayoutBuilder::Group<>(this, B_VERTICAL)
			.Add(field)
			.Add(search)
			.Add(bar)
			.AddGlue();
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case 'wake':
				wakes++;
				if (trigger.IsDue(message)) {
					fired++;
					fireTime = system_time();
				}
				break;
			case 'edit':
				edits++;
				lastEdit = field->Text();
				break;
			case 'done':
				editsAtCommit = edits;
				break;
			case 'find':
				finds++;
				query = message->GetString("text", "<missing>");
				break;
			case 'live':
				filters++;
				filter = message->GetString("text", "<missing>");
				scope = message->GetInt32("scope", -1);
				break;
			case 'send':
				submits++;
				break;
			case 'stop':
				cancels++;
				break;
			default:
				BWindow::MessageReceived(message);
		}
	}

	void Wait(bigtime_t duration = 3 * kDelay)
	{
		Unlock();
		snooze(duration);
		Lock();
	}

	BMessageDebouncer trigger;
	BTextControl* field;
	SearchField* search;
	SearchBar* bar;
	int wakes = 0, fired = 0, edits = 0, editsAtCommit = -1;
	int finds = 0, filters = 0, submits = 0, cancels = 0;
	int32 scope = -1;
	bigtime_t fireTime = 0;
	BString lastEdit, query, filter;
};


#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #condition); \
	return false; } } while (0)


static bool
run_tests(TestWindow* window)
{
	BHandler detached;
	BMessageDebouncer invalid(&detached, 'wake');
	CHECK(invalid.Schedule(kDelay) == B_BAD_HANDLER);
	CHECK(!invalid.IsPending());

	BMessageDebouncer& trigger = window->trigger;
	CHECK(trigger.Schedule(0) == B_BAD_VALUE);
	CHECK(trigger.Schedule(B_INFINITE_TIMEOUT) == B_BAD_VALUE);
	CHECK(trigger.Schedule(kDelay) == B_OK);
	// Leave the original wake in the port while postponing the deadline.
	snooze(kDelay * 2);
	bigtime_t expected = system_time() + kDelay;
	for (int i = 0; i < 100; i++)
		CHECK(trigger.Schedule(kDelay) == B_OK);
	window->Wait();
	printf("101 schedules, wakeups = %d, executions = %d\n", window->wakes, window->fired);
	CHECK(window->wakes == 2 && window->fired == 1);
	CHECK(window->fireTime >= expected && !trigger.IsPending());

	CHECK(trigger.Schedule(kDelay) == B_OK);
	snooze(kDelay * 2);
	trigger.Cancel();
	CHECK(trigger.Schedule(10 * kDelay) == B_OK);
	window->Wait();
	CHECK(trigger.IsPending() && window->fired == 1);
	CHECK(trigger.Schedule(kDelay) == B_OK);
	window->Wait();
	CHECK(window->fired == 2);

	const char enter = B_ENTER;
	const char escape = B_ESCAPE;
	BTextControl* field = window->field;
	SearchField* search = window->search;
	SearchBar* bar = window->bar;
	CHECK(field->ModificationDelay() == 0 && search->ModificationDelay() == 0);
	field->SetText("a");
	search->TextView()->Insert("a");
	window->Wait();
	CHECK(window->edits == 1 && window->finds == 1);

	field->SetModificationDelay(kDelay);
	search->SetModificationDelay(kDelay);
	bar->SetModificationDelay(kDelay);
	for (int i = 0; i < 10; i++) {
		field->SetText("air");
		search->TextView()->SetText("air");
		bar->SearchFieldView()->TextView()->SetText("air");
	}
	window->Wait();
	CHECK(window->edits == 2 && window->lastEdit == "air");
	CHECK(window->finds == 2 && window->query == "air");
	CHECK(window->filters == 1 && window->filter == "air" && window->scope == 0);

	field->SetModificationDelay(10 * kDelay);
	field->MakeFocus(true);
	field->TextView()->SetText("package");
	field->TextView()->KeyDown(&enter, 1);
	search->TextView()->SetText("pending");
	search->SetText("silent");
	bar->SetModificationDelay(10 * kDelay);
	bar->SearchFieldView()->TextView()->SetText("send");
	bar->SearchFieldView()->TextView()->KeyDown(&enter, 1);
	window->Wait();
	CHECK(window->editsAtCommit == 3 && window->lastEdit == "package");
	CHECK(window->finds == 2);
	CHECK(window->filters == 2 && window->submits == 1 && window->filter == "send");

	search->SetModificationDelay(10 * kDelay);
	search->TextView()->SetText("erase");
	search->TextView()->KeyDown(&escape, 1);
	bar->SearchFieldView()->TextView()->SetText("cancel");
	BControl* cancel = dynamic_cast<BControl*>(bar->FindView("cancel"));
	CHECK(cancel != NULL && cancel->Invoke() == B_OK);
	window->Wait();
	CHECK(window->finds == 3 && window->query.IsEmpty());
	CHECK(window->filters == 3 && window->cancels == 1 && window->filter.IsEmpty());

	SegmentedControl* scopes = dynamic_cast<SegmentedControl*>(bar->FindView("scopes"));
	CHECK(scopes != NULL);
	bar->SearchFieldView()->TextView()->SetText("draft");
	scopes->Select(1);
	CHECK(scopes->Invoke() == B_OK);
	window->Wait();
	CHECK(window->filters == 4 && window->scope == 1 && window->filter == "draft");

	field->SetText("flush");
	field->SetModificationDelay(0);
	search->TextView()->SetText("flush");
	search->SetModificationDelay(0);
	window->Wait();
	CHECK(window->edits == 4 && window->finds == 4);
	CHECK(window->filters == 4);

	field->SetModificationDelay(kDelay);
	BMessage archive;
	CHECK(field->Archive(&archive) == B_OK);
	BTextControl restored(&archive);
	CHECK(restored.ModificationDelay() == kDelay);
	field->SetText("discard");
	field->SetModificationMessage(new BMessage('edit'));
	window->Wait();
	CHECK(window->edits == 4);
	search->SetModificationDelay(kDelay);
	field->SetText("remove");
	search->TextView()->SetText("remove");
	field->RemoveSelf();
	search->RemoveSelf();
	delete field;
	delete search;
	window->Wait();
	CHECK(window->edits == 4 && window->finds == 4);
	return true;
}


int
main()
{
	BApplication app("application/x-vnd.airOS-delayed-search-test");
	TestWindow* window = new TestWindow;
	window->Show();
	window->Lock();
	bool success = run_tests(window);
	window->Quit();
	printf("Delayed search %s\n", success ? "passed" : "failed");
	return success ? 0 : 1;
}
