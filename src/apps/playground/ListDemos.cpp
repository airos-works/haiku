/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


#include "Playground.h"

#include <LayoutBuilder.h>
#include <MessageRunner.h>
#include <StringView.h>

#include <stdio.h>


// #pragma mark - Table


class TablePage : public NavigationPage {
public:
	TablePage(bool grouped)
		:
		NavigationPage(grouped ? "Grouped table" : "Table",
			grouped ? "Grouped table" : "Table")
	{
		fTable = new TableView("table");
		fTable->SetGrouped(grouped);
		fTable->SetReorderMessage(Log("Reordered"));
		_Fill(grouped);
		GroupLayout()->AddView(Scroll("table scroll", fTable), 1);
		fEdit = new MetalButton("edit", "Edit", new BMessage('tbEd'));
		if (grouped)
			SetRightItem(fEdit);
		else {
			// both on the right: the left end keeps the back button
			fSelect = new MetalButton("select", "Select", new BMessage('tbMs'));
			BGroupView* items = new BGroupView(B_HORIZONTAL,
				be_plain_font->Size() * 0.5f);
			items->SetViewColor(B_TRANSPARENT_COLOR);
			items->GroupLayout()->AddView(fSelect);
			items->GroupLayout()->AddView(fEdit);
			SetRightItem(items);
		}
	}

	virtual void AttachedToWindow()
	{
		NavigationPage::AttachedToWindow();
		fTable->SetTarget(this);
		fEdit->SetTarget(this);
		if (fSelect != NULL)
			fSelect->SetTarget(this);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case 'tbEd':
				fTable->SetMultipleSelectionEditing(false);
				fTable->SetEditing(!fTable->IsEditing());
				fEdit->SetLabel(fTable->IsEditing() ? "Done" : "Edit");
				fEdit->SetProminent(fTable->IsEditing());
				return;
			case 'tbMs':
			{
				bool on = !(fTable->IsEditing()
					&& fTable->IsMultipleSelectionEditing());
				fTable->SetMultipleSelectionEditing(on);
				fTable->SetEditing(on);
				fSelect->SetLabel(on ? "Cancel" : "Select");
				return;
			}
			case 'tbDl':
			{
				int32 index = message->GetInt32("index", -1);
				delete fTable->RemoveItem(index);
				_Status("Deleted row %d", index);
				return;
			}
			case 'tbIn':
			{
				int32 index = message->GetInt32("index", -1);
				TableRow* row = new TableRow("New phone", "555 0100");
				row->SetStyle(B_ROW_LABEL_VALUE);
				row->SetDeleteMessage(new BMessage('tbDl'));
				fTable->AddItem(row, index);
				return;
			}
			case 'tbSw':
			{
				TableRow* row = fTable->RowAt(message->GetInt32("index", -1));
				if (row != NULL) {
					row->SetSwitch(!row->Switch());
					fTable->InvalidateItem(fTable->IndexOf(row));
				}
				break;
			}
		}
		if (message->what == kLog) {
			if (fTable->IsMultipleSelectionEditing()) {
				BString text;
				text.SetToFormat("%d rows checked",
					(int)fTable->CheckedRows().size());
				_Status(text.String());
				return;
			}
			Window()->PostMessage(message);
			return;
		}
		NavigationPage::MessageReceived(message);
	}

