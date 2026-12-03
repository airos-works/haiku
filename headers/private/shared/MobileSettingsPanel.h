/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _MOBILE_SETTINGS_PANEL_H
#define _MOBILE_SETTINGS_PANEL_H


/*!	The touch layout of a preferences panel under air/OS Mobile, after the
	Settings application of the early iPhone and iPad, built from Mobile Kit
	controls (MobileKit.h):

	- FormPage: a scrolling page of sections. Rows are Mobile Kit TableRows
	  (values with chevrons, ON/OFF switches, check marks, buttons); sliders,
	  text fields and other views sit in cells between them.
	- Navigator: the pages of a panel. On a phone a single column with a
	  metal top bar, a Back button named after the page it returns to and
	  drill-down; on a tablet the root page as a master column beside the page
	  it opened.
	- WindowMode: swaps a window's desktop views for the Navigator and takes
	  the window's size limits away while the shell shows it, and puts both
	  back for the desktop.

	The rows usually mirror the desktop panel's own controls ("AddMirror..."):
	a change sets the desktop control and invokes it, so the panel applies it
	with its own code and the desktop layout shows it when the shell quits.
*/


#include <Button.h>
#include <CheckBox.h>
#include <GridLayout.h>
#include <GroupLayout.h>
#include <GroupView.h>
#include <LayoutUtils.h>
#include <Menu.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <MobileKit.h>
#include <RadioButton.h>
#include <SeparatorView.h>
#include <SpaceLayoutItem.h>
#include <Slider.h>
#include <String.h>
#include <TextControl.h>
#include <TextView.h>
#include <Window.h>

#include <algorithm>
#include <functional>
#include <utility>
#include <vector>


namespace MobileSettings {


using namespace BMobileKit;


enum {
	kMsgRow				= 'mSrw',	// "action"
	kMsgSlider			= 'mSsl',	// "action", "be:value"
	kMsgText			= 'mStx',	// "action"
	kMsgSearch			= 'mSsr',
	kMsgBack			= 'mSbk',
	kMsgBarAction		= 'mSba',
	kMsgRefresh			= 'mSrf',
	kMsgLayout			= 'mSlo',
	kMsgRebuild			= 'mSrb'
};


typedef std::function<void()> Action;


//! A window is laid out as a phone below this width, as a tablet above it.
inline bool
IsPhoneWidth(float width)
{
	// "about 15 touch targets": a 720 pixel wide phone at the default font
	// size (45 pixel targets) is still a phone; 18 as MobilePreferences.h
	return width < TargetSize() * 18;
}


//! A metal bar as tall as its controls.
inline MetalBar*
MakeBar(const char* name, BarPosition position = B_MOBILE_TOP_BAR)
{
	MetalBar* bar = new MetalBar(name, position);
	bar->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, TargetSize() + 2));
	return bar;
}


inline BString
StripLabel(const char* label)
{
	// "Mouse type:" -> "Mouse type"
	BString text(label != NULL ? label : "");
	text.Trim();
	if (text.EndsWith(":"))
		text.Truncate(text.Length() - 1);
	return text;
}


// #pragma mark - FormRow, FormTable


//! A TableRow that can be shown disabled.
class FormRow : public TableRow {
public:
	FormRow(const char* title, BMessage* message)
		:
		TableRow(title, NULL, message)
	{
	}

	virtual void DrawItem(BView* owner, BRect frame, bool complete = false)
	{
		TableRow::DrawItem(owner, frame, complete);
		if (IsEnabled() || IsHeader())
			return;
		rgb_color veil = ui_color(B_LIST_BACKGROUND_COLOR);
		veil.alpha = 150;
		owner->PushState();
		owner->SetDrawingMode(B_OP_ALPHA);
		owner->SetBlendingMode(B_CONSTANT_ALPHA, B_ALPHA_OVERLAY);
		owner->SetHighColor(veil);
		owner->FillRect(frame);
		owner->PopState();
	}
};


//! A TableView as tall as its rows, for a section of a scrolling page.
class FormTable : public TableView {
public:
	FormTable()
		:
		TableView("form table")
	{
	}

	static float RowHeight(TableRow* row)
	{
		float size = be_plain_font->Size();
		if (row->IsHeader())
			return ceilf(size * 2.0f);
		if (row->Detail() == NULL || row->Detail()[0] == '\0')
			return fmaxf(TargetSize(), ceilf(size * 3.6f));
		return fmaxf(TargetSize(), ceilf(size * 4.4f));
	}

	float ContentHeight()
	{
		float height = 0;
		for (int32 i = 0; i < CountItems(); i++) {
			TableRow* row = RowAt(i);
			if (row != NULL)
				height += RowHeight(row);
		}
		return fmaxf(1, height - 1);
	}

	virtual BSize MinSize()
	{
		return BSize(TargetSize() * 3, ContentHeight());
	}

	virtual BSize MaxSize()
	{
		return BSize(B_SIZE_UNLIMITED, ContentHeight());
	}

	virtual BSize PreferredSize()
	{
		return BSize(TargetSize() * 6, ContentHeight());
	}

	//! After rows gained or lost a detail line.
	void Relayout()
	{
		BFont font;
		GetFont(&font);
		SetFont(&font);
		InvalidateLayout();
		Invalidate();
	}
};


// #pragma mark - cells


//! A cell between the rows: list colours, a separator under it.
class FormCell : public BGroupView {
public:
	FormCell(orientation direction = B_VERTICAL, bool panel = false)
		:
		BGroupView(direction, B_USE_HALF_ITEM_SPACING),
		fPanel(panel)
	{
		float inset = be_plain_font->Size();
		GroupLayout()->SetInsets(inset, inset * 0.5f, inset, inset * 0.5f);
		color_which which = panel ? B_PANEL_BACKGROUND_COLOR
			: B_LIST_BACKGROUND_COLOR;
		SetViewUIColor(which);
		SetLowUIColor(which);
		SetFlags(Flags() | B_WILL_DRAW);
	}

	virtual void Draw(BRect update)
	{
		rgb_color background = ui_color(fPanel ? B_PANEL_BACKGROUND_COLOR
			: B_LIST_BACKGROUND_COLOR);
		rgb_color text = ui_color(B_LIST_ITEM_TEXT_COLOR);
		SetHighColor(MixColors(background, text, 0.16f));
		StrokeLine(Bounds().LeftBottom(), Bounds().RightBottom());
	}

private:
	bool fPanel;
};


