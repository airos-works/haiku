/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Checks where BColumnListView believes its rows are. A window is filled,
	changed at random (rows are added, removed, moved, opened, closed, sorted,
	selected, and the keyboard is used), and after every step the positions, the
	hit test, the scroll bar and the rows that are drawn are compared with
	those one gets by walking the tree of rows from the top.

	column_list_view_rows_test				checks, then measures
	column_list_view_rows_test compare [seed]
		only prints checksums of what happened, without the operations that
		used to crash or to go wrong, to compare two versions of the class

	Needs an app_server. Exit status 0 when all was right, 1 otherwise.
*/


#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <map>
#include <vector>

#include <Application.h>
#include <ColumnListView.h>
#include <ColumnTypes.h>
#include <OS.h>
#include <ScrollBar.h>
#include <Window.h>


static int32 sChecks;
static int32 sFailures;
static uint32 sChecksum = 2166136261U;
static bool sCompareOnly;


static status_t
watchdog(void*)
{
	snooze(240000000);
	printf("FAIL: still running after four minutes\n");
	fflush(stdout);
	_exit(1);
	return B_OK;
}


static void
check(bool condition, const char* format, ...)
{
	sChecks++;
	if (condition)
		return;
	if (++sFailures <= 20) {
		va_list args;
		va_start(args, format);
		printf("FAIL: ");
		vprintf(format, args);
		printf("\n");
		va_end(args);
	}
}


static void
add_to_checksum(int32 value)
{
	for (int32 i = 0; i < 4; i++)
		sChecksum = (sChecksum ^ ((value >> (i * 8)) & 0xff)) * 16777619U;
}


struct TestField : public BField {
	TestField(int32 _key, int32 _id)
		:
		key(_key),
		id(_id)
	{
	}

	int32	key;
	int32	id;
};


struct TestRow : public BRow {
	TestRow(int32 key, int32 _id, float height)
		:
		BRow(height),
		id(_id)
	{
		SetField(new TestField(key, _id), 0);
	}

	int32	id;
};


struct TestColumn : public BTitledColumn {
	TestColumn()
		:
		BTitledColumn("Column", 200, 50, 400)
	{
	}

	virtual void DrawField(BField* field, BRect rect, BView* target)
	{
		drawn[((TestField*)field)->id] = rect;
	}

	virtual int CompareFields(BField* a, BField* b)
	{
		return ((TestField*)a)->key - ((TestField*)b)->key;
	}

	virtual bool AcceptsField(const BField* field) const
	{
		return dynamic_cast<const TestField*>(field) != NULL;
	}

	std::map<int32, BRect> drawn;
};


struct TestView : public BColumnListView {
	TestView(BRect frame)
		:
		BColumnListView(frame, "list", B_FOLLOW_NONE, B_WILL_DRAW)
	{
	}

	void Press(char key)
	{
		KeyDown(&key, 1);
	}
};


struct VisibleRow {
	BRow*	row;
	BRow*	parent;
	int32	level;
	float	top;
};
typedef std::vector<VisibleRow> VisibleRows;


class Test {
public:
	Test(unsigned int seed)
		:
		fSeed(seed),
		fNextID(0),
		fSorted(false)
	{
		fWindow = new BWindow(BRect(50, 50, 450, 450), "rows test",
			B_TITLED_WINDOW, 0);
		fView = new TestView(BRect(0, 0, 400, 400));
		fColumn = new TestColumn;
		fView->AddColumn(fColumn, 0);
		fView->SetSelectionMode(B_MULTIPLE_SELECTION_LIST);
		fWindow->AddChild(fView);
		fWindow->Show();
		fWindow->Lock();
	}

	~Test()
	{
		fWindow->Quit();
	}

	void Run(int32 steps, int32 size)
	{
		const char* last = "";
		for (int32 i = 0; i < steps; i++) {
			const int32 failures = sFailures;
			last = _Step(size);
			_Check(i % 8 == 0);
			if (getenv("VERBOSE") != NULL) {
				printf("%" B_PRId32 " %s: %08" B_PRIx32 "\n", i, last,
					sChecksum);
				fflush(stdout);
			}
			if (failures != sFailures) {
				printf("  in step %" B_PRId32 ": %s\n", i, last);
				if (sFailures > 20)
					return;
			}
		}
	}

private:
	int32 _Random(int32 limit)
	{
		return rand_r(&fSeed) % limit;
	}