private:
	void _Status(const char* format, int value = 0)
	{
		BString text;
		text.SetToFormat(format, value);
		BMessage status(kStatus);
		status.AddString("text", text.String());
		Window()->PostMessage(&status);
	}

	TableRow* _Header(const char* title)
	{
		TableRow* row = new TableRow(title);
		row->SetHeader(true);
		fTable->AddItem(row);
		return row;
	}

	TableRow* _Row(const char* title, const char* detail = NULL,
		RowStyle style = B_ROW_SUBTITLE)
	{
		TableRow* row = new TableRow(title, detail, Log(title));
		row->SetStyle(style);
		fTable->AddItem(row);
		return row;
	}

	void _Fill(bool grouped)
	{
		_Header("Styles");
		_Row("Subtitle", "The detail under the title")
			->SetGlyph(B_GLYPH_MAIL);
		_Row("Value", "On", B_ROW_VALUE)->SetAccessory(B_ROW_CHEVRON);
		_Row("mobile", "+61 400 000 000", B_ROW_LABEL_VALUE);
		TableRow* wraps = _Row("A long title that wraps onto more lines "
			"instead of being cut off at the edge of the row", "And a detail "
			"that wraps as well, for notes and previews of messages.");
		wraps->SetWrapsText(true);
		TableRow* footer = new TableRow("A footer explains the section above "
			"it in small grey text that wraps.");
		footer->SetFooter(true);
		fTable->AddItem(footer);

		_Header("Accessories");
		_Row("Inbox")->SetBadge("12");
		_Row("Chevron")->SetAccessory(B_ROW_CHEVRON);
		_Row("Checked")->SetAccessory(B_ROW_CHECK);
		TableRow* toggle = _Row("Switch");
		toggle->SetAccessory(B_ROW_SWITCH);
		toggle->SetMessage(new BMessage('tbSw'));
		TableRow* detail = _Row("Detail button", "Tap the blue button");
		detail->SetAccessory(B_ROW_DETAIL_BUTTON);
		detail->SetDetailMessage(Log("Detail button"));
		_Row("Sign out")->SetDestructive(true);

		_Header("Editing");
		for (int i = 1; i <= 5; i++) {
			BString title;
			title.SetToFormat("Swipe or edit me %d", i);
			TableRow* row = _Row(title.String(), i == 2 ? "Archive + Flag"
				: "Swipe sideways for Delete");
			row->SetDeleteMessage(new BMessage('tbDl'));
			if (i == 2) {
				row->SetDeleteLabel("Archive");
				row->AddSwipeAction("Flag", Log("Flag"),
					make_color(240, 150, 30));
				row->AddSwipeAction("More", Log("More"));
			}
		}
		TableRow* insert = _Row("Add phone");
		insert->SetInsertMessage(new BMessage('tbIn'));

		if (grouped)
			return;
		const char* names[] = { "Adams", "Baker", "Carter", "Davis", "Evans",
			"Foster", "Garcia", "Hughes" };
		for (const char* name : names) {
			BString letter(name, 1);
			_Header(letter.String());
			for (int i = 0; i < 3; i++) {
				BString person;
				person.SetToFormat("%s %c.", name, 'A' + i);
				_Row(person.String());
			}
		}
		fTable->SetShowsIndex(true);
	}

	TableView* fTable;
	MetalButton* fEdit;
	MetalButton* fSelect = NULL;
};


// #pragma mark - Grid


class GridPage : public DemoPage {
public:
	GridPage()
		:
		DemoPage("Grid")
	{
		AddNote("Tiles flow and wrap to the width; turn the tablet or resize "
			"the window. Tap a tile. Select turns on checks to choose "
			"several.");
		fGrid = new GridView("grid", Log("Tile"));
		static const Glyph glyphs[] = { B_GLYPH_MAIL, B_GLYPH_CALENDAR,
			B_GLYPH_CAMERA, B_GLYPH_PICTURE, B_GLYPH_NOTE, B_GLYPH_SETTINGS,
			B_GLYPH_PERSON, B_GLYPH_LOCATION, B_GLYPH_CLOCK, B_GLYPH_BOOK };
		static const char* names[] = { "Mail", "Calendar", "Camera",
			"Photos", "Music", "Settings", "Contacts", "Maps", "Clock",
			"Books" };
		fGrid->AddSection("Favourites");
		for (int i = 0; i < 4; i++)
			fGrid->AddItem(names[i], NULL, glyphs[i]);
		fGrid->ItemAt(0)->badge = "4";
		fGrid->AddSection("Everything");
		for (int i = 0; i < 10; i++) {
			int32 index = fGrid->AddItem(names[i], NULL, glyphs[i],
				i % 3 == 0 ? "with a subtitle" : NULL);
			if (i == 6)
				fGrid->ItemAt(index)->badge = "New";
		}
		fGrid->AddItem("Photo", MakeSampleIcon(96, true), B_GLYPH_NONE,
			"a bitmap tile");
		AddView(fGrid);
		fSelect = new MetalButton("select", "Select", new BMessage('grSl'));
		SetRightItem(fSelect);
	}

	virtual bool Handle(BMessage* message)
	{
		if (message->what != 'grSl')
			return false;
		fGrid->SetEditing(!fGrid->IsEditing());
		fSelect->SetLabel(fGrid->IsEditing() ? "Done" : "Select");
		fSelect->SetProminent(fGrid->IsEditing());
		if (!fGrid->IsEditing())
			Status("Selection cleared");
		return true;
	}

	virtual void AttachedToWindow()
	{
		DemoPage::AttachedToWindow();
		fSelect->SetTarget(this);
	}

private:
	GridView* fGrid;
	MetalButton* fSelect;
};


// #pragma mark - Pull to refresh


class RefreshPage : public DemoPage {
public:
	RefreshPage()
		:
		DemoPage("Pull to refresh"),
		fRunner(NULL),
		fCount(0)
	{
		AddNote("Pull the list down past the top and let go: a spinner shows "
			"while it \"loads\" for two seconds, then a new row comes in. The "
			"list stretches past its ends and springs back.");
		Scroller()->SetRefreshMessage(new BMessage('rfGo'));
		for (int i = 0; i < 6; i++)
			_AddRow();
	}

	virtual ~RefreshPage()
	{
		delete fRunner;
	}