//! A title and a value on one line, drawn like a table row's title.
class CellLabel : public BView {
public:
	CellLabel(const char* title)
		:
		BView("cell label", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
		fTitle(title)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	void SetTitle(const char* title)
	{
		if (fTitle == title)
			return;
		fTitle = title;
		Invalidate();
	}

	void SetValue(const char* value)
	{
		if (fValue == value)
			return;
		fValue = value;
		Invalidate();
	}

	virtual BSize MinSize()
	{
		return BSize(TargetSize(), _Height());
	}

	virtual BSize MaxSize()
	{
		return BSize(B_SIZE_UNLIMITED, _Height());
	}

	virtual BSize PreferredSize()
	{
		return BSize(TargetSize() * 4, _Height());
	}

	virtual void Draw(BRect update)
	{
		rgb_color background = Parent() != NULL ? Parent()->ViewColor()
			: ui_color(B_LIST_BACKGROUND_COLOR);
		rgb_color text = ui_color(B_LIST_ITEM_TEXT_COLOR);
		if (Parent() != NULL
			&& Parent()->ViewUIColor() == B_PANEL_BACKGROUND_COLOR)
			text = ui_color(B_PANEL_TEXT_COLOR);
		SetHighColor(background);
		FillRect(update);
		BFont title(be_bold_font);
		title.SetSize(ceilf(be_plain_font->Size() * 1.15f));
		font_height height;
		title.GetHeight(&height);
		float baseline = floorf((Bounds().top + Bounds().bottom
			+ height.ascent - height.descent) / 2);
		SetDrawingMode(B_OP_ALPHA);
		BFont plain(be_plain_font);
		float valueWidth = 0;
		if (!fValue.IsEmpty()) {
			BString shown(fValue);
			plain.TruncateString(&shown, B_TRUNCATE_END, Bounds().Width() / 2);
			valueWidth = plain.StringWidth(shown.String());
			SetFont(&plain);
			SetHighColor(MixColors(background, text, 0.6f));
			DrawString(shown.String(), BPoint(Bounds().right - valueWidth,
				baseline));
		}
		BString shown(fTitle);
		title.TruncateString(&shown, B_TRUNCATE_END,
			Bounds().Width() - valueWidth - be_plain_font->Size());
		SetFont(&title);
		SetHighColor(text);
		DrawString(shown.String(), BPoint(0, baseline));
	}

private:
	float _Height() const
	{
		return ceilf(be_plain_font->Size() * 2.2f);
	}

	BString fTitle;
	BString fValue;
};


/*!	A slider for a finger: a MetalSlider that fills its cell. Values are
	mapped from the desktop control's range to the kit's 0...1000.
*/
class CellSlider : public MetalSlider {
public:
	CellSlider(BMessage* message)
		:
		MetalSlider("cell slider", message, false)
	{
	}

	virtual BSize MaxSize()
	{
		return BLayoutUtils::ComposeSize(ExplicitMaxSize(),
			BSize(B_SIZE_UNLIMITED, TargetSize()));
	}
};


/*!	A paragraph under a section. Its lines are wrapped to its width; the
	height follows the line count (no height-for-width layout, which the
	scrolling page body does not do).
*/
class ParagraphView : public BView {
public:
	ParagraphView(const char* text)
		:
		BView("paragraph", B_WILL_DRAW | B_FRAME_EVENTS),
		fText(text),
		fLineCount(1)
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		SetLowUIColor(B_PANEL_BACKGROUND_COLOR);
		SetHighUIColor(B_PANEL_TEXT_COLOR);
		BFont font(be_plain_font);
		font.SetSize(ceilf(be_plain_font->Size() * 0.95f));
		SetFont(&font);
	}

	virtual BSize MinSize()
	{
		return BSize(TargetSize() * 3, _Height(fLineCount));
	}

	virtual BSize MaxSize()
	{
		return BSize(B_SIZE_UNLIMITED, _Height(fLineCount));
	}

	virtual BSize PreferredSize()
	{
		return BSize(TargetSize() * 6, _Height(fLineCount));
	}

	virtual void FrameResized(float width, float height)
	{
		BView::FrameResized(width, height);
		int32 count = (int32)_Lines(width).size();
		if (count != fLineCount) {
			fLineCount = count;
			InvalidateLayout();
		}
		Invalidate();
	}

	virtual void Draw(BRect update)
	{
		font_height metrics;
		GetFontHeight(&metrics);
		float inset = be_plain_font->Size();
		float line = ceilf(metrics.ascent + metrics.descent + metrics.leading);
		float y = inset * 0.5f + ceilf(metrics.ascent);
		std::vector<BString> lines = _Lines(Bounds().Width());
		for (size_t i = 0; i < lines.size(); i++, y += line)
			DrawString(lines[i].String(), BPoint(inset, y));
	}

private:
	float _Height(int32 lines)
	{
		font_height metrics;
		GetFontHeight(&metrics);
		float line = ceilf(metrics.ascent + metrics.descent + metrics.leading);
		return ceilf(lines * line + be_plain_font->Size());
	}

	std::vector<BString> _Lines(float width)
	{
		float room = width - 2 * be_plain_font->Size();
		std::vector<BString> lines;
		BString line;
		int32 start = 0;
		while (start < fText.Length()) {
			int32 end = fText.FindFirst(' ', start);
			if (end < 0)
				end = fText.Length();
			BString word;
			fText.CopyInto(word, start, end - start);
			start = end + 1;
			BString longer(line);
			if (longer.Length() > 0)
				longer << ' ';
			longer << word;
			if (line.Length() > 0 && StringWidth(longer.String()) > room) {
				lines.push_back(line);
				line = word;
			} else
				line = longer;
		}
		if (line.Length() > 0 || lines.empty())
			lines.push_back(line);
		return lines;
	}

	BString fText;
	int32 fLineCount;
};


inline BView*
MakeParagraph(const char* text)
{
	return new ParagraphView(text);
}


// #pragma mark - FormPage


class Navigator;


/*!	A page of the touch layout: an optional search bar over sections that
	scroll with a finger. The page is filled by its builder function, which
	runs again on Rebuild() (when the lists it shows change, or the search
	text does). Refresh() reads all values again without rebuilding.
*/
class FormPage : public BGroupView {
public:
	typedef std::function<void(FormPage* page)> Builder;