	TestRow* _NewRow()
	{
		static const float kHeights[] = { 16, 16, 16, 20, 31 };
		return new TestRow(_Random(500), fNextID++, kHeights[_Random(5)]);
	}

	void _Walk(VisibleRows& rows, BRow* parent, int32 level, float& top)
	{
		const int32 count = fView->CountRows(parent);
		for (int32 i = 0; i < count; i++) {
			BRow* row = fView->RowAt(i, parent);
			VisibleRow visible = { row, parent, level, top };
			rows.push_back(visible);
			top += row->Height() + 1;
			if (row->IsExpanded())
				_Walk(rows, row, level + 1, top);
		}
	}

	void _CollectAll(std::vector<BRow*>& rows, BRow* parent)
	{
		const int32 count = fView->CountRows(parent);
		for (int32 i = 0; i < count; i++) {
			BRow* row = fView->RowAt(i, parent);
			rows.push_back(row);
			_CollectAll(rows, row);
		}
	}

	// any row, also one in a closed branch; NULL for the top level
	BRow* _AnyRow(bool orNone)
	{
		std::vector<BRow*> rows;
		_CollectAll(rows, NULL);
		if (rows.empty() || (orNone && _Random(4) == 0))
			return NULL;
		return rows[_Random(rows.size())];
	}

	void _RemoveSubTree(BRow* row)
	{
		while (BRow* child = fView->RowAt((int32)0, row)) {
			_RemoveSubTree(child);
			fView->RemoveRow(child);
			delete child;
		}
	}

	bool _IsSorted(BRow* parent)
	{
		const int32 count = fView->CountRows(parent);
		for (int32 i = 0; i < count; i++) {
			BRow* row = fView->RowAt(i, parent);
			if (i > 0) {
				int order = fColumn->CompareFields(
					fView->RowAt(i - 1, parent)->GetField(0), row->GetField(0));
				if (fAscending ? order > 0 : order < 0)
					return false;
			}
			if (!_IsSorted(row))
				return false;
		}
		return true;
	}

	static bool _IsSortThreadRunning()
	{
		int32 cookie = 0;
		thread_info info;
		while (get_next_thread_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
			if (strcmp(info.name, "sort_thread") == 0)
				return true;
		}
		return false;
	}

	void _WaitUntilSorted()
	{
		// a thread does it
		for (int32 i = 0; i < 500 && !_IsSorted(NULL); i++) {
			fWindow->Unlock();
			snooze(10000);
			fWindow->Lock();
		}
		check(_IsSorted(NULL), "the list does not get sorted");

		// The previous version of the class crashes when rows are removed while
		// the thread is still at it.
		while (sCompareOnly && _IsSortThreadRunning()) {
			fWindow->Unlock();
			snooze(1000);
			fWindow->Lock();
		}
	}

