/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Gives a window a longer title, and another one a shorter one. The screen has
// to look as with a window that had this title from the start: with compositing
// enabled, the tab casts a shadow on what is above and beside it. Run
// unobscured.

#include <stdio.h>

#include <Application.h>
#include <Bitmap.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <AutoDeleter.h>


static const BRect kArea(100, 100, 599, 299);
static const BRect kFrame(150, 180, 549, 379);
static const char* const kShortTitle = "A";
static const char* const kLongTitle = "A window with a title that is long";


static BBitmap*
picture()
{
	BBitmap* bitmap = NULL;
	BRect area(kArea);
	if (BScreen().GetBitmap(&bitmap, false, &area) != B_OK)
		return NULL;
	return bitmap;
}


static int32
count_differences(const BBitmap* a, const BBitmap* b)
{
	int32 count = 0;
	const int32 length = a->BitsLength() / 4;
	for (int32 i = 0; i < length; i++) {
		if ((((uint32*)a->Bits())[i] & 0xffffff)
				!= (((uint32*)b->Bits())[i] & 0xffffff)) {
			count++;
		}
	}
	return count;
}


//!	Waits until nothing has changed on the screen for a while.
static BBitmap*
settled_picture()
{
	ObjectDeleter<BBitmap> last(picture());
	const bigtime_t deadline = system_time() + 5000000;
	int32 same = 0;
	while (last.IsSet() && same < 5 && system_time() < deadline) {
		snooze(60000);
		ObjectDeleter<BBitmap> next(picture());
		if (!next.IsSet())
			return NULL;
		same = count_differences(last.Get(), next.Get()) == 0 ? same + 1 : 0;
		last.SetTo(next.Detach());
	}
	return last.Detach();
}


/*!	The screen with a new window that has the first title, and then with the
	second one.
*/
static bool
show_window(const char* title, const char* newTitle,
	ObjectDeleter<BBitmap>& _before, ObjectDeleter<BBitmap>& _after)
{
	BWindow* window = new BWindow(kFrame, title, B_TITLED_WINDOW, 0);
	window->Show();
	window->Activate();
	window->Sync();
	snooze(500000);
	_before.SetTo(settled_picture());

	if (window->Lock()) {
		window->SetTitle(newTitle);
		window->Sync();
		window->Unlock();
	}
	_after.SetTo(settled_picture());

	if (window->Lock())
		window->Quit();
	snooze(200000);
	return _before.IsSet() && _after.IsSet();
}


int
main()
{
	BApplication app("application/x-vnd.airos-tab-shadow-test");

	BWindow* background = new BWindow(kArea.InsetByCopy(-40, -40), "background",
		B_NO_BORDER_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL, B_AVOID_FOCUS);
	BView* view = new BView(background->Bounds(), "view", B_FOLLOW_ALL,
		B_WILL_DRAW);
	view->SetViewColor(200, 210, 220);
	background->AddChild(view);
	background->Show();
	background->Sync();

	ObjectDeleter<BBitmap> shortTitle, longer, longTitle, shorter;
	bool passed = false;
	if (!show_window(kShortTitle, kLongTitle, shortTitle, longer)
		|| !show_window(kLongTitle, kShortTitle, longTitle, shorter)) {
		printf("FAIL: could not read the screen\n");
	} else if (shortTitle->ColorSpace() != B_RGB32
		&& shortTitle->ColorSpace() != B_RGBA32) {
		printf("FAIL: the screen has to have 32 bits per pixel\n");
	} else if (count_differences(shortTitle.Get(), longTitle.Get()) == 0) {
		printf("FAIL: the longer title doesn't show\n");
	} else {
		const int32 wrongLonger
			= count_differences(longer.Get(), longTitle.Get());
		const int32 wrongShorter
			= count_differences(shorter.Get(), shortTitle.Get());
		passed = wrongLonger == 0 && wrongShorter == 0;
		printf("%s: %d pixels are wrong after the title got longer, "
			"%d after it got shorter\n", passed ? "PASS" : "FAIL",
			(int)wrongLonger, (int)wrongShorter);
	}

	if (background->Lock())
		background->Quit();
	return passed ? 0 : 1;
}