	FormPage(const char* title, Builder builder)
		:
		BGroupView(title, B_VERTICAL, 0),
		fTitle(title),
		fBuilder(builder),
		fNavigator(NULL),
		fSearch(NULL),
		fBody(new Body(this)),
		fTable(NULL),
		fBuilt(false),
		fSelected(-1)
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		GroupLayout()->AddView(fBody);
	}

	virtual ~FormPage()
	{
	}

	const char* Title() const { return fTitle.String(); }
	void SetTitle(const char* title) { fTitle = title; }

	Navigator* GetNavigator() const { return fNavigator; }
	void SetNavigator(Navigator* navigator) { fNavigator = navigator; }

	// The search bar over the page; the text filters what the builder adds.
	void SetSearchable(const char* placeholder)
	{
		if (fSearch != NULL)
			return;
		MetalBar* bar = MakeBar("search bar");
		fSearch = new SearchField("search", placeholder,
			new BMessage(kMsgSearch));
		bar->GroupLayout()->AddView(fSearch);
		GroupLayout()->AddView(0, bar);
	}

	const char* SearchText() const
	{
		return fSearch != NULL ? fSearch->Text() : "";
	}

	bool Matches(const char* text) const
	{
		const char* search = SearchText();
		if (search[0] == '\0')
			return true;
		return BString(text).IFindFirst(search) >= 0;
	}

	// A button in the top bar while the page shows (one per page).
	void SetBarAction(const char* label, Glyph glyph, Action action)
	{
		fBarLabel = label;
		fBarGlyph = glyph;
		fBarAction = action;
	}

	bool HasBarAction() const { return (bool)fBarAction; }
	const char* BarLabel() const { return fBarLabel.String(); }
	Glyph BarGlyph() const { return fBarGlyph; }
	void InvokeBarAction() { if (fBarAction) fBarAction(); }

	// #pragma mark - building

	//! Starts a new section, with a heading strip when there is a title.
	void AddSection(const char* heading = NULL)
	{
		fTable = NULL;
		if (heading != NULL && heading[0] != '\0') {
			FormRow* row = new FormRow(heading, NULL);
			row->SetHeader(true);
			_Table()->AddItem(row);
		}
	}

	//! A row with its own update function (title, detail, accessory).
	FormRow* AddRow(const char* title, Action tap,
		std::function<void(FormRow*)> update = NULL,
		RowAccessory accessory = B_ROW_NO_ACCESSORY)
	{
		BMessage* message = new BMessage(kMsgRow);
		message->AddInt32("action", (int32)fActions.size());
		fActions.push_back(tap);
		FormRow* row = new FormRow(title, message);
		row->SetAccessory(accessory);
		// the row's height follows its detail line when it is added
		if (update) {
			update(row);
			fUpdates.push_back([row, update]() { update(row); });
		}
		_Table()->AddItem(row);
		return row;
	}

	//! A row that opens a page made by the factory.
	FormRow* AddLink(const char* title, std::function<FormPage*()> factory,
		std::function<BString()> detail = NULL,
		std::function<bool()> enabled = NULL);

	//! An ON/OFF switch.
	FormRow* AddSwitch(const char* title, std::function<bool()> get,
		std::function<void(bool)> set, std::function<bool()> enabled = NULL)
	{
		FormRow* row = AddRow(title, NULL, [get, enabled](FormRow* row) {
			row->SetSwitch(get());
			row->SetEnabled(!enabled || enabled());
		}, B_ROW_SWITCH);
		fActions.back() = [this, row, get, set, enabled]() {
			if (enabled && !enabled())
				return;
			set(!get());
			row->SetSwitch(get());
			_Invalidate(row);
		};
		return row;
	}

	//! One of a set of rows with a check mark on the chosen one.
	FormRow* AddCheck(const char* title, std::function<bool()> chosen,
		Action choose, std::function<bool()> enabled = NULL)
	{
		return AddRow(title, [choose, enabled]() {
			if (!enabled || enabled())
				choose();
		}, [chosen, enabled](FormRow* row) {
			row->SetAccessory(chosen() ? B_ROW_CHECK : B_ROW_NO_ACCESSORY);
			row->SetEnabled(!enabled || enabled());
		});
	}

	//! A row that does something when tapped.
	FormRow* AddButton(const char* title, Action tap,
		std::function<bool()> enabled = NULL, bool destructive = false)
	{
		FormRow* row = AddRow(title, [tap, enabled]() {
			if (!enabled || enabled())
				tap();
		}, [enabled](FormRow* row) {
			row->SetEnabled(!enabled || enabled());
		});
		row->SetDestructive(destructive);
		return row;
	}

	//! A finger slider over a range, with the value's text beside its title.
	CellSlider* AddSlider(const char* title, int32 minimum, int32 maximum,
		std::function<int32()> get, std::function<void(int32)> set,
		std::function<BString()> valueText = NULL,
		std::function<bool()> enabled = NULL,
		bool continuous = false)
	{
		fTable = NULL;
		FormCell* cell = new FormCell(B_VERTICAL, true);
		CellLabel* label = new CellLabel(title);
		BMessage* message = new BMessage(kMsgSlider);
		message->AddInt32("action", (int32)fSliders.size());
		CellSlider* slider = new CellSlider(message);
		if (continuous) {
			BMessage* modification = new BMessage(kMsgSlider);
			modification->AddInt32("action", (int32)fSliders.size());
			slider->SetModificationMessage(modification);
		}
		cell->GroupLayout()->AddView(label);
		cell->GroupLayout()->AddView(slider);
		fBody->GroupLayout()->AddView(cell);
		fControls.push_back(slider);
		float range = fmaxf(1, maximum - minimum);
		fSliders.push_back([minimum, range, set](int32 value) {
			set(minimum + (int32)roundf(value / 1000.0f * range));
		});
		auto update = [slider, label, minimum, range, get, valueText,
			enabled]() {
			if (!slider->IsTracking()) {
				slider->SetValue((int32)roundf((get() - minimum) / range
					* 1000));
			}
			if (valueText)
				label->SetValue(valueText());
			bool on = !enabled || enabled();
			if (slider->IsEnabled() != on)
				slider->SetEnabled(on);
		};
		update();
		fUpdates.push_back(update);
		return slider;
	}

	//! A text field in a cell; the change is passed on as it is typed.
	BTextControl* AddTextField(const char* title, std::function<BString()> get,
		std::function<void(const char*)> set)
	{
		fTable = NULL;
		FormCell* cell = new FormCell(B_VERTICAL, false);
		BMessage* message = new BMessage(kMsgText);
		message->AddInt32("action", (int32)fTexts.size());
		BTextControl* field = TextField("text field", NULL, get().String(),
			NULL);
		field->SetModificationMessage(message);
		if (title != NULL && title[0] != '\0')
			cell->GroupLayout()->AddView(new CellLabel(title));
		cell->GroupLayout()->AddView(field);
		fBody->GroupLayout()->AddView(cell);
		fControls.push_back(field);
		fTexts.push_back([field, set]() { set(field->Text()); });
		fUpdates.push_back([field, get]() {
			BString text = get();
			if (!field->TextView()->IsFocus() && text != field->Text())
				field->SetText(text.String());
		});
		return field;
	}

	//! Any view in a cell of the page.
	BView* AddView(BView* view, bool panel = false, bool inset = true)
	{
		fTable = NULL;
		FormCell* cell = new FormCell(B_VERTICAL, panel);
		if (!inset)
			cell->GroupLayout()->SetInsets(0, 0, 0, 1);
		cell->GroupLayout()->AddView(view);
		fBody->GroupLayout()->AddView(cell);
		return view;
	}

	//! A view that fills the whole page and scrolls itself (no sections).
	BView* AddFill(BView* view)
	{
		fTable = NULL;
		fFill = true;
		fBody->GroupLayout()->AddView(view);
		return view;
	}

	//! Runs when the page comes on top: opened, or shown again after Back.
	void SetShownHook(Action hook) { fShownHook = hook; }

	void Shown()
	{
		if (fShownHook)
			fShownHook();
	}

	//! An explanation between sections.
	void AddText(const char* text)
	{
		fTable = NULL;
		fBody->GroupLayout()->AddView(MakeParagraph(text));
	}

	//! Space after the last section.
	void AddSpace()
	{
		fTable = NULL;
		BView* space = new BView("space", 0);
		space->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		space->SetExplicitMinSize(BSize(0, be_plain_font->Size()));
		space->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED,
			be_plain_font->Size()));
		fBody->GroupLayout()->AddView(space);
	}

	//! Something the builder does again on Refresh().
	void AddUpdate(Action update)
	{
		update();
		fUpdates.push_back(update);
	}

	//! Something done again on Tick() (a clock), and on Refresh().
	void AddTicker(Action tick)
	{
		AddUpdate(tick);
		fTickers.push_back(tick);
	}

	//! A row whose update runs again on Tick().
	void TickRow(FormRow* row, std::function<void(FormRow*)> update)
	{
		AddTicker([this, row, update]() {
			BString detail(row->Detail());
			update(row);
			if (detail != row->Detail())
				_Invalidate(row);
		});
	}

	//! A message that runs the action, for a control of the page's own;
	//! pass the control to Target() so it reaches the page.
	BMessage* ActionMessage(Action action)
	{
		BMessage* message = new BMessage(kMsgRow);
		message->AddInt32("action", (int32)fActions.size());
		fActions.push_back(action);
		return message;
	}

	template<class Control>
	Control* Target(Control* control)
	{
		fControls.push_back(control);
		return control;
	}

	void Tick()
	{
		for (size_t i = 0; i < fTickers.size(); i++)
			fTickers[i]();
	}

	// #pragma mark - state

	void Build()
	{
		_Clear();
		if (fBuilder)
			fBuilder(this);
		fTable = NULL;
		// the sections stay at the top of a page they do not fill
		if (!fFill)
			fBody->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		_SetTargets();
		fBuilt = true;
	}

	void Rebuild()
	{
		float scroll = fBody->Scroll();
		Build();
		fBody->SetScroll(scroll);
	}

	//! Reads the values again.
	void Refresh()
	{
		for (size_t i = 0; i < fUpdates.size(); i++)
			fUpdates[i]();
		for (size_t i = 0; i < fTables.size(); i++) {
			FormTable* table = fTables[i];
			// a detail line that came or went changes the row's height
			bool heights = false;
			for (int32 j = 0; table->Window() != NULL
					&& j < table->CountItems(); j++) {
				TableRow* row = table->RowAt(j);
				if (row != NULL && row->Height() != FormTable::RowHeight(row))
					heights = true;
			}
			if (heights)
				table->Relayout();
			else
				table->Invalidate();
		}
	}

	//! Keeps a row highlighted (the section shown beside the master list).
	void SetSelectedAction(int32 action)
	{
		fSelected = action;
		_ShowSelected();
	}

	virtual void AttachedToWindow()
	{
		BGroupView::AttachedToWindow();
		if (!fBuilt)
			Build();
		else
			_SetTargets();
		if (fSearch != NULL)
			fSearch->SetTarget(BMessenger(this));
		_ShowSelected();
	}

	virtual void MessageReceived(BMessage* message);

	//! The first page the root page links to (shown beside it on a tablet).
	int32 FirstLink(std::function<FormPage*()>* factory) const
	{
		if (fLinks.empty())
			return -1;
		*factory = fLinks.front().second;
		return fLinks.front().first;
	}

	float ScrollPosition() const { return fBody->Scroll(); }
	void SetScrollPosition(float position) { fBody->SetScroll(position); }