	virtual bool Handle(BMessage* message)
	{
		if (message->what == 'rfGo') {
			Status("Refreshing…");
			BMessage done('rfDn');
			delete fRunner;
			fRunner = new BMessageRunner(BMessenger(this), &done, 2000000, 1);
			return true;
		}
		if (message->what == 'rfDn') {
			_AddRow();
			Scroller()->EndRefreshing();
			Status("Refreshed: %" B_PRId32 " rows", fCount);
			return true;
		}
		return false;
	}

private:
	void _AddRow()
	{
		fCount++;
		BString text;
		text.SetToFormat("Message %" B_PRId32, fCount);
		BStringView* row = new BStringView("row", text.String());
		row->SetExplicitMinSize(BSize(B_SIZE_UNSET, TargetSize()));
		Content()->GroupLayout()->AddView(1, row);
	}

	BMessageRunner* fRunner;
	int32 fCount;
};


// #pragma mark - Scroll both ways


class Canvas : public BView {
public:
	Canvas()
		:
		BView("canvas", B_WILL_DRAW)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	virtual BSize PreferredSize() { return BSize(2400, 2400); }
	virtual BSize MinSize() { return BSize(2400, 2400); }

	virtual void Draw(BRect update)
	{
		float cell = 100;
		for (float y = floorf(update.top / cell) * cell; y <= update.bottom;
				y += cell) {
			for (float x = floorf(update.left / cell) * cell;
					x <= update.right; x += cell) {
				bool dark = ((int)(x / cell) + (int)(y / cell)) % 2 == 0;
				SetHighColor(dark ? make_color(70, 110, 170)
					: make_color(230, 236, 246));
				FillRect(BRect(x, y, x + cell - 1, y + cell - 1));
				SetHighColor(dark ? make_color(255, 255, 255)
					: make_color(40, 40, 40));
				char text[32];
				snprintf(text, sizeof(text), "%d,%d", (int)(x / cell),
					(int)(y / cell));
				DrawString(text, BPoint(x + 8, y + 20));
			}
		}
	}
};


class BothWaysPage : public NavigationPage {
public:
	BothWaysPage()
		:
		NavigationPage("Both ways", "Both ways")
	{
		ScrollView* scroll = new ScrollView("both", new Canvas, true, true);
		GroupLayout()->AddView(scroll, 1);
		SetRightItem(new MetalButton("top", "Top", new BMessage('bwTp')));
		fScroll = scroll;
	}

	virtual void AttachedToWindow()
	{
		NavigationPage::AttachedToWindow();
		if (MetalButton* button = dynamic_cast<MetalButton*>(RightItem()))
			button->SetTarget(this);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == 'bwTp') {
			fScroll->ScrollTo(BPoint(0, 0), true);
			return;
		}
		NavigationPage::MessageReceived(message);
	}

private:
	ScrollView* fScroll;
};


// #pragma mark - Long page


class LongPage : public DemoPage {
public:
	LongPage()
		:
		DemoPage("Long page")
	{
		AddNote("A long column in the kit's ScrollView: flick it, watch the "
			"thin indicator on the right (it fades when the page stops), pull "
			"past either end. A tap on the shell's status bar scrolls back to "
			"the top.");
		for (int i = 1; i <= 60; i++) {
			BString text;
			text.SetToFormat("Line %d", i);
			BStringView* row = new BStringView("row", text.String());
			row->SetExplicitMinSize(BSize(B_SIZE_UNSET, TargetSize() * 0.8f));
			AddView(row);
		}
	}
};


// #pragma mark -


static NavigationPage* MakeGrid() { return new GridPage; }
static NavigationPage* MakeTable() { return new TablePage(false); }
static NavigationPage* MakeGrouped() { return new TablePage(true); }
static NavigationPage* MakeRefresh() { return new RefreshPage; }
static NavigationPage* MakeBothWays() { return new BothWaysPage; }
static NavigationPage* MakeLong() { return new LongPage; }


void
AddListDemos(std::vector<Demo>& demos)
{
	demos.push_back({ "Table", "Styles, badges, swipe, reorder, index "
		"(#312, #313)", B_GLYPH_LIST, MakeTable });
	demos.push_back({ "Grouped table", "Sections as cards (#312)",
		B_GLYPH_SETTINGS, MakeGrouped });
	demos.push_back({ "Grid", "GridView with sections and badges (#314)",
		B_GLYPH_GRID, MakeGrid });
	demos.push_back({ "Pull to refresh", "ScrollView refresh (#304)",
		B_GLYPH_RELOAD, MakeRefresh });
	demos.push_back({ "Long page", "Indicators, bounce, scroll to top (#315)",
		B_GLYPH_LIST, MakeLong });
	demos.push_back({ "Both ways", "Scrolling in two directions (#315)",
		B_GLYPH_LAYERS, MakeBothWays });
}