	const char* _Step(int32 size)
	{
		std::vector<BRow*> all;
		_CollectAll(all, NULL);
		const int32 count = all.size();

		int32 what = _Random(100);
		if (count < size / 2 && what > 40 && what < 60)
			what = 25;
		if (count > size && what < 40)
			what = 45;

		if (what < 20) {
			BRow* parent = _AnyRow(true);
			int32 index = _Random(2) == 0
				? -1 : _Random(fView->CountRows(parent) + 1);
			fView->AddRow(_NewRow(), index, parent);
			return "add a row";
		}
		if (what < 40) {
			BRow* parent = _AnyRow(true);
			if (sCompareOnly && parent != NULL && fView->CountRows(parent) == 0)
				parent = NULL;
			BList rows;
			const int32 add = _Random(10) == 0
				? 65 + _Random(200) : 1 + _Random(30);
			for (int32 i = 0; i < add; i++)
				rows.AddItem(_NewRow());
			int32 index = _Random(2) == 0
				? -1 : _Random(fView->CountRows(parent) + 1);
			fView->AddRows(&rows, index, parent);
			if (index >= 0 && !fSorted && !sCompareOnly) {
				for (int32 i = 0; i < add; i++) {
					check(fView->RowAt(index + i, parent) == rows.ItemAt(i),
						"row %" B_PRId32 " of those added at %" B_PRId32
						" is not at its place", i, index);
				}
			}
			return "add rows";
		}
		if (count == 0)
			return "nothing";
		if (what < 50) {
			BRow* row = all[_Random(count)];
			if (_Random(2) == 0) {
				// the children go with it, without being removed themselves
				std::vector<BRow*> below;
				_CollectAll(below, row);
				fView->Deselect(row);
				for (size_t i = 0; i < below.size(); i++)
					fView->Deselect(below[i]);
				fView->RemoveRow(row);
				delete row;
				for (size_t i = 0; i < below.size(); i++)
					delete below[i];
				return "remove a row with its children";
			}
			_RemoveSubTree(row);
			fView->RemoveRow(row);
			delete row;
			return "remove a row after its children";
		}
		if (what < 56) {
			BRow* parent = _AnyRow(true);
			BList rows;
			const int32 children = fView->CountRows(parent);
			for (int32 i = 0; i < children; i++) {
				BRow* row = fView->RowAt(i, parent);
				if (_Random(3) == 0 && fView->CountRows(row) == 0)
					rows.AddItem(row);
			}
			if (rows.IsEmpty())
				return "nothing";
			for (int32 i = 0; i < rows.CountItems(); i++)
				fView->Deselect((BRow*)rows.ItemAt(i));
			fView->RemoveRows(&rows);
			for (int32 i = 0; i < rows.CountItems(); i++)
				delete (BRow*)rows.ItemAt(i);
			return "remove rows";
		}
		if (what < 74) {
			for (int32 i = 0; i < 20; i++) {
				BRow* row = all[_Random(count)];
				if (fView->CountRows(row) == 0)
					continue;
				fView->ExpandOrCollapse(row, !row->IsExpanded());
				break;
			}
			return "open or close";
		}
		if (what < 78) {
			fAscending = _Random(2) == 0;
			fSorted = true;
			fView->SetSortColumn(fColumn, false, fAscending);
			_WaitUntilSorted();
			if (_Random(2) == 0) {
				fView->ClearSortColumns();
				fSorted = false;
			}
			return "sort";
		}
		if (what < 82) {
			BRow* parent = _AnyRow(true);
			BRow* other = sCompareOnly || _Random(2) == 0
				? parent : _AnyRow(true);
			// a row cannot become its own ancestor
			if (other != parent && (fView->CountRows(parent) == 0
				|| fView->CountRows(other) == 0)) {
				return "nothing";
			}
			if (fView->CountRows(parent) == 0 || fSorted)
				return "nothing";
			const int32 index1 = _Random(fView->CountRows(parent));
			const int32 index2 = _Random(fView->CountRows(other));
			if (other != parent && (_IsBelow(other, fView->RowAt(index1, parent))
				|| _IsBelow(parent, fView->RowAt(index2, other)))) {
				return "nothing";
			}
			fView->SwapRows(index1, index2, parent, other);
			return "swap rows";
		}
		if (what < 85) {
			fView->DeselectAll();
			return "deselect all";
		}
		if (what < 90) {
			BRow* row = all[_Random(count)];
			if (row->IsSelected())
				fView->Deselect(row);
			else
				fView->AddToSelection(row);
			return "select";
		}
		if (what < 98) {
			static const char kKeys[] = { B_UP_ARROW, B_DOWN_ARROW,
				B_DOWN_ARROW, B_PAGE_UP, B_PAGE_DOWN, B_HOME, B_END,
				B_LEFT_ARROW, B_RIGHT_ARROW, B_SPACE };
			fView->Press(kKeys[_Random(sizeof(kKeys))]);
			return "press a key";
		}
		if (_Random(4) == 0 && !sCompareOnly) {
			fView->Clear();
			return "clear";
		}
		fView->ScrollTo(all[_Random(count)]);
		return "scroll";
	}

	bool _IsBelow(BRow* row, BRow* ancestor)
	{
		while (row != NULL) {
			if (row == ancestor)
				return true;
			BRow* parent = NULL;
			bool isVisible;
			if (!fView->FindParent(row, &parent, &isVisible))
				return false;
			row = parent;
		}
		return false;
	}

