/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Which items does BListView::Draw() draw, and where? The list is changed at
	random, items also get another height without the view being told, and the
	result is compared with adding up the heights from the top. Then the time of
	a redraw at the end of a long list is measured. The window is never shown.
*/


#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include <Application.h>
#include <ListItem.h>
#include <OS.h>
#include <OutlineListView.h>
#include <Window.h>


struct Drawn {
	const BListItem*	item;
	BRect				frame;
};
static std::vector<Drawn> sDrawn;


class TestItem : public BListItem {
public:
	TestItem(float height)
	{
		SetHeight(height);
	}

	virtual void DrawItem(BView* owner, BRect frame, bool complete)
	{
		Drawn drawn = { this, frame };
		sDrawn.push_back(drawn);
	}

	virtual void Update(BView* owner, const BFont* font)
	{
	}
};


static float
random_height()
{
	static const float kHeights[] = { 16, 16, 16, 20.5, 31, 0, 0.25 };
	return kHeights[rand() % 7];
}


static int
compare_addresses(const void* a, const void* b)
{
	const BListItem* first = *(const BListItem* const*)a;
	const BListItem* second = *(const BListItem* const*)b;
	return first < second ? -1 : first > second;
}


static bool
check(BListView* view, BRect updateRect)
{
	std::vector<Drawn> wanted;
	BRect frame(0, 0, view->Bounds().right, -1);
	for (int32 i = 0; i < view->CountItems(); i++) {
		BListItem* item = view->ItemAt(i);
		frame.bottom = frame.top + ceilf(item->Height()) - 1;
		if (frame.Intersects(updateRect)) {
			Drawn drawn = { item, frame };
			wanted.push_back(drawn);
		}
		frame.top = frame.bottom + 1;
	}

	sDrawn.clear();
	view->Draw(updateRect);

	if (sDrawn.size() != wanted.size())
		return false;
	for (size_t i = 0; i < wanted.size(); i++) {
		// an outline has the items of lower levels further to the right
		if (sDrawn[i].item != wanted[i].item
			|| sDrawn[i].frame.top != wanted[i].frame.top
			|| sDrawn[i].frame.bottom != wanted[i].frame.bottom)
			return false;
	}
	return true;
}


static const char*
change(BListView* view)
{
	const int32 count = view->CountItems();
	const int32 index = count > 0 ? rand() % count : 0;
	switch (rand() % 11) {
		case 0:
			view->AddItem(new TestItem(random_height()), index);
			return "add";
		case 1:
		{
			// not without a limit, as check() looks at all items
			if (count > 500)
				return "nothing";
			BList items;
			for (int32 i = rand() % 40; i >= 0; i--)
				items.AddItem(new TestItem(random_height()));
			view->AddList(&items, index);
			return "add list";
		}
		case 2:
			delete view->RemoveItem(index);
			return "remove";
		case 3:
			if (count > 60)
				view->RemoveItems(index, rand() % 20);
			return "remove some";
		case 4:
			view->SwapItems(index, count > 0 ? rand() % count : 0);
			return "swap";
		case 5:
			view->MoveItem(index, count > 0 ? rand() % count : 0);
			return "move";
		case 6:
		{
			BListItem* old = view->ItemAt(index);
			if (old != NULL
				&& view->ReplaceItem(index, new TestItem(random_height())))
				delete old;
			return "replace";
		}
		case 7:
			view->SortItems(compare_addresses);
			return "sort";
		case 8:
			// without telling the view
			if (count > 0)
				view->ItemAt(index)->SetHeight(random_height());
			return "another height";
		case 9:
			for (int32 i = 0; i < count; i++)
				view->ItemAt(i)->SetHeight(18);
			return "same height for all";
		default:
			return "nothing";
	}
}


static int32
test(BListView* view, const char* name)
{
	int32 failures = 0;
	const int32 kSteps = 20000;
	for (int32 step = 0; step < kSteps && failures < 10; step++) {
		const char* what = change(view);
		float height = 0;
		for (int32 i = 0; i < view->CountItems(); i++)
			height += ceilf(view->ItemAt(i)->Height());

		for (int32 i = 0; i < 3; i++) {
			const float top = rand() % ((int32)height + 60) - 30
				+ rand() % 4 * 0.25f;
			BRect rect(0, top, 50, top + rand() % 200);
			if (!check(view, rect)) {
				failures++;
				printf("FAILED: %s, step %d (%s): wrong items in %g to %g of "
					"%g\n", name, (int)step, what, rect.top, rect.bottom,
					height);
			}
		}
	}
	printf("%s: %d steps, %d failures\n", name, (int)kSteps, (int)failures);
	return failures;
}


/*!	The view only keeps the places of its items while it is in a window. */
class TestWindow : public BWindow {
public:
	TestWindow(BView* view)
		:
		BWindow(BRect(50, 50, 250, 450), "list view test", B_TITLED_WINDOW, 0),
		fView(view)
	{
		Lock();
		AddChild(view);
	}

	void Close()
	{
		fView->RemoveSelf();
		Quit();
	}

private:
	BView*	fView;
};


static void
measure(int32 count)
{
	BListView view(BRect(0, 0, 200, 400), "list");
	TestWindow* window = new TestWindow(&view);
	BList items;
	for (int32 i = 0; i < count; i++)
		items.AddItem(new TestItem(18));
	view.AddList(&items);

	const BRect rect(0, (count - 25) * 18, 200, count * 18 - 1);
	bigtime_t best = B_INFINITE_TIMEOUT;
	for (int32 round = 0; round < 10; round++) {
		const bigtime_t start = system_time();
		for (int32 i = 0; i < 100; i++) {
			sDrawn.clear();
			view.Draw(rect);
		}
		best = min_c(best, system_time() - start);
	}
	printf("%6d items: %.2f us for drawing the last %d (best of 10)\n",
		(int)count, best / 100.0, (int)sDrawn.size());
	window->Close();
}


int
main()
{
	disable_debugger(1);
	BApplication app("application/x-vnd.Haiku-ListViewDrawTest");
	srand(1);

	int32 failures = 0;
	{
		BListView view(BRect(0, 0, 200, 400), "list");
		failures += test(&view, "BListView without a window");
	}
	{
		BListView view(BRect(0, 0, 200, 400), "list");
		TestWindow* window = new TestWindow(&view);
		failures += test(&view, "BListView");
		window->Close();
	}

	// branches open and close
	{
		BOutlineListView view(BRect(0, 0, 200, 400), "outline");
		TestWindow* window = new TestWindow(&view);
		for (int32 i = 0; i < 300; i++) {
			TestItem* item = new TestItem(random_height());
			item->SetOutlineLevel(i == 0 ? 0 : rand() % 3);
			if (item->OutlineLevel() > 0 && view.FullListItemAt(i - 1)
					->OutlineLevel() + 1 < item->OutlineLevel())
				item->SetOutlineLevel(0);
			view.AddItem(item);
		}
		int32 wrong = 0;
		for (int32 step = 0; step < 5000; step++) {
			BListItem* item = view.FullListItemAt(rand() % 300);
			if (item->IsExpanded())
				view.Collapse(item);
			else
				view.Expand(item);
			const float top = rand() % 3000;
			if (!check(&view, BRect(0, top, 50, top + rand() % 200)))
				wrong++;
		}
		printf("BOutlineListView: 5000 steps, %d failures\n", (int)wrong);
		failures += wrong;
		window->Close();
	}

	measure(100);
	measure(10000);
	measure(100000);

	printf(failures == 0 ? "OK\n" : "FAILED\n");
	return failures == 0 ? 0 : 1;
}