private:
	//! The scrolling part of the page.
	class Body : public BGroupView {
	public:
		Body(FormPage* page)
			:
			BGroupView("body", B_VERTICAL, 0),
			fScroll(0)
		{
			SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
			SetFlags(Flags() | B_FRAME_EVENTS);
		}

		virtual BSize MinSize()
		{
			return BSize(BGroupView::MinSize().width, TargetSize());
		}

		virtual BSize MaxSize()
		{
			return BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED);
		}

		virtual void DoLayout()
		{
			BGroupView::DoLayout();
			SetScroll(fScroll);
		}

		virtual void FrameResized(float width, float height)
		{
			BGroupView::FrameResized(width, height);
			SetScroll(fScroll);
			// keep the focused field above the keyboard
			BView* focus = Window() != NULL ? Window()->CurrentFocus() : NULL;
			for (BView* view = focus; view != NULL; view = view->Parent()) {
				if (view != this)
					continue;
				BRect frame = ConvertFromScreen(
					focus->ConvertToScreen(focus->Bounds()));
				if (frame.bottom > Bounds().bottom)
					SetScroll(fScroll + frame.bottom - Bounds().bottom + 8);
				else if (frame.top < Bounds().top)
					SetScroll(fScroll - (Bounds().top - frame.top) - 8);
				break;
			}
		}

		float ContentHeight()
		{
			float height = 0;
			BGroupLayout* layout = GroupLayout();
			for (int32 i = 0; i < layout->CountItems(); i++) {
				BLayoutItem* item = layout->ItemAt(i);
				if (item->IsVisible() && item->View() != NULL)
					height = fmaxf(height, item->Frame().bottom + 1);
			}
			return height;
		}

		float Scroll() const { return fScroll; }

		void SetScroll(float scroll)
		{
			float limit = fmaxf(0, ContentHeight() - Bounds().Height() - 1);
			fScroll = roundf(fmaxf(0, fminf(scroll, limit)));
			if (Bounds().top != fScroll)
				ScrollTo(0, fScroll);
		}

		virtual void MessageReceived(BMessage* message)
		{
			if (message->what != B_MOUSE_WHEEL_CHANGED) {
				BGroupView::MessageReceived(message);
				return;
			}
			float pixelsX, pixelsY;
			if (message->FindFloat("be:wheel_pixel_delta_x", &pixelsX) == B_OK
				&& message->FindFloat("be:wheel_pixel_delta_y", &pixelsY)
					== B_OK) {
				SetScroll(fScroll + pixelsY);
				return;
			}
			float delta = message->GetFloat("be:wheel_delta_y", 0);
			SetScroll(fScroll + delta * be_plain_font->Size() * 3);
		}

		virtual void Draw(BRect update)
		{
			SetHighUIColor(B_PANEL_BACKGROUND_COLOR);
			FillRect(update);
		}

	private:
		float fScroll;
	};

	FormTable* _Table()
	{
		if (fTable == NULL) {
			fTable = new FormTable();
			fBody->GroupLayout()->AddView(fTable);
			fTables.push_back(fTable);
		}
		return fTable;
	}

	void _Clear()
	{
		while (BView* child = fBody->ChildAt(0)) {
			child->RemoveSelf();
			delete child;
		}
		// the glue
		BGroupLayout* layout = fBody->GroupLayout();
		while (layout->CountItems() > 0)
			delete layout->RemoveItem((int32)0);
		fTables.clear();
		fControls.clear();
		fActions.clear();
		fSliders.clear();
		fTexts.clear();
		fUpdates.clear();
		fTickers.clear();
		fLinks.clear();
		fTable = NULL;
		fFill = false;
	}

	void _SetTargets()
	{
		if (Window() == NULL)
			return;
		for (size_t i = 0; i < fTables.size(); i++)
			fTables[i]->SetTarget(this);
		for (size_t i = 0; i < fControls.size(); i++)
			fControls[i]->SetTarget(this);
	}

	void _ShowSelected()
	{
		for (size_t t = 0; t < fTables.size(); t++) {
			FormTable* table = fTables[t];
			for (int32 i = 0; i < table->CountItems(); i++) {
				TableRow* row = table->RowAt(i);
				BMessage* message = row != NULL ? row->Message() : NULL;
				bool selected = message != NULL && fSelected >= 0
					&& message->GetInt32("action", -1) == fSelected;
				if (selected && !row->IsSelected())
					table->Select(i, true);
				else if (!selected && row != NULL && row->IsSelected())
					table->Deselect(i);
			}
		}
	}

	void _Invalidate(TableRow* row)
	{
		for (size_t i = 0; i < fTables.size(); i++) {
			int32 index = fTables[i]->IndexOf(row);
			if (index >= 0)
				fTables[i]->InvalidateItem(index);
		}
	}

	BString fTitle;
	Builder fBuilder;
	Navigator* fNavigator;
	SearchField* fSearch;
	Body* fBody;
	FormTable* fTable;
	std::vector<FormTable*> fTables;
	std::vector<BControl*> fControls;
	std::vector<Action> fActions;
	std::vector<std::function<void(int32)> > fSliders;
	std::vector<Action> fTexts;
	std::vector<Action> fUpdates;
	std::vector<Action> fTickers;
	std::vector<std::pair<int32, std::function<FormPage*()> > > fLinks;
	BString fBarLabel;
	Glyph fBarGlyph = B_GLYPH_NONE;
	Action fBarAction;
	Action fShownHook;
	bool fFill = false;
	bool fBuilt;
	int32 fSelected;

	friend class Navigator;
};


