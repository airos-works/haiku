/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Makes random changes to a BOutlineListView, also with items that skip an
	outline level, and with items that are not visible (airos-works/haiku#601).
	After each change, every item has to be in the full list once, and the
	visible ones have to be in the BListView's list in the same order.

	Exit status 0 when that was the case, 1 otherwise.
*/


#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <set>
#include <vector>

#define private public
	// for BListItem::IsItemVisible()
#include <ListItem.h>
#undef private

#include <Application.h>
#include <OutlineListView.h>
#include <OS.h>
#include <StringItem.h>


static std::set<BListItem*> sItems;
	// all that exist


static status_t
watchdog(void*)
{
	snooze(120000000);
	printf("FAIL: still running after two minutes\n");
	fflush(stdout);
	_exit(1);
	return B_OK;
}


struct TestItem : public BStringItem {
	TestItem(uint32 level)
		:
		BStringItem("item", level),
		value(rand())
	{
		sItems.insert(this);
	}

	virtual ~TestItem()
	{
		if (sItems.erase(this) != 1) {
			printf("FAIL: item deleted twice\n");
			fflush(stdout);
			_exit(1);
		}
	}

	int32	value;
};


static int
compare_items(const BListItem* a, const BListItem* b)
{
	const int32 first = ((const TestItem*)a)->value;
	const int32 second = ((const TestItem*)b)->value;
	return first < second ? -1 : (first > second ? 1 : 0);
}


static const char*
check(BOutlineListView* list)
{
	if (list->FullListCountItems() != (int32)sItems.size())
		return "the full list has too many or too few items";

	std::set<BListItem*> seen;
	int32 visible = 0;
	for (int32 i = 0; i < list->FullListCountItems(); i++) {
		BListItem* item = list->FullListItemAt(i);
		if (sItems.find(item) == sItems.end())
			return "the full list has a deleted item";
		if (!seen.insert(item).second)
			return "the full list has an item twice";
		if (item->IsItemVisible() && list->ItemAt(visible++) != item)
			return "a visible item is missing, or at the wrong place";
	}
	if (list->CountItems() != visible)
		return "the list has too many items";
	return NULL;
}


static bool
test_random_changes(bool skipLevels)
{
	static const char* const kNames[] = { "AddItem()", "AddUnder()",
		"RemoveItem()", "RemoveItems()", "Expand()", "Collapse()",
		"SortItemsUnder()", "FullListSortItems()", "adding an item again" };

	BOutlineListView* list = new BOutlineListView(BRect(0, 0, 100, 100),
		"list", B_MULTIPLE_SELECTION_LIST);

	const char* error = NULL;
	int32 what = 0;
	for (int32 step = 0; step < 60 && error == NULL; step++) {
		const int32 count = list->FullListCountItems();
		BListItem* item = count > 0
			? list->FullListItemAt(rand() % count) : NULL;
		what = item == NULL ? 0 : rand() % 10;
		switch (what) {
			case 0:
			case 9:
			{
				what = 0;
				const int32 index = rand() % (count + 1);
				uint32 maxLevel = skipLevels ? 3 : 0;
				if (index > 0 && !skipLevels) {
					maxLevel = list->FullListItemAt(index - 1)->OutlineLevel()
						+ 1;
				}
				list->AddItem(new TestItem(rand() % (maxLevel + 1)), index);
				break;
			}
			case 1:
				list->AddUnder(new TestItem(0), item);
				break;
			case 2:
				if (rand() % 3 == 0) {
					list->RemoveItem(item);
					delete item;
				}
				break;
			case 3:
				if (rand() % 6 == 0) {
					// a range without subitems, those are deleted
					std::vector<BListItem*> items;
					int32 index = list->FullListIndexOf(item);
					const uint32 level = item->OutlineLevel();
					for (int32 i = index; i < count && items.size() < 3; i++) {
						item = list->FullListItemAt(i);
						if (item->OutlineLevel() != level)
							break;
						items.push_back(item);
					}
					list->RemoveItems(index, items.size());
					for (size_t i = 0; i < items.size(); i++)
						delete items[i];
				}
				break;
			case 4:
				list->Expand(item);
				break;
			case 5:
				list->Collapse(item);
				break;
			case 6:
				list->SortItemsUnder(item, rand() % 2 == 0, compare_items);
				break;
			case 7:
				list->FullListSortItems(compare_items);
				break;
			case 8:
				list->RemoveItem(item);
				list->AddItem(item);
				break;
		}

		error = check(list);
	}

	if (error != NULL)
		printf("FAIL: after %s: %s\n", kNames[what], error);

	list->MakeEmpty();
	delete list;
	while (!sItems.empty())
		delete *sItems.begin();
	return error == NULL;
}


int
main()
{
	disable_debugger(1);
	resume_thread(spawn_thread(&watchdog, "watchdog", B_NORMAL_PRIORITY,
		NULL));
	BApplication app("application/x-vnd.Haiku-OutlineListViewChangesTest");

	srand(1);
	const int32 kRounds = 10000;
	bool passed = true;
	for (int32 skipLevels = 0; skipLevels < 2; skipLevels++) {
		int32 failures = 0;
		for (int32 i = 0; i < kRounds && failures < 5; i++) {
			if (!test_random_changes(skipLevels != 0))
				failures++;
		}
		printf("%" B_PRId32 " lists %s, %" B_PRId32 " failures\n", kRounds,
			skipLevels != 0 ? "with skipped levels" : "with all levels",
			failures);
		if (failures > 0)
			passed = false;
	}

	printf("%s\n", passed ? "PASS" : "FAIL");
	return passed ? 0 : 1;
}
