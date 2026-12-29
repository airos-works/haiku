/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#include <AppUsage.h>
#include <NotificationHistory.h>
#include <NotificationQuietMode.h>

#include <stdio.h>
#include <vector>


#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "Check failed at line %d: %s\n", __LINE__, #condition); \
		return 1; \
	} \
} while (false)


int
main()
{
	NotificationHistory history;
	BMessage notice;
	notice.AddString("_signature", "application/x-test-a");
	notice.AddString("_group", "Downloads");
	notice.AddString("_messageID", "42");
	notice.AddString("_title", "Original");
	notice.AddInt32("_type", B_PROGRESS_NOTIFICATION);
	notice.AddFloat("_progress", 0.5f);
	BMessage icon, closed('done'), activated('open');
	notice.AddMessage("_icon", &icon);
	notice.AddMessage("_reply:activated", &activated);
	notice.AddMessage("_reply:closed", &closed);
	notice.AddString("_buttons", "Pause");
	int64 first = history.Add(notice).serial;
	notice.SetString("_signature", "application/x-test-b");
	int64 second = history.Add(notice).serial;
	notice.SetString("_group", "Uploads");
	int64 third = history.Add(notice).serial;
	CHECK(history.Items().size() == 3);

	int64 retired;
	notice.SetString("_group", "Downloads");
	notice.SetString("_title", "New");
	int32 previous;
	const NotificationEntry& replacement = history.Add(notice, &retired, &previous);
	CHECK(previous == 50);
	CHECK(retired == second && history.Items().size() == 3);
	CHECK(history.Find(first) != NULL && history.Find(third) != NULL);
	CHECK(history.Find(second) == NULL);
	CHECK(replacement.title == "New" && replacement.detail.FindFirst("50%") >= 0);
	CHECK(!replacement.archive.HasMessage("_icon"));
	history.Remove(second, -1, true);
	CHECK(history.Items().size() == 3);
	CHECK(replacement.archive.HasMessage("_reply:activated"));
	history.Expire(replacement.serial);
	CHECK(!replacement.archive.HasMessage("_reply:activated"));
	CHECK(!replacement.archive.HasMessage("_reply:closed"));
	CHECK(!replacement.archive.HasString("_buttons"));
	CHECK(history.Items().size() == 3);
	history.Clear(true);
	CHECK(history.Items().empty());

	notice.RemoveName("_messageID");
	first = history.Add(notice).serial;
	for (int i = 0; i < 50; i++)
		history.Add(notice, &retired);
	CHECK(history.Items().size() == 50 && retired == first);
	CHECK(history.Find(first) == NULL);
	history.Clear(false);

	AppUsage app("Test", "application/x-test-a");
	app.SetBanner(false);
	app.SetSound(false);
	app.SetPreview(false);
	app.SetPersistent(true);
	BMessage storage;
	CHECK(storage.AddFlat("app_usage", &app) == B_OK);
	AppUsage loaded;
	CHECK(storage.FindFlat("app_usage", &loaded) == B_OK);
	CHECK(loaded.Allowed() && !loaded.ShowBanner() && !loaded.PlaySound());
	CHECK(!loaded.ShowPreview() && loaded.Persistent());

	BMessage legacy;
	legacy.AddString("name", app.AppName());
	legacy.AddString("signature", app.Signature());
	legacy.AddBool("allow", false);
	std::vector<char> buffer(legacy.FlattenedSize());
	CHECK(legacy.Flatten(buffer.data(), buffer.size()) == B_OK);
	CHECK(loaded.Unflatten(app.TypeCode(), buffer.data(), buffer.size()) == B_OK);
	CHECK(!loaded.Allowed() && loaded.ShowBanner() && loaded.PlaySound());
	CHECK(loaded.ShowPreview() && !loaded.Persistent());
	BMessage pause;
	pause.AddInt64("quiet_until", 4600);
	CHECK(NotificationQuietMode::Read(pause, 1000) == 4600);
	CHECK(NotificationQuietMode::Read(pause, 4599) == 4600);
	CHECK(NotificationQuietMode::Read(pause, 4600) == 0);
	CHECK(NotificationQuietMode::Read(pause, 5600) == 0);
	pause.AddBool(kQuietName, true);
	CHECK(NotificationQuietMode::Read(pause, 5600) == B_INFINITE_TIMEOUT);
	puts("Notification history and settings passed");
	return 0;
}