	void _Check(bool draw)
	{
		VisibleRows rows;
		float height = 0;
		_Walk(rows, NULL, 0, height);

		std::map<BRow*, bool> visible;
		for (size_t i = 0; i < rows.size(); i++) {
			BRow* row = rows[i].row;
			visible[row] = true;

			BRect rect(-1, -1, -1, -1);
			bool found = fView->GetRowRect(row, &rect);
			check(found && rect.top == rows[i].top
				&& rect.bottom == rows[i].top + row->Height(),
				"row %zu is at %g to %g instead of %g", i, rect.top,
				rect.bottom, rows[i].top);

			BRow* parent = NULL;
			bool parentVisible = false;
			fView->FindParent(row, &parent, &parentVisible);
			check(parent == rows[i].parent, "wrong parent of row %zu", i);

			add_to_checksum(((TestRow*)row)->id);
			add_to_checksum((int32)rect.top);
			add_to_checksum(rows[i].level);
			add_to_checksum(row->IsSelected());
		}

		for (int32 i = 0; i < 30; i++) {
			float y = _Random((int32)height + 60) - 30 + _Random(4) * 0.25f;
			BRow* wanted = NULL;
			for (size_t k = 0; k < rows.size(); k++) {
				if (rows[k].top <= y && y <= rows[k].top
						+ rows[k].row->Height()) {
					wanted = rows[k].row;
					break;
				}
			}
			BRow* row = fView->RowAt(BPoint(5, y));
			check(row == wanted, "wrong row at %g of %g", y, height);
			add_to_checksum(row != NULL ? ((TestRow*)row)->id : -1);
		}

		std::vector<BRow*> all;
		_CollectAll(all, NULL);
		int32 selected = 0;
		for (size_t i = 0; i < all.size(); i++) {
			if (all[i]->IsSelected())
				selected++;
			if (visible.find(all[i]) != visible.end())
				continue;
			BRect rect;
			check(!fView->GetRowRect(all[i], &rect),
				"a row in a closed branch has a position");
		}
		for (BRow* row = fView->CurrentSelection(); row != NULL;
				row = fView->CurrentSelection(row)) {
			selected--;
			add_to_checksum(((TestRow*)row)->id);
		}
		check(selected == 0, "the selection has %" B_PRId32 " rows too few",
			selected);
		BRow* focus = fView->FocusRow();
		add_to_checksum(focus != NULL ? ((TestRow*)focus)->id : -1);

		// the scroll bar
		BView* outline = fView->ScrollView();
		BScrollBar* scrollBar = outline->ScrollBar(B_VERTICAL);
		if (scrollBar != NULL && !sCompareOnly) {
			float min;
			float max;
			scrollBar->GetRange(&min, &max);
			float wanted = height - outline->Bounds().Height();
			if (wanted < 0)
				wanted = 0;
			// The range is not always made smaller, to not scroll the list.
			check(max == wanted
					|| (max > wanted && outline->Bounds().top > wanted),
				"scroll bar ends at %g instead of %g, the list is at %g",
				max, wanted, outline->Bounds().top);
		}

		if (!draw)
			return;

		// drawing: everything visible and nothing twice
		fColumn->drawn.clear();
		outline->Invalidate();
		for (int32 i = 0; i < 500 && fColumn->drawn.empty() && !rows.empty()
			&& outline->Bounds().top < height; i++) {
			// the window does it, as soon as the server tells it to
			fWindow->Unlock();
			snooze(1000);
			fWindow->Lock();
			fWindow->UpdateIfNeeded();
		}
		const BRect bounds = outline->Bounds();
		for (size_t i = 0; i < rows.size(); i++) {
			const bool wanted = rows[i].top <= bounds.bottom
				&& rows[i].top + rows[i].row->Height() >= bounds.top;
			std::map<int32, BRect>::iterator found
				= fColumn->drawn.find(((TestRow*)rows[i].row)->id);
			if (!wanted) {
				check(found == fColumn->drawn.end()
					|| rows[i].top - 40 <= bounds.bottom,
					"row %zu at %g is drawn, visible are %g to %g", i,
					rows[i].top, bounds.top, bounds.bottom);
				continue;
			}
			check(found != fColumn->drawn.end(), "row %zu at %g is not drawn",
				i, rows[i].top);
			if (found != fColumn->drawn.end()) {
				check(found->second.top == rows[i].top
						|| found->second.top == rows[i].top + 1,
					"row %zu is drawn at %g instead of %g", i,
					found->second.top, rows[i].top);
				add_to_checksum((int32)found->second.left);
			}
		}
	}

	unsigned int	fSeed;
	int32			fNextID;
	bool			fSorted;
	bool			fAscending;
	BWindow*		fWindow;
	TestView*		fView;
	TestColumn*		fColumn;
};