// #pragma mark - Navigator


/*!	The pages of a panel's touch layout. Phone: one column, a metal bar with
	Back, the page's title and its action. Tablet: the root page as a column
	of sections; its links open their pages beside it, deeper links push.
	Pages are made again by their factories when the layout changes.
*/
class Navigator : public BGroupView {
public:
	typedef std::function<FormPage*()> Factory;

	Navigator(const char* title, Factory root)
		:
		BGroupView("mobile settings", B_VERTICAL, 0),
		fTitle(title),
		fRoot(root),
		fRootPage(NULL),
		fPhone(true),
		fLaidOut(false),
		fSection(-1),
		fBar(NULL),
		fBack(NULL),
		fTitleView(NULL),
		fAction(NULL),
		fNavigation(NULL),
		fMasterBar(NULL),
		fMaster(NULL)
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		SetFlags(Flags() | B_FRAME_EVENTS);
		SetExplicitMinSize(BSize(TargetSize() * 4, TargetSize() * 4));
		SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));
	}

	bool IsPhone() const { return fPhone; }

	//! Opens a page: on a phone it is pushed; on a tablet a page opened from
	//! the root page replaces the one beside it.
	void Open(FormPage* from, Factory factory, int32 action = -1)
	{
		if (!fPhone && from == fRootPage) {
			fSection = action;
			fRootPage->SetSelectedAction(action);
			fStack.clear();
			while (fNavigation->CardLayout()->CountItems() > 0) {
				BView* page = fNavigation->CardLayout()->ItemAt(0)->View();
				fNavigation->CardLayout()->RemoveView(page);
				delete page;
			}
		}
		_Push(factory, from == fRootPage ? action : -1);
	}

	void Back()
	{
		if (fStack.size() <= (fPhone ? 0 : 1))
			return;
		fStack.pop_back();
		fNavigation->Back();
		// a phone's page shows no row as chosen when it is back on top
		if (fPhone) {
			FormPage* top = TopPage();
			if (top != NULL)
				top->SetSelectedAction(-1);
		}
		_UpdateBar();
	}

	//! The page on show (the root page on a phone's first screen).
	FormPage* TopPage() const
	{
		if (!fStack.empty())
			return fStack.back().page;
		return fRootPage;
	}

	//! Reads every live page's values again.
	void Refresh()
	{
		if (fRootPage != NULL)
			fRootPage->Refresh();
		for (size_t i = 0; i < fStack.size(); i++)
			fStack[i].page->Refresh();
	}

	//! Runs the live pages' tickers (a clock that moves).
	void Tick()
	{
		if (fRootPage != NULL)
			fRootPage->Tick();
		for (size_t i = 0; i < fStack.size(); i++)
			fStack[i].page->Tick();
	}

	//! Fills every live page again (lists changed).
	void Rebuild()
	{
		if (fRootPage != NULL) {
			fRootPage->Rebuild();
			fRootPage->SetSelectedAction(fSection);
		}
		for (size_t i = 0; i < fStack.size(); i++)
			fStack[i].page->Rebuild();
		_UpdateBar();
	}

	//! Asks for a refresh after the messages that are queued now.
	void RefreshSoon()
	{
		if (Window() != NULL)
			Window()->PostMessage(kMsgRefresh, this);
	}

	//! Asks for a rebuild after the messages that are queued now.
	void RebuildSoon()
	{
		if (Window() != NULL)
			Window()->PostMessage(kMsgRebuild, this);
	}

	//! Starts again from the root page (a different device list...).
	void Reset()
	{
		fStack.clear();
		fSection = -1;
		_Build(fPhone);
	}

	virtual void AttachedToWindow()
	{
		BGroupView::AttachedToWindow();
		if (!fLaidOut)
			_Build(IsPhoneWidth(Window()->Bounds().Width()));
	}

	virtual void FrameResized(float width, float height)
	{
		BGroupView::FrameResized(width, height);
		// not while the window lays itself out
		if ((IsPhoneWidth(width) != fPhone
				|| (fMaster != NULL && _MasterWidth(width)
					!= fMaster->ExplicitMinSize().width))
			&& Looper() != NULL) {
			Looper()->PostMessage(kMsgLayout, this);
		}
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgBack:
				Back();
				break;
			case kMsgBarAction:
			{
				FormPage* page = TopPage();
				if (page != NULL)
					page->InvokeBarAction();
				break;
			}
			case kMsgRefresh:
				Refresh();
				break;
			case kMsgRebuild:
				Rebuild();
				break;
			case kMsgLayout:
			{
				float width = Bounds().Width();
				if (IsPhoneWidth(width) != fPhone)
					_Build(!fPhone);
				else if (fMaster != NULL) {
					// a window made at its desktop size, then resized
					float masterWidth = _MasterWidth(width);
					fMaster->SetExplicitMinSize(
						BSize(masterWidth, B_SIZE_UNSET));
					fMaster->SetExplicitMaxSize(
						BSize(masterWidth, B_SIZE_UNLIMITED));
				}
				break;
			}
			default:
				BGroupView::MessageReceived(message);
		}
	}

