/*
 * Copyright 2027, air/OS.
 * Distributed under the terms of the MIT License.
 */

// Run on an unobscured desktop. Move the pointer within a view and change
// which view is under it without changing the window. Each new position
// must reach the current view, even inside the previous hit-test rectangle.

#include <stdio.h>

#include <Application.h>
#include <Cursor.h>
#include <View.h>
#include <Window.h>
#include <WindowScreen.h>


class Target : public BView {
public:
	Target(BRect frame, const char* name)
		:
		BView(frame, name, B_FOLLOW_NONE, 0),
		fPosition(-1, -1)
	{
	}

	virtual void MouseMoved(BPoint where, uint32 transit, const BMessage*)
	{
		if (transit == B_ENTERED_VIEW || transit == B_INSIDE_VIEW)
			fPosition = ConvertToScreen(where);
	}

	bool Check(BPoint point)
	{
		set_mouse_position((int32)point.x, (int32)point.y);
		bigtime_t until = system_time() + 2000000;
		do {
			snooze(1000);
			Window()->Lock();
			bool arrived = fPosition == point;
			Window()->Unlock();
			if (arrived) {
				BPoint position;
				uint32 buttons;
				if (get_mouse(&position, &buttons) == B_OK && position == point
					&& buttons == 0) {
					return true;
				}
				break;
			}
		} while (system_time() < until);
		printf("FAIL: %s at %.0f, %.0f\n", Name(), point.x, point.y);
		return false;
	}

private:
	BPoint fPosition;
};


int
main()
{
	BApplication app("application/x-vnd.Haiku-HoverTargetTest");
	BPoint saved;
	uint32 buttons;
	if (get_mouse(&saved, &buttons) != B_OK || buttons != 0)
		return 1;

	BWindow* window = new BWindow(BRect(100, 120, 399, 319), "Hover targets",
		B_TITLED_WINDOW, B_NOT_RESIZABLE | B_NOT_ZOOMABLE);
	Target* parent = new Target(window->Bounds(), "parent");
	Target* child = new Target(BRect(20, 20, 120, 120), "child");
	window->AddChild(parent);
	parent->AddChild(child);
	BCursor cross(B_CURSOR_ID_CROSS_HAIR);
	child->SetViewCursor(&cross);
	window->Show();
	window->Lock();
	window->Sync();
	BPoint point = parent->ConvertToScreen(BPoint(40, 50));
	window->Unlock();

	bool ok = true;
	for (int i = 0; i < 12 && ok; i++) {
		point.x++;
		ok = child->Check(point);
	}

	window->Lock();
	child->Hide();
	window->Sync();
	window->Unlock();
	ok = ok && parent->Check(point + BPoint(1, 0))
		&& parent->Check(point + BPoint(2, 0));

	window->Lock();
	child->Show();
	window->Sync();
	window->Unlock();
	ok = ok && child->Check(point + BPoint(3, 0));

	window->Lock();
	child->MoveTo(150, 20);
	window->Sync();
	window->Unlock();
	ok = ok && parent->Check(point + BPoint(4, 0))
		&& child->Check(point + BPoint(150, 0));

	window->Lock();
	window->Quit();
	set_mouse_position((int32)saved.x, (int32)saved.y);
	if (ok)
		printf("PASS\n");
	return ok ? 0 : 1;
}