/*!	A row that moves in a closed branch outdates what the list knows about
	positions. Opening that branch next must not add its rows twice.
*/
static void
check_open_after_sorting()
{
	BWindow* window = new BWindow(BRect(50, 50, 450, 450), "rows test",
		B_TITLED_WINDOW, 0);
	TestView* view = new TestView(BRect(0, 0, 400, 400));
	TestColumn* column = new TestColumn;
	view->AddColumn(column, 0);
	view->SetSortColumn(column, false, true);
	window->AddChild(view);
	window->Show();
	window->Lock();

	TestRow* parent = new TestRow(1, 1, 16);
	TestRow* last = new TestRow(2, 2, 16);
	view->AddRow(parent);
	view->AddRow(last);
	TestRow* children[3];
	for (int32 i = 0; i < 3; i++) {
		children[i] = new TestRow(i, 10 + i, 16);
		view->AddRow(children[i], parent);
	}

	((TestField*)children[0]->GetField(0))->key = 5;
	view->UpdateRow(children[0]);
	view->ExpandOrCollapse(parent, true);

	BRect rect;
	bool found = view->GetRowRect(last, &rect);
	check(found && rect.top == 4 * 17,
		"the row below a branch that was sorted and opened is at %g", rect.top);
	found = view->GetRowRect(children[0], &rect);
	check(found && rect.top == 3 * 17,
		"a row that was moved before its branch was opened is at %g", rect.top);

	view->ExpandOrCollapse(parent, false);
	found = view->GetRowRect(last, &rect);
	check(found && rect.top == 17,
		"the row below a branch that was closed is at %g", rect.top);
	window->Quit();
}


static void
measure(int32 count, bool sorted)
{
	BWindow* window = new BWindow(BRect(50, 50, 450, 450), "rows",
		B_TITLED_WINDOW, 0);
	TestView* view = new TestView(BRect(0, 0, 400, 400));
	TestColumn* column = new TestColumn;
	view->AddColumn(column, 0);
	window->AddChild(view);
	if (sorted)
		view->SetSortColumn(column, false, true);
	window->Show();
	window->Lock();

	srand(1);
	bigtime_t start = system_time();
	for (int32 i = 0; i < count; i++)
		view->AddRow(new TestRow(rand(), i, 16));
	bigtime_t add = system_time() - start;

	start = system_time();
	for (int32 i = 0; i < 100; i++) {
		BRect rect;
		view->GetRowRect(view->RowAt(count - 1 - i), &rect);
		view->RowAt(rect.LeftTop());
	}
	bigtime_t find = system_time() - start;

	start = system_time();
	for (int32 i = 0; i < 100; i++) {
		BRow* row = view->RowAt(count - 1 - i);
		view->RemoveRow(row);
		delete row;
	}
	bigtime_t remove = system_time() - start;

	start = system_time();
	view->Clear();
	bigtime_t clear = system_time() - start;
	window->Quit();

	printf("%6" B_PRId32 " rows, %s: add all %7.1f ms, find one %6.2f us, "
		"remove one %6.2f us, clear %6.1f ms\n", count,
		sorted ? "sorted  " : "unsorted", add / 1000.0, find / 100.0,
		remove / 100.0, clear / 1000.0);
}


int
main(int argc, char** argv)
{
	disable_debugger(1);
	sCompareOnly = argc > 1 && strcmp(argv[1], "compare") == 0;
	unsigned int seed = argc > 2 ? strtoul(argv[2], NULL, 0) : 1;

	resume_thread(spawn_thread(&watchdog, "watchdog", B_NORMAL_PRIORITY,
		NULL));
	BApplication app("application/x-vnd.Haiku-ColumnListViewRowsTest");

	for (int32 i = 0; i < 4; i++) {
		sChecksum = 2166136261U;
		{
			Test test(seed + i);
			test.Run(400, i == 3 ? 1500 : 60 + i * 200);
		}
		if (sCompareOnly) {
			printf("seed %" B_PRId32 ": %08" B_PRIx32 "\n", (int32)seed + i,
				sChecksum);
		}
	}
	if (!sCompareOnly)
		check_open_after_sorting();
	printf("%" B_PRId32 " checks, %" B_PRId32 " failures\n", sChecks,
		sFailures);

	if (!sCompareOnly) {
		measure(1000, false);
		measure(16000, false);
		measure(16000, true);
	}
	printf("%s\n", sFailures == 0 ? "PASS" : "FAIL");
	fflush(stdout);
	return sFailures == 0 ? 0 : 1;
}