private:
	struct Entry {
		Factory factory;
		FormPage* page;
		int32 section;	// the root page's row that opened it, or -1
	};

	static float _MasterWidth(float total)
	{
		return fmaxf(TargetSize() * 6.5f, floorf(total * 0.34f));
	}

	FormPage* _Make(Factory factory)
	{
		FormPage* page = factory();
		page->SetNavigator(this);
		return page;
	}

	void _Push(Factory factory, int32 section = -1)
	{
		FormPage* page = _Make(factory);
		Entry entry = { factory, page, section };
		fStack.push_back(entry);
		fNavigation->Push(page);
		_UpdateBar();
	}

	void _Clear()
	{
		while (BView* child = ChildAt(0)) {
			child->RemoveSelf();
			delete child;
		}
		fRootPage = NULL;
		fBar = NULL;
		fBack = NULL;
		fTitleView = NULL;
		fAction = NULL;
		fNavigation = NULL;
		fMasterBar = NULL;
		fMaster = NULL;
		for (size_t i = 0; i < fStack.size(); i++)
			fStack[i].page = NULL;
	}

	MetalBar* _MakeBar()
	{
		MetalBar* bar = MakeBar("top bar");
		fBack = new MetalButton("back", "", new BMessage(kMsgBack),
			B_BACK_BUTTON);
		fTitleView = new TitleView("title", fTitle.String());
		fAction = new MetalButton("action", "", new BMessage(kMsgBarAction),
			B_ROUNDED_BUTTON);
		// The title stays centred: Back and the action share one width.
		BLayoutBuilder::Group<>(bar->GroupLayout())
			.Add(fBack)
			.Add(fTitleView, 10)
			.Add(fAction);
		return bar;
	}

	void _Build(bool phone)
	{
		std::vector<Entry> stack = fStack;
		_Clear();
		fPhone = phone;
		fLaidOut = true;

		fRootPage = _Make(fRoot);
		fNavigation = new NavigationView("pages");
		fNavigation->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED,
			B_SIZE_UNLIMITED));
		if (phone) {
			fBar = _MakeBar();
			GroupLayout()->AddView(fBar);
			GroupLayout()->AddView(fNavigation);
			fNavigation->Push(fRootPage);
		} else {
			BGroupView* master = new BGroupView(B_VERTICAL, 0);
			fMasterBar = MakeBar("master bar");
			fMasterBar->GroupLayout()->AddView(new TitleView("title",
				fTitle.String()));
			master->GroupLayout()->AddView(fMasterBar);
			master->GroupLayout()->AddView(fRootPage);
			float total = Window() != NULL ? Window()->Bounds().Width()
				: Bounds().Width();
			float width = _MasterWidth(total);
			fMaster = master;
			master->SetExplicitMinSize(BSize(width, B_SIZE_UNSET));
			master->SetExplicitMaxSize(BSize(width, B_SIZE_UNLIMITED));

			BGroupView* detail = new BGroupView(B_VERTICAL, 0);
			fBar = _MakeBar();
			detail->GroupLayout()->AddView(fBar);
			detail->GroupLayout()->AddView(fNavigation);

			BGroupView* split = new BGroupView(B_HORIZONTAL, 0);
			split->GroupLayout()->AddView(master);
			split->GroupLayout()->AddView(new BSeparatorView(B_VERTICAL,
				B_PLAIN_BORDER));
			split->GroupLayout()->AddView(detail);
			GroupLayout()->AddView(split);
		}

		// the pages that were open
		fStack.clear();
		if (!phone && stack.empty()) {
			// a tablet shows the first section beside the list
			fRootPage->Build();
			Factory first;
			int32 action = fRootPage->FirstLink(&first);
			if (first) {
				fSection = action;
				fRootPage->SetSelectedAction(action);
				_Push(first, action);
			}
		} else {
			if (!phone && !stack.empty() && stack[0].section >= 0)
				fSection = stack[0].section;
			if (!phone && fSection >= 0)
				fRootPage->SetSelectedAction(fSection);
			for (size_t i = 0; i < stack.size(); i++)
				_Push(stack[i].factory, stack[i].section);
		}
		if (Window() != NULL) {
			fBack->SetTarget(this);
			fAction->SetTarget(this);
		}
		_UpdateBar();
	}

	void _UpdateBar()
	{
		FormPage* top = TopPage();
		if (top != NULL)
			top->Shown();
		if (fBar == NULL)
			return;
		size_t depth = fStack.size();
		bool back = fPhone ? depth > 0 : depth > 1;
		if (back) {
			FormPage* previous = depth >= 2 ? fStack[depth - 2].page
				: fRootPage;
			fBack->SetLabel(previous != NULL ? previous->Title() : "");
			if (fBack->IsHidden(fBack))
				fBack->Show();
		} else if (!fBack->IsHidden(fBack))
			fBack->Hide();
		fTitleView->SetTitle(top != NULL ? top->Title() : fTitle.String());
		if (top != NULL && top->HasBarAction()) {
			fAction->SetLabel(top->BarLabel());
			fAction->SetGlyph(top->BarGlyph());
			if (fAction->IsHidden(fAction))
				fAction->Show();
		} else if (!fAction->IsHidden(fAction))
			fAction->Hide();
	}

	BString fTitle;
	Factory fRoot;
	FormPage* fRootPage;
	bool fPhone;
	bool fLaidOut;
	int32 fSection;
	std::vector<Entry> fStack;
	MetalBar* fBar;
	MetalButton* fBack;
	TitleView* fTitleView;
	MetalButton* fAction;
	NavigationView* fNavigation;
	MetalBar* fMasterBar;
	BView* fMaster;
};


