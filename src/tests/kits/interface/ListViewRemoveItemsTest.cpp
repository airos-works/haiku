/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	RemoveItems() of BListView and BOutlineListView takes all items out at once.
	This checks at random that the list then is the same as after removing the
	items one after the other. Then it measures.

	Exit status 0 when all lists were the same, 1 otherwise.
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <vector>

#define private public
	// for BListItem::HasSubitems() and IsItemVisible()
#include <ListItem.h>
#undef private

#include <Application.h>
#include <OutlineListView.h>
#include <OS.h>
#include <String.h>
#include <StringItem.h>


static const int32 kMaxItems = 64;
static bool sDeleted[2][kMaxItems];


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
	TestItem(int32 _list, int32 _id, uint32 level)
		:
		BStringItem("item", level),
		list(_list),
		id(_id)
	{
		sDeleted[list][id] = false;
		SetHeight(10 + id % 7);
	}

	virtual ~TestItem()
	{
		sDeleted[list][id] = true;
	}

	int32	list;
	int32	id;
};


struct TestList : public BOutlineListView {
	TestList()
		:
		BOutlineListView(BRect(0, 0, 100, 100), "list",
			B_MULTIPLE_SELECTION_LIST)
	{
	}
};


struct PlainList : public BListView {
	PlainList()
		:
		BListView(BRect(0, 0, 100, 100), "list", B_MULTIPLE_SELECTION_LIST)
	{
	}
};


/*!	\a computeHasSubitems gives what HasSubitems() should say. Removing the items
	one after the other can leave it wrong: when for a moment there is no
	subitem, but the next ones to go are followed by one, and when the parent of
	invisible items goes.
*/
static BString
describe(TestList* list, bool computeHasSubitems)
{
	BString text;
	const int32 count = list->FullListCountItems();
	for (int32 i = 0; i < count; i++) {
		TestItem* item = (TestItem*)list->FullListItemAt(i);
		TestItem* super = (TestItem*)list->Superitem(item);
		TestItem* next = (TestItem*)list->FullListItemAt(i + 1);
		bool hasSubitems = computeHasSubitems
			? next != NULL && next->OutlineLevel() > item->OutlineLevel()
			: item->HasSubitems();
		text << item->id << "/" << item->OutlineLevel() << "/"
			<< (super != NULL ? super->id : -1) << "/"
			<< item->IsItemVisible() << item->IsExpanded() << item->IsSelected()
			<< hasSubitems << " ";
	}
	text << "| ";
	for (int32 i = 0; i < list->CountItems(); i++) {
		TestItem* item = (TestItem*)list->ItemAt(i);
		text << item->id << "@" << list->ItemFrame(i).top << " ";
	}
	text << "| ";
	for (int32 i = 0, index; (index = list->CurrentSelection(i)) >= 0; i++)
		text << index << " ";
	return text;
}


static BString
describe(PlainList* list, bool)
{
	BString text;
	for (int32 i = 0; i < list->CountItems(); i++) {
		TestItem* item = (TestItem*)list->ItemAt(i);
		text << item->id << "@" << list->ItemFrame(i).top
			<< (item->IsSelected() ? "s " : " ");
	}
	text << "| ";
	for (int32 i = 0, index; (index = list->CurrentSelection(i)) >= 0; i++)
		text << index << " ";
	return text;
}


template<typename List>
static bool
compare(const char* what, List* lists[2], int32 count, int32 first,
	int32 length)
{
	BString result = describe(lists[0], false);
	BString wanted = describe(lists[1], true);
	if (result == wanted && memcmp(sDeleted[0], sDeleted[1], count) == 0)
		return true;

	printf("FAIL: %s, %" B_PRId32 " of %" B_PRId32 " items from %" B_PRId32
		":\n  %s\ninstead of\n  %s\n", what, length, count, first,
		result.String(), wanted.String());
	return false;
}