// #pragma mark - FormPage (after Navigator)


inline FormRow*
FormPage::AddLink(const char* title, std::function<FormPage*()> factory,
	std::function<BString()> detail, std::function<bool()> enabled)
{
	int32 action = (int32)fActions.size();
	FormRow* row = AddRow(title, NULL, [detail, enabled](FormRow* row) {
		if (detail)
			row->SetDetail(detail().String());
		row->SetEnabled(!enabled || enabled());
	}, B_ROW_CHEVRON);
	fActions.back() = [this, factory, action, enabled]() {
		if (fNavigator != NULL && (!enabled || enabled()))
			fNavigator->Open(this, factory, action);
	};
	fLinks.push_back(std::make_pair(action, factory));
	return row;
}


inline void
FormPage::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgRow:
		{
			int32 action = message->GetInt32("action", -1);
			if (action < 0 || action >= (int32)fActions.size()
				|| !fActions[action])
				break;
			// copy: the action may rebuild the page
			Action run = fActions[action];
			run();
			if (fNavigator != NULL)
				fNavigator->RefreshSoon();
			break;
		}
		case kMsgSlider:
		{
			int32 action = message->GetInt32("action", -1);
			int32 value;
			if (action < 0 || action >= (int32)fSliders.size()
				|| message->FindInt32("be:value", &value) != B_OK)
				break;
			fSliders[action](value);
			if (fNavigator != NULL)
				fNavigator->RefreshSoon();
			break;
		}
		case kMsgText:
		{
			int32 action = message->GetInt32("action", -1);
			if (action >= 0 && action < (int32)fTexts.size())
				fTexts[action]();
			if (fNavigator != NULL)
				fNavigator->RefreshSoon();
			break;
		}
		case kMsgSearch:
			Rebuild();
			break;
		default:
			BGroupView::MessageReceived(message);
	}
}


// #pragma mark - mirrors of desktop controls


//! A switch for a desktop check box: the box is set and invoked.
inline FormRow*
AddMirrorSwitch(FormPage* page, BCheckBox* box, const char* title = NULL)
{
	return page->AddSwitch(title != NULL ? title : box->Label(),
		[box]() { return box->Value() == B_CONTROL_ON; },
		[box](bool on) {
			box->SetValue(on ? B_CONTROL_ON : B_CONTROL_OFF);
			box->Invoke();
		},
		[box]() { return box->IsEnabled(); });
}


//! A finger slider for a desktop slider, with its own value text.
inline CellSlider*
AddMirrorSlider(FormPage* page, BSlider* slider, const char* title = NULL,
	bool showValue = true)
{
	int32 minimum, maximum;
	slider->GetLimits(&minimum, &maximum);
	return page->AddSlider(title != NULL ? title : slider->Label(), minimum,
		maximum, [slider]() { return slider->Value(); },
		[slider](int32 value) {
			slider->SetValue(value);
			slider->Invoke();
		},
		[slider, showValue]() {
			if (!showValue)
				return BString();
			const char* text = slider->UpdateText();
			return BString(text != NULL ? text : "");
		},
		[slider]() { return slider->IsEnabled(); });
}


//! A row that invokes a desktop button.
inline FormRow*
AddMirrorButton(FormPage* page, BButton* button, const char* title = NULL,
	bool destructive = false)
{
	return page->AddButton(title != NULL ? title : button->Label(),
		[button]() { button->Invoke(); },
		[button]() { return button->IsEnabled(); }, destructive);
}


//! A check list of radio buttons: the chosen one is set and invoked.
inline void
AddMirrorRadios(FormPage* page, std::vector<BRadioButton*> radios)
{
	for (size_t i = 0; i < radios.size(); i++) {
		BRadioButton* radio = radios[i];
		page->AddCheck(radio->Label(),
			[radio]() { return radio->Value() == B_CONTROL_ON; },
			[radio]() {
				radio->SetValue(B_CONTROL_ON);
				radio->Invoke();
			},
			[radio]() { return radio->IsEnabled(); });
	}
}


//! Invokes a menu item as a click on it would: marked first in a radio
//! mode menu (BMenuItem::Invoke is protected; it is public as the
//! BInvoker's).
inline void
InvokeItem(BMenuItem* item)
{
	if (item->Menu() != NULL && item->Menu()->IsRadioMode())
		item->SetMarked(true);
	static_cast<BInvoker*>(item)->Invoke();
}


//! The label of a menu's marked item.
inline BString
MarkedLabel(BMenu* menu)
{
	BMenuItem* item = menu != NULL ? menu->FindMarked() : NULL;
	return BString(item != NULL ? item->Label() : "");
}


//! A page with a check mark per item of a desktop menu; a tap invokes it.
inline FormPage*
MakeMenuPage(const char* title, BMenu* menu, bool searchable = false)
{
	FormPage* page = new FormPage(title, [menu](FormPage* page) {
		page->AddSection();
		for (int32 i = 0; i < menu->CountItems(); i++) {
			BMenuItem* item = menu->ItemAt(i);
			if (item->Submenu() != NULL) {
				// one level of submenus: a section each
				BMenu* submenu = item->Submenu();
				page->AddSection(item->Label());
				for (int32 j = 0; j < submenu->CountItems(); j++) {
					BMenuItem* subitem = submenu->ItemAt(j);
					if (dynamic_cast<BSeparatorItem*>(subitem) != NULL
						|| !page->Matches(subitem->Label()))
						continue;
					page->AddCheck(subitem->Label(),
						[subitem]() { return subitem->IsMarked(); },
						[subitem]() { InvokeItem(subitem); },
						[subitem]() { return subitem->IsEnabled(); });
				}
				page->AddSection();
				continue;
			}
			if (dynamic_cast<BSeparatorItem*>(item) != NULL
				|| !page->Matches(item->Label()))
				continue;
			page->AddCheck(item->Label(),
				[item]() { return item->IsMarked(); },
				[item]() { InvokeItem(item); },
				[item]() { return item->IsEnabled(); });
		}
		page->AddSpace();
	});
	if (searchable)
		page->SetSearchable("Search");
	return page;
}


//! A row with a desktop menu field's choice that opens its check list.
inline FormRow*
AddMirrorMenu(FormPage* page, BMenuField* field, const char* title = NULL)
{
	BString label = StripLabel(title != NULL ? title : field->Label());
	BMenu* menu = field->Menu();
	return page->AddLink(label.String(),
		[label, menu]() { return MakeMenuPage(label.String(), menu); },
		[menu]() { return MarkedLabel(menu); },
		[field]() { return field->IsEnabled(); });
}


// #pragma mark - WindowMode


/*!	Swaps a window's desktop views for the touch layout. The desktop views
	stay in the window (hidden), so their state and their message handling
	stay as they are.
*/
class WindowMode {
public:
	WindowMode()
		:
		fWindow(NULL),
		fMobileView(NULL),
		fMobile(false)
	{
	}

	bool IsMobile() const { return fMobile; }

	//! The window's frame on the desktop, for the panel's settings.
	BRect DesktopFrame(const BWindow* window) const
	{
		return fMobile ? fDesktopFrame : window->Frame();
	}

	//! Call with the window locked; `mobile` is made once and kept.
	void Enter(BWindow* window, BView* mobile)
	{
		if (fMobile)
			return;
		fMobile = true;
		fWindow = window;
		fDesktopFrame = window->Frame();
		fFlags = window->Flags();
		window->GetSizeLimits(&fMinWidth, &fMaxWidth, &fMinHeight,
			&fMaxHeight);

		// hide what the desktop shows: the root layout's items (views and
		// nested layouts), or the top views of a window without a layout
		fHiddenItems.clear();
		fHiddenViews.clear();
		BLayout* layout = window->GetLayout();
		if (layout != NULL) {
			for (int32 i = 0; i < layout->CountItems(); i++) {
				BLayoutItem* item = layout->ItemAt(i);
				if (item->View() == mobile || !item->IsVisible())
					continue;
				fHiddenItems.push_back(item);
				item->SetVisible(false);
			}
		} else {
			for (int32 i = 0; BView* child = window->ChildAt(i); i++) {
				if (child == mobile || child->IsHidden(child))
					continue;
				fHiddenViews.push_back(child);
				child->Hide();
			}
		}
		BTwoDimensionalLayout* grid
			= dynamic_cast<BTwoDimensionalLayout*>(layout);
		if (grid != NULL) {
			grid->GetInsets(&fInsets.left, &fInsets.top, &fInsets.right,
				&fInsets.bottom);
			grid->SetInsets(0, 0, 0, 0);
		}

		if (fMobileView == NULL) {
			fMobileView = mobile;
			if (layout != NULL) {
				BGridLayout* gridLayout = dynamic_cast<BGridLayout*>(layout);
				if (gridLayout != NULL) {
					gridLayout->AddView(mobile, 0, gridLayout->CountRows(),
						std::max((int32)1, gridLayout->CountColumns()), 1);
				} else
					layout->AddView(mobile);
			} else {
				mobile->SetResizingMode(B_FOLLOW_ALL);
				mobile->MoveTo(0, 0);
				mobile->ResizeTo(window->Bounds().Width(),
					window->Bounds().Height());
				window->AddChild(mobile);
			}
		} else if (fMobileView->IsHidden(fMobileView))
			fMobileView->Show();

		window->SetFlags(fFlags & ~(B_NOT_RESIZABLE | B_NOT_ZOOMABLE
			| B_NOT_H_RESIZABLE | B_NOT_V_RESIZABLE
			| B_AUTO_UPDATE_SIZE_LIMITS));
		window->SetSizeLimits(0, 32768, 0, 32768);

		// a hidden desktop text field would keep the shell keyboard up
		BView* focus = window->CurrentFocus();
		BView* parent = focus;
		while (parent != NULL && parent != mobile)
			parent = parent->Parent();
		if (focus != NULL && parent == NULL)
			focus->MakeFocus(false);
	}

	void Leave()
	{
		if (!fMobile)
			return;
		fMobile = false;
		if (fMobileView != NULL && !fMobileView->IsHidden(fMobileView))
			fMobileView->Hide();
		for (size_t i = 0; i < fHiddenItems.size(); i++)
			fHiddenItems[i]->SetVisible(true);
		for (size_t i = 0; i < fHiddenViews.size(); i++)
			fHiddenViews[i]->Show();
		fHiddenItems.clear();
		fHiddenViews.clear();
		BTwoDimensionalLayout* grid
			= dynamic_cast<BTwoDimensionalLayout*>(fWindow->GetLayout());
		if (grid != NULL) {
			grid->SetInsets(fInsets.left, fInsets.top, fInsets.right,
				fInsets.bottom);
		}
		fWindow->SetSizeLimits(fMinWidth, fMaxWidth, fMinHeight, fMaxHeight);
		fWindow->SetFlags(fFlags);
		if (fWindow->GetLayout() != NULL)
			fWindow->GetLayout()->InvalidateLayout(true);
	}

private:
	BWindow* fWindow;
	BView* fMobileView;
	bool fMobile;
	BRect fDesktopFrame;
	uint32 fFlags;
	float fMinWidth, fMaxWidth, fMinHeight, fMaxHeight;
	BRect fInsets;
	std::vector<BLayoutItem*> fHiddenItems;
	std::vector<BView*> fHiddenViews;
};


} // namespace MobileSettings


#endif // _MOBILE_SETTINGS_PANEL_H