static bool
check_plain()
{
	const int32 count = 1 + rand() % 30;
	PlainList* lists[2] = { new PlainList, new PlainList };
	std::vector<BListItem*> items[2];
	for (int32 k = 0; k < 2; k++) {
		for (int32 i = 0; i < count; i++) {
			items[k].push_back(new TestItem(k, i, 0));
			lists[k]->AddItem(items[k][i]);
		}
	}
	for (int32 i = rand() % 5; i > 0; i--) {
		int32 index = rand() % count;
		int32 end = std::min(index + rand() % 4, count - 1);
		lists[0]->Select(index, end, true);
		lists[1]->Select(index, end, true);
	}

	const int32 first = rand() % count;
	const int32 length = 1 + rand() % (count - first);
	lists[0]->RemoveItems(first, length);
	for (int32 i = 0; i < length; i++)
		lists[1]->RemoveItem(first);
	bool same = compare("BListView", lists, count, first, length);

	// what comes later must work as well
	for (int32 k = 0; k < 2; k++) {
		items[k].push_back(new TestItem(k, count, 0));
		lists[k]->AddItem(items[k][count], first);
		lists[k]->Select(0, lists[k]->CountItems() / 2, true);
	}
	same &= compare("BListView, then an item added", lists, count, first,
		length);

	for (int32 k = 0; k < 2; k++) {
		lists[k]->MakeEmpty();
		delete lists[k];
		for (int32 i = 0; i <= count; i++)
			delete items[k][i];
	}
	return same;
}


static bool
check_outline()
{
	const int32 count = 1 + rand() % 40;
	TestList* lists[2] = { new TestList, new TestList };
	std::vector<BListItem*> items[2];
	int32 level = 0;
	for (int32 i = 0; i < count; i++) {
		if (i > 0)
			level = rand() % 5 == 0 ? 0 : rand() % (level + 2);
		for (int32 k = 0; k < 2; k++) {
			items[k].push_back(new TestItem(k, i, level));
			lists[k]->AddItem(items[k][i]);
		}
	}
	for (int32 i = rand() % 6; i > 0; i--) {
		int32 index = rand() % count;
		lists[0]->Collapse(items[0][index]);
		lists[1]->Collapse(items[1][index]);
	}
	for (int32 i = rand() % 5; i > 0; i--) {
		int32 index = rand() % lists[0]->CountItems();
		lists[0]->Select(index, true);
		lists[1]->Select(index, true);
	}

	const int32 first = rand() % count;
	const int32 length = 1 + rand() % (count - first);
	lists[0]->RemoveItems(first, length);
	for (int32 i = 0; i < length; i++)
		lists[1]->RemoveItem(first);
	bool same = compare("BOutlineListView", lists, count, first, length);

	for (int32 k = 0; k < 2; k++) {
		lists[k]->MakeEmpty();
		delete lists[k];
		for (int32 i = 0; i < count; i++) {
			if (!sDeleted[k][i])
				delete items[k][i];
		}
	}
	return same;
}


static void
measure(int32 count)
{
	TestList list;
	std::vector<BListItem*> items;
	for (int32 i = 0; i < count; i++)
		items.push_back(new BStringItem("item", 0));
	for (int32 i = 0; i < count; i++)
		list.AddItem(items[i]);

	bigtime_t start = system_time();
	list.RemoveItems(1, count - 2);
	printf("RemoveItems() of %" B_PRId32 " items: %.2f ms\n", count,
		(system_time() - start) / 1000.0);

	list.MakeEmpty();
	for (int32 i = 0; i < count; i++)
		delete items[i];
}


int
main()
{
	disable_debugger(1);
	resume_thread(spawn_thread(&watchdog, "watchdog", B_NORMAL_PRIORITY,
		NULL));
	BApplication app("application/x-vnd.Haiku-RemoveItemsTest");

	srand(1);
	int32 failures = 0;
	const int32 rounds = 20000;
	for (int32 i = 0; i < rounds && failures < 5; i++) {
		if (!check_plain())
			failures++;
		if (!check_outline())
			failures++;
	}
	printf("%" B_PRId32 " lists of each kind, %" B_PRId32 " failures\n",
		rounds, failures);

	measure(1000);
	measure(10000);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
