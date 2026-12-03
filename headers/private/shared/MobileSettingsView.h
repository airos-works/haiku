/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _MOBILE_SETTINGS_VIEW_H
#define _MOBILE_SETTINGS_VIEW_H


/*!	The touch presentation of a preferences panel, after the Settings of the
	early iPhone and iPad: pages of grouped table rows (switches, values,
	chevrons) in a navigation stack, each under a brushed metal bar with its
	title and a Back button named after the page below it.

	On a phone the pages are one stack. On a tablet (a window wider than
	kTabletWidth touch targets) the first page stays on the left as the
	master list and the pages opened from it are stacked on the right.

	Pages are made by the panel's factory from a key (a BMessage naming the
	page and what it shows), so the stack can be built again when the window
	changes between phone and tablet width. A page reads the panel's model
	in Refresh(); the panel calls MobileSettingsView::Refresh() whenever the
	model changes.

	MobileWindowSwitch hides a window's desktop layout and shows the mobile
	view in its place (and back), lifting the window's size limits while
	mobile so the shell can fit it to the screen.
*/


#include <MobileKit.h>

#include <AppFileInfo.h>
#include <Application.h>
#include <Bitmap.h>
#include <Box.h>
#include <Button.h>
#include <CheckBox.h>
#include <Control.h>
#include <File.h>
#include <GroupLayout.h>
#include <GroupView.h>
#include <LayoutUtils.h>
#include <MenuField.h>
#include <RadioButton.h>
#include <Roster.h>
#include <ScrollBar.h>
#include <ScrollView.h>
#include <String.h>
#include <StringView.h>
#include <TextControl.h>
#include <Window.h>

#include <algorithm>
#include <math.h>
#include <string.h>
#include <functional>
#include <vector>


namespace BPrivate {


static const uint32 kMsgMobilePageBack = 'mpBk';

// A window this many touch targets wide or wider gets the tablet layout.
// (15 targets is about 675 pixels at the default font size, which would make
// a 720 pixel wide phone a tablet; settings lists want more room for a split.
// The same as the other panels' MobilePreferences.h.)
static const float kMobileTabletWidth = 18.0f;


class MobileSettingsView;


// #pragma mark - Rows


/*!	A row with a value on its right, before the accessory, as in "Wi-Fi
	MyNetwork >". When both do not fit, the value keeps at least about half
	of the row and is shortened in the middle, and the title at its end.
*/
class MobileValueRow : public BMobileKit::TableRow {
public:
	MobileValueRow(const char* title, const char* value,
		BMessage* message = NULL,
		BMobileKit::RowAccessory accessory = BMobileKit::B_ROW_NO_ACCESSORY)
		:
		BMobileKit::TableRow(title, NULL, message),
		fFullTitle(title),
		fValue(value)
	{
		SetAccessory(accessory);
	}

	void SetValue(const char* value) { fValue = value; }
	const char* Value() const { return fValue.String(); }

	virtual void DrawItem(BView* owner, BRect frame, bool complete = false)
	{
		float size = be_plain_font->Size();
		float right = frame.right - size;
		if (Accessory() == BMobileKit::B_ROW_CHEVRON)
			right -= ceilf(size * 1.1f) + size * 0.6f;
		else if (Accessory() == BMobileKit::B_ROW_CHECK)
			right -= ceilf(size * 1.4f) + size * 0.6f;
		else if (Accessory() == BMobileKit::B_ROW_SWITCH)
			right -= ceilf(size * 2.2f) * 2.4f + size * 0.6f;
		float left = frame.left + size;
		float available = right - left;

		BFont titleFont(be_bold_font);
		titleFont.SetSize(ceilf(size * 1.15f));
		float titleWidth = titleFont.StringWidth(fFullTitle.String());
		BString value(fValue);
		float valueMax = fmaxf(available - titleWidth - size,
			available * 0.45f);
		be_plain_font->TruncateString(&value, B_TRUNCATE_MIDDLE, valueMax);
		float valueWidth = value.IsEmpty() ? 0
			: be_plain_font->StringWidth(value.String());
		BString title(fFullTitle);
		if (!value.IsEmpty()) {
			titleFont.TruncateString(&title, B_TRUNCATE_END,
				fmaxf(0, available - valueWidth - size));
		}
		SetTitle(title.String());
		BMobileKit::TableRow::DrawItem(owner, frame, complete);
		SetTitle(fFullTitle.String());
		if (value.IsEmpty())
			return;

		rgb_color background = ui_color(B_LIST_BACKGROUND_COLOR);
		rgb_color color = IsSelected() ? make_color(255, 255, 255)
			: BMobileKit::MixColors(background,
				BMobileKit::CurrentSkin().displayActive, 0.85f);
		owner->PushState();
		owner->SetDrawingMode(B_OP_ALPHA);
		owner->SetFont(be_plain_font);
		owner->SetHighColor(color);
		font_height height;
		be_plain_font->GetHeight(&height);
		owner->DrawString(value.String(), BPoint(right - valueWidth,
			floorf((frame.top + frame.bottom + height.ascent
				- height.descent) / 2)));
		owner->PopState();
	}

private:
	BString	fFullTitle;
	BString	fValue;
};


/*!	Grey explanatory text under a group of rows, wrapped to the table's
	width. It cannot be tapped.
*/
// Asks the page that holds `owner` to fill its rows again (defined below)
inline void MobileRequestRefresh(BView* owner);


class MobileNoteRow : public BMobileKit::TableRow {
public:
	explicit MobileNoteRow(const char* text, bool error = false)
		:
		BMobileKit::TableRow(text),
		fError(error),
		fFont(*be_plain_font),
		fWrapWidth(-1),
		fRefreshAsked(false)
	{
		SetHeader(true);
	}

	// For example be_fixed_font for connection details
	void SetFont(const BFont& font) { fFont = font; }

	virtual void Update(BView* owner, const BFont* font)
	{
		BListItem::Update(owner, font);
		float size = be_plain_font->Size();
		fWrapWidth = owner->Bounds().Width() - 2 * size;
		_Wrap(fWrapWidth);
		font_height height;
		fFont.GetHeight(&height);
		float line = ceilf(height.ascent + height.descent + height.leading);
		SetHeight(ceilf(fLines.size() * line + size * 1.4f));
	}

	virtual void DrawItem(BView* owner, BRect frame, bool complete = false)
	{
		float size = be_plain_font->Size();
		// Wrapped for another width (the list was filled before its page
		// was laid out, or it was resized): the page fills it again, and
		// the new rows wrap for this width.
		if (fabsf(frame.Width() - 2 * size - fWrapWidth) > 1
			&& !fRefreshAsked) {
			fRefreshAsked = true;
			MobileRequestRefresh(owner);
		}
		rgb_color background = ui_color(B_LIST_BACKGROUND_COLOR);
		rgb_color text = ui_color(B_LIST_ITEM_TEXT_COLOR);
		owner->PushState();
		owner->SetHighColor(background);
		owner->FillRect(frame);
		owner->SetDrawingMode(B_OP_ALPHA);
		owner->SetFont(&fFont);
		owner->SetHighColor(fError ? ui_color(B_FAILURE_COLOR)
			: BMobileKit::MixColors(background, text, 0.6f));
		font_height height;
		fFont.GetHeight(&height);
		float line = ceilf(height.ascent + height.descent + height.leading);
		float y = frame.top + size * 0.7f + height.ascent;
		for (size_t i = 0; i < fLines.size(); i++, y += line)
			owner->DrawString(fLines[i].String(), BPoint(frame.left + size, y));
		owner->PopState();
	}

private:
	// Breaks the text at spaces (and inside words longer than a line),
	// keeping each paragraph's indentation.
	void _Wrap(float width)
	{
		fLines.clear();
		if (width < 20)
			width = 20;
		BString text(Title());
		int32 start = 0;
		while (start <= text.Length()) {
			int32 newline = text.FindFirst('\n', start);
			if (newline < 0)
				newline = text.Length();
			BString paragraph;
			text.CopyInto(paragraph, start, newline - start);
			start = newline + 1;

			int32 indent = 0;
			while (indent < paragraph.Length() && paragraph[indent] == ' ')
				indent++;
			BString prefix;
			paragraph.CopyInto(prefix, 0, indent);
			BString line(prefix);
			bool empty = true;
			int32 position = indent;
			while (position < paragraph.Length()) {
				int32 space = paragraph.FindFirst(' ', position);
				if (space < 0)
					space = paragraph.Length();
				BString word;
				paragraph.CopyInto(word, position, space - position);
				position = space + 1;
				BString candidate(line);
				if (!empty)
					candidate << ' ';
				candidate << word;
				if (fFont.StringWidth(candidate.String()) <= width) {
					line = candidate;
					empty = false;
					continue;
				}
				if (!empty) {
					fLines.push_back(line);
					line = prefix;
					empty = true;
				}
				// a word longer than the line is broken where it must
				while (fFont.StringWidth((BString(line) << word).String())
						> width && word.CountChars() > 1) {
					int32 chars = word.CountChars();
					int32 fit = 1;
					while (fit < chars) {
						BString part;
						word.CopyCharsInto(part, 0, fit + 1);
						if (fFont.StringWidth((BString(line) << part).String())
								> width)
							break;
						fit++;
					}
					BString part;
					word.CopyCharsInto(part, 0, fit);
					fLines.push_back(BString(line) << part);
					word.RemoveChars(0, fit);
					line = prefix;
				}
				line << word;
				empty = false;
			}
			fLines.push_back(line);
		}
	}

	bool					fError;
	BFont					fFont;
	std::vector<BString>	fLines;
	float					fWrapWidth;
	bool					fRefreshAsked;
};


// #pragma mark - Pages


/*!	An ON/OFF option in a form, drawn like a table row with a switch: the
	label on the left, the switch on the right, a touch target tall. Its
	value is B_CONTROL_ON or B_CONTROL_OFF, as a check box's.
*/
class MobileFormSwitch : public BControl {
public:
	MobileFormSwitch(const char* name, const char* label, BMessage* message)
		:
		BControl(name, label, message, B_WILL_DRAW | B_NAVIGABLE)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		SetExplicitMinSize(BSize(B_SIZE_UNSET, BMobileKit::TargetSize()));
		SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED,
			BMobileKit::TargetSize()));
	}

	virtual BSize MinSize()
	{
		BSize size(StringWidth(Label()) + BMobileKit::TargetSize() * 3,
			BMobileKit::TargetSize());
		return BLayoutUtils::ComposeSize(ExplicitMinSize(), size);
	}

	virtual BSize PreferredSize()
	{
		return MinSize();
	}

	virtual void Draw(BRect updateRect)
	{
		BMobileKit::TableRow row(Label());
		row.SetAccessory(BMobileKit::B_ROW_SWITCH);
		row.SetSwitch(Value() == B_CONTROL_ON);
		if (!IsEnabled())
			row.SetEnabled(false);
		row.DrawItem(this, Bounds(), true);
	}

	virtual void MouseDown(BPoint where)
	{
		if (!IsEnabled())
			return;
		SetValue(Value() == B_CONTROL_ON ? B_CONTROL_OFF : B_CONTROL_ON);
		Invoke();
	}

	virtual void KeyDown(const char* bytes, int32 count)
	{
		if (bytes[0] == B_SPACE || bytes[0] == B_ENTER)
			MouseDown(B_ORIGIN);
		else
			BControl::KeyDown(bytes, count);
	}
};


/*!	A form inside a page: rows of native controls (text fields, check boxes,
	menus) on the list background, each at least a touch target tall.
	Text fields bring up the shell keyboard by themselves.
*/
class MobileFormView : public BGroupView {
public:
	explicit MobileFormView(const char* name = "form")
		:
		BGroupView(name, B_VERTICAL, 0)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		float inset = be_plain_font->Size();
		GroupLayout()->SetInsets(inset, inset * 0.5f, inset, inset);
	}

	BStringView* AddHeading(const char* text)
	{
		BStringView* view = new BStringView("heading", text);
		BFont font(be_bold_font);
		view->SetFont(&font);
		view->SetExplicitMinSize(BSize(B_SIZE_UNSET,
			ceilf(be_plain_font->Size() * 2.6f)));
		view->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		view->SetHighUIColor(B_LIST_ITEM_TEXT_COLOR);
		GroupLayout()->AddView(view);
		return view;
	}

	template<class Control>
	Control* AddControl(Control* control)
	{
		BMobileKit::TouchTarget(control);
		// as wide as the form, and still a touch target tall
		control->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED,
			control->ExplicitMaxSize().height));
		GroupLayout()->AddView(control);
		return control;
	}

	BStringView* AddText(const char* text, bool error = false)
	{
		BStringView* view = new BStringView("text", text);
		view->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		if (error)
			view->SetHighUIColor(B_FAILURE_COLOR);
		else
			view->SetHighUIColor(B_LIST_ITEM_TEXT_COLOR, B_LIGHTEN_1_TINT);
		GroupLayout()->AddView(view);
		return view;
	}

	void AddView(BView* view, float weight = 1.0f)
	{
		GroupLayout()->AddView(view, weight);
	}

	MobileFormSwitch* AddSwitch(const char* name, const char* label,
		BMessage* message = NULL)
	{
		MobileFormSwitch* control = new MobileFormSwitch(name, label, message);
		GroupLayout()->AddView(control);
		return control;
	}

	void AddSpace()
	{
		GroupLayout()->AddItem(BSpaceLayoutItem::CreateVerticalStrut(
			be_plain_font->Size()));
	}

	void AddGlue()
	{
		GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
	}
};


/*!	Makes the buttons, check boxes, text fields and menus of a desktop view
	(an add-on's settings view, say) at least a touch target tall while it
	is shown in a page, and gives them their sizes back afterwards.
*/
class MobileTouchSizer {
public:
	~MobileTouchSizer()
	{
		Restore();
	}

	void Apply(BView* root)
	{
		Restore();
		_Walk(root);
		root->InvalidateLayout(true);
	}

	//! Every view of a window (the root views have no parent view)
	void Apply(BWindow* window)
	{
		Restore();
		for (int32 i = 0; BView* child = window->ChildAt(i); i++) {
			_Visit(child);
			child->InvalidateLayout(true);
		}
	}

	void Restore()
	{
		for (size_t i = 0; i < fSaved.size(); i++) {
			fSaved[i].view->SetExplicitMinSize(fSaved[i].minimum);
			fSaved[i].view->SetExplicitMaxSize(fSaved[i].maximum);
		}
		fSaved.clear();
	}

private:
	struct Saved {
		BView*	view;
		BSize	minimum;
		BSize	maximum;
	};

	void _Walk(BView* view)
	{
		for (BView* child = view->ChildAt(0); child != NULL;
				child = child->NextSibling()) {
			_Visit(child);
		}
	}

	void _Visit(BView* child)
	{
		if (dynamic_cast<BButton*>(child) != NULL
			|| dynamic_cast<BCheckBox*>(child) != NULL
			|| dynamic_cast<BRadioButton*>(child) != NULL
			|| dynamic_cast<BTextControl*>(child) != NULL
			|| dynamic_cast<BMenuField*>(child) != NULL) {
			Saved saved = { child, child->ExplicitMinSize(),
				child->ExplicitMaxSize() };
			fSaved.push_back(saved);
			float target = BMobileKit::TargetSize();
			BSize minimum = saved.minimum;
			minimum.height = target;
			child->SetExplicitMinSize(minimum);
			if (child->MaxSize().height < target) {
				BSize maximum = saved.maximum;
				maximum.height = target;
				child->SetExplicitMaxSize(maximum);
			}
			return;
		}
		_Walk(child);
	}

	std::vector<Saved>	fSaved;
};


/*!	A page: a metal bar with Back, the title and an optional control on the
	right, over the page's content.
*/
class MobilePage : public BGroupView {
public:
	MobilePage(const char* title, const BMessage& key)
		:
		BGroupView("mobile page", B_VERTICAL, 0),
		fKey(key),
		fSettings(NULL),
		fBack(NULL),
		fRightHolder(NULL)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		fBar = new BMobileKit::MetalBar("page bar");
		fTitle = new BMobileKit::TitleView("title", title);
		fBackHolder = new BGroupView(B_HORIZONTAL, 0);
		fBackHolder->SetViewColor(B_TRANSPARENT_COLOR);
		fRightHolder = new BGroupView(B_HORIZONTAL, 0);
		fRightHolder->SetViewColor(B_TRANSPARENT_COLOR);
		float side = BMobileKit::TargetSize() * 2.4f;
		fBackHolder->SetExplicitMinSize(BSize(side, B_SIZE_UNSET));
		fBackHolder->SetExplicitMaxSize(BSize(side * 1.6f, B_SIZE_UNSET));
		fRightHolder->SetExplicitMinSize(BSize(side, B_SIZE_UNSET));
		fRightHolder->SetExplicitMaxSize(BSize(side * 1.6f, B_SIZE_UNSET));
		BLayoutBuilder::Group<>(fBar)
			.Add(fBackHolder, 0)
			.Add(fTitle, 1)
			.Add(fRightHolder, 0);
		fContent = new BGroupView("page content", B_VERTICAL, 0);
		fContent->SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		GroupLayout()->AddView(fBar);
		GroupLayout()->AddView(fContent, 1);
	}

	const BMessage& Key() const { return fKey; }
	const char* Title() const { return fTitle->Title(); }
	void SetTitle(const char* title) { fTitle->SetTitle(title); }
	MobileSettingsView* Settings() const { return fSettings; }

	// Called with the window locked when the model changed and when the
	// page is shown again.
	virtual void Refresh() {}

	// The window goes back to its desktop layout (false) while this page
	// stays open, or comes back to the mobile one (true): a page that shows
	// a view of the desktop gives it back and takes it again.
	virtual void PresentationChanged(bool mobile) {}

	// A Back button labelled with the page it returns to; NULL removes it.
	void SetBack(const char* label)
	{
		if (fBack != NULL) {
			fBack->RemoveSelf();
			delete fBack;
			fBack = NULL;
		}
		if (label == NULL)
			return;
		fBack = new BMobileKit::MetalButton("back", label,
			new BMessage(kMsgMobilePageBack), BMobileKit::B_BACK_BUTTON);
		fBack->SetExplicitMaxSize(BSize(BMobileKit::TargetSize() * 3.8f,
			B_SIZE_UNSET));
		fBackHolder->GroupLayout()->AddView(fBack);
		fBackHolder->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		if (Window() != NULL)
			fBack->SetTarget(this);
	}

	// A control on the right of the bar (a MetalButton, usually).
	void SetRightView(BView* view)
	{
		while (BView* child = fRightHolder->ChildAt(0)) {
			child->RemoveSelf();
			delete child;
		}
		for (int32 i = fRightHolder->GroupLayout()->CountItems(); i-- > 0;)
			delete fRightHolder->GroupLayout()->RemoveItem(i);
		if (view == NULL)
			return;
		fRightHolder->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		fRightHolder->GroupLayout()->AddView(view);
	}

	BGroupLayout* ContentLayout() const { return fContent->GroupLayout(); }

	// A table filling the page; its rows send their messages to the page.
	BMobileKit::TableView* AddTable(const char* name = "table")
	{
		return AddTable(new BMobileKit::TableView(name));
	}

	template<class Table>
	Table* AddTable(Table* table)
	{
		fTables.push_back(table);
		ContentLayout()->AddView(BMobileKit::Scroll("table scroll", table), 1);
		return table;
	}

	// A form in a vertically scrolling area filling the page.
	MobileFormView* AddForm()
	{
		MobileFormView* form = new MobileFormView();
		BGroupView* holder = new BGroupView(B_VERTICAL, 0);
		holder->SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		holder->GroupLayout()->AddView(form);
		holder->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		ContentLayout()->AddView(new BScrollView("form scroll", holder, 0,
			false, true, B_NO_BORDER), 1);
		return form;
	}

	virtual void AttachedToWindow()
	{
		BGroupView::AttachedToWindow();
		if (fBack != NULL)
			fBack->SetTarget(this);
		for (size_t i = 0; i < fTables.size(); i++)
			fTables[i]->SetTarget(this);
		// The bar's buttons talk to the page too (what it does not handle
		// goes on to the window, its next handler)
		for (BView* child = fRightHolder->ChildAt(0); child != NULL;
				child = child->NextSibling()) {
			BControl* control = dynamic_cast<BControl*>(child);
			if (control != NULL && !control->Messenger().IsValid())
				control->SetTarget(this);
		}
	}

	virtual void MessageReceived(BMessage* message);

private:
	friend class MobileSettingsView;

	BMessage						fKey;
	MobileSettingsView*				fSettings;
	BMobileKit::MetalBar*			fBar;
	BMobileKit::TitleView*			fTitle;
	BMobileKit::MetalButton*		fBack;
	BGroupView*						fBackHolder;
	BGroupView*						fRightHolder;
	BGroupView*						fContent;
	std::vector<BMobileKit::TableView*> fTables;
};


/*!	Fills a table again, keeping its scroll position:
		TableFiller fill(table);
		fill.Header("Section");
		fill.Row(...);
*/
class MobileTableFiller {
public:
	explicit MobileTableFiller(BMobileKit::TableView* table)
		:
		fTable(table),
		fScroll(0)
	{
		BScrollBar* bar = table->ScrollBar(B_VERTICAL);
		if (bar != NULL)
			fScroll = bar->Value();
		table->RemoveRows();
	}

	~MobileTableFiller()
	{
		if (fScroll > 0)
			fTable->ScrollTo(0, fScroll);
		fTable->Invalidate();
	}

	BMobileKit::TableRow* Header(const char* title)
	{
		BMobileKit::TableRow* row = new BMobileKit::TableRow(title);
		row->SetHeader(true);
		fTable->AddItem(row);
		return row;
	}

	BMobileKit::TableRow* Row(const char* title, const char* detail,
		BMessage* message,
		BMobileKit::RowAccessory accessory = BMobileKit::B_ROW_NO_ACCESSORY)
	{
		BMobileKit::TableRow* row = new BMobileKit::TableRow(title, detail,
			message);
		row->SetAccessory(accessory);
		fTable->AddItem(row);
		return row;
	}

	MobileValueRow* Value(const char* title, const char* value,
		BMessage* message = NULL,
		BMobileKit::RowAccessory accessory = BMobileKit::B_ROW_NO_ACCESSORY)
	{
		MobileValueRow* row = new MobileValueRow(title, value, message,
			accessory);
		fTable->AddItem(row);
		return row;
	}

	BMobileKit::TableRow* Switch(const char* title, bool on, BMessage* message,
		const char* detail = NULL)
	{
		BMobileKit::TableRow* row = new BMobileKit::TableRow(title, detail,
			message);
		row->SetAccessory(BMobileKit::B_ROW_SWITCH);
		row->SetSwitch(on);
		fTable->AddItem(row);
		return row;
	}

	BMobileKit::TableRow* Check(const char* title, bool checked,
		BMessage* message, const char* detail = NULL)
	{
		BMobileKit::TableRow* row = new BMobileKit::TableRow(title, detail,
			message);
		row->SetAccessory(checked ? BMobileKit::B_ROW_CHECK
			: BMobileKit::B_ROW_NO_ACCESSORY);
		fTable->AddItem(row);
		return row;
	}

	BMobileKit::TableRow* Action(const char* title, BMessage* message,
		bool destructive = false)
	{
		BMobileKit::TableRow* row = new BMobileKit::TableRow(title, NULL,
			message);
		row->SetDestructive(destructive);
		fTable->AddItem(row);
		return row;
	}

	MobileNoteRow* Note(const char* text, bool error = false,
		const BFont* font = NULL)
	{
		MobileNoteRow* row = new MobileNoteRow(text, error);
		if (font != NULL)
			row->SetFont(*font);
		fTable->AddItem(row);
		return row;
	}

	void Add(BMobileKit::TableRow* row)
	{
		fTable->AddItem(row);
	}

private:
	BMobileKit::TableView*	fTable;
	float					fScroll;
};


// #pragma mark - MobileSettingsView


/*!	What a tablet's detail column shows while nothing is chosen: the
	application's icon, faint, in the middle.
*/
class MobileEmptyDetailView : public BView {
public:
	MobileEmptyDetailView()
		:
		BView("empty detail", B_WILL_DRAW | B_FRAME_EVENTS),
		fIcon(NULL)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));
		app_info info;
		if (be_app != NULL && be_app->GetAppInfo(&info) == B_OK) {
			float size = ceilf(BMobileKit::TargetSize() * 2.4f);
			BBitmap* icon = new BBitmap(BRect(0, 0, size - 1, size - 1),
				B_RGBA32);
			// From the executable's resources as well: a copied binary
			// may have no icon attribute
			BFile file(&info.ref, B_READ_ONLY);
			BAppFileInfo appInfo(&file);
			appInfo.SetInfoLocation(B_USE_BOTH_LOCATIONS);
			if (appInfo.GetIcon(icon, (icon_size)(int32)size) == B_OK) {
				// faint: a quarter of its opacity
				uint8* bits = (uint8*)icon->Bits();
				for (int32 i = 3; i < (int32)icon->BitsLength(); i += 4)
					bits[i] = bits[i] / 4;
				fIcon = icon;
			} else
				delete icon;
		}
	}

	virtual ~MobileEmptyDetailView()
	{
		delete fIcon;
	}

	virtual void Draw(BRect updateRect)
	{
		if (fIcon == NULL)
			return;
		BRect bounds = Bounds();
		BRect icon = fIcon->Bounds();
		icon.OffsetTo(floorf((bounds.Width() - icon.Width()) / 2),
			floorf((bounds.Height() - icon.Height()) / 2));
		SetDrawingMode(B_OP_ALPHA);
		SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
		DrawBitmap(fIcon, icon);
	}

	virtual void FrameResized(float width, float height)
	{
		Invalidate();
	}

private:
	BBitmap*	fIcon;
};


class MobileSettingsView : public BGroupView {
public:
	typedef std::function<MobilePage*(const BMessage& key)> Factory;

	MobileSettingsView(const BMessage& rootKey, Factory factory)
		:
		BGroupView("mobile settings", B_HORIZONTAL, 0),
		fFactory(factory),
		fSplit(true),
		fTablet(false),
		fBuilt(false),
		fMaster(NULL),
		fNavigation(NULL),
		fDivider(NULL)
	{
		SetFlags(Flags() | B_FRAME_EVENTS);
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		fKeys.push_back(rootKey);
	}

	// The page shown on the right of a tablet while only the master page is
	// open (for example the first item of the master list); an empty
	// message for none. Setting the same key again changes nothing.
	void SetDefaultDetail(const BMessage& key)
	{
		if (_SameKey(key, fDefaultDetail))
			return;
		fDefaultDetail = key;
		if (fBuilt && fTablet && fKeys.size() == 1)
			_BuildDetail();
	}

	// Without a split the pages are one stack at every width, for a panel
	// whose first page is all there is to it (a tablet shows it like a
	// detail page of the system's settings).
	void SetSplit(bool split)
	{
		fSplit = split;
	}

	bool IsTablet() const { return fTablet; }

	// Opens the page for `key` from `from`: on a tablet, a page opened from
	// the master list (or while only the master list is open) replaces what
	// is on the right.
	void Push(const BMessage& key, MobilePage* from = NULL)
	{
		if (!fBuilt) {
			fKeys.push_back(key);
			return;
		}
		if (fTablet && (from == NULL ? fKeys.size() <= 1 : from == fMaster)) {
			fKeys.resize(1);
			fKeys.push_back(key);
			_BuildDetail();
			return;
		}
		fKeys.push_back(key);
		MobilePage* page = _Make(fKeys.size() - 1);
		if (page != NULL)
			fNavigation->Push(page);
		else
			fKeys.pop_back();
	}

	// Closes the page on top. On a tablet, closing the first page on the
	// right leaves it empty (or shows the default page).
	void Back()
	{
		if (fKeys.size() <= 1 || !fBuilt)
			return;
		fKeys.pop_back();
		if (fTablet && fKeys.size() == 1) {
			_BuildDetail();
			return;
		}
		fNavigation->Back();
		if (MobilePage* page = TopPage())
			page->Refresh();
	}

	void PopToRoot()
	{
		while (fKeys.size() > 1)
			Back();
	}

	// Closes the first open page above the root for which `remove` is
	// true, and every page above it.
	void PopWhile(std::function<bool(const BMessage& key)> remove)
	{
		size_t count = fKeys.size();
		for (size_t i = 1; i < fKeys.size(); i++) {
			if (remove(fKeys[i])) {
				count = i;
				break;
			}
		}
		while (fKeys.size() > count)
			Back();
	}

	size_t Depth() const { return fKeys.size(); }
	const BMessage& KeyAt(size_t index) const { return fKeys[index]; }

	MobilePage* TopPage() const
	{
		if (fNavigation == NULL)
			return NULL;
		BCardLayout* layout = fNavigation->CardLayout();
		BLayoutItem* item = layout->VisibleItem();
		if (item == NULL)
			return fMaster;
		return dynamic_cast<MobilePage*>(item->View());
	}

	// Calls `function` for every open page.
	void ForEachPage(std::function<void(MobilePage*)> function)
	{
		if (!fBuilt)
			return;
		if (fMaster != NULL)
			function(fMaster);
		BCardLayout* layout = fNavigation->CardLayout();
		for (int32 i = 0; i < layout->CountItems(); i++) {
			MobilePage* page = dynamic_cast<MobilePage*>(
				layout->ItemAt(i)->View());
			if (page != NULL)
				function(page);
		}
	}

	// Asks every open page to read the model again.
	void Refresh()
	{
		if (!fBuilt)
			return;
		if (fMaster != NULL)
			fMaster->Refresh();
		BCardLayout* layout = fNavigation->CardLayout();
		for (int32 i = 0; i < layout->CountItems(); i++) {
			MobilePage* page = dynamic_cast<MobilePage*>(
				layout->ItemAt(i)->View());
			if (page != NULL)
				page->Refresh();
		}
	}

	virtual void AttachedToWindow()
	{
		BGroupView::AttachedToWindow();
		if (!fBuilt) {
			fTablet = _WantsTablet(Bounds().Width());
			_Build();
		}
	}

	virtual void FrameResized(float width, float height)
	{
		BGroupView::FrameResized(width, height);
		bool tablet = _WantsTablet(width);
		if (tablet != fTablet) {
			fTablet = tablet;
			_Build();
		}
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == kMsgMobilePageBack) {
			Back();
			return;
		}
		BGroupView::MessageReceived(message);
	}

	// Tablet split when the window is wide enough
	static bool WantsTablet(float width)
	{
		return width >= kMobileTabletWidth * BMobileKit::TargetSize();
	}

private:
	static bool _SameKey(const BMessage& a, const BMessage& b)
	{
		if (a.what != b.what || a.IsEmpty() != b.IsEmpty())
			return false;
		ssize_t size = a.FlattenedSize();
		if (size != b.FlattenedSize())
			return false;
		std::vector<char> first(size), second(size);
		return a.Flatten(first.data(), size) == B_OK
			&& b.Flatten(second.data(), size) == B_OK
			&& memcmp(first.data(), second.data(), size) == 0;
	}

	bool _WantsTablet(float width) const
	{
		if (!fSplit)
			return false;
		if (width < 10)
			return fTablet;
		return WantsTablet(width);
	}

	MobilePage* _Make(size_t index)
	{
		MobilePage* page = fFactory(fKeys[index]);
		if (page == NULL)
			return NULL;
		page->fSettings = this;
		size_t first = fTablet ? 1 : 0;
		if (index > first) {
			MobilePage* below = NULL;
			BCardLayout* layout = fNavigation->CardLayout();
			BLayoutItem* item = layout->ItemAt(layout->CountItems() - 1);
			if (item != NULL)
				below = dynamic_cast<MobilePage*>(item->View());
			if (below == NULL && index == 1)
				below = fMaster;
			page->SetBack(below != NULL ? below->Title() : "Back");
		}
		page->Refresh();
		return page;
	}

	void _Clear()
	{
		while (BView* child = ChildAt(0)) {
			child->RemoveSelf();
			delete child;
		}
		for (int32 i = GroupLayout()->CountItems(); i-- > 0;)
			delete GroupLayout()->RemoveItem(i);
		fMaster = NULL;
		fNavigation = NULL;
		fDivider = NULL;
	}

	void _Build()
	{
		fBuilt = true;
		// Keep only keys whose pages can still be made
		_Clear();
		fNavigation = new BMobileKit::NavigationView("pages");
		if (fTablet) {
			fMaster = fFactory(fKeys[0]);
			if (fMaster == NULL)
				return;
			fMaster->fSettings = this;
			fMaster->Refresh();
			// The master column as wide as the other panels' (a third)
			float width = floorf(std::max(Bounds().Width() * 0.34f,
				BMobileKit::TargetSize() * 6.5f));
			fMaster->SetExplicitMinSize(BSize(width, B_SIZE_UNSET));
			fMaster->SetExplicitMaxSize(BSize(width, B_SIZE_UNLIMITED));
			fDivider = new BView("divider", 0);
			fDivider->SetViewColor(BMobileKit::CurrentSkin().barEdge);
			fDivider->SetExplicitMinSize(BSize(0, B_SIZE_UNSET));
			fDivider->SetExplicitMaxSize(BSize(0, B_SIZE_UNLIMITED));
			GroupLayout()->AddView(fMaster, 0);
			GroupLayout()->AddView(fDivider, 0);
			GroupLayout()->AddView(fNavigation, 1);
			_BuildDetail();
		} else {
			GroupLayout()->AddView(fNavigation, 1);
			for (size_t i = 0; i < fKeys.size(); i++) {
				MobilePage* page = _Make(i);
				if (page == NULL) {
					fKeys.resize(i);
					break;
				}
				fNavigation->Push(page);
			}
		}
	}

	void _BuildDetail()
	{
		BCardLayout* layout = fNavigation->CardLayout();
		while (layout->CountItems() > 0) {
			BView* view = layout->ItemAt(0)->View();
			layout->RemoveView(view);
			delete view;
		}
		if (fKeys.size() == 1 && !fDefaultDetail.IsEmpty()) {
			fKeys.push_back(fDefaultDetail);
		}
		if (fKeys.size() == 1) {
			// nothing to show on the right: the panel's icon
			MobilePage* empty = new MobilePage("", BMessage());
			empty->fSettings = this;
			empty->ContentLayout()->AddView(new MobileEmptyDetailView, 1);
			fNavigation->Push(empty);
			return;
		}
		for (size_t i = 1; i < fKeys.size(); i++) {
			MobilePage* page = _Make(i);
			if (page == NULL) {
				fKeys.resize(i);
				break;
			}
			fNavigation->Push(page);
		}
	}

private:
	Factory						fFactory;
	bool						fSplit;
	std::vector<BMessage>		fKeys;
	BMessage					fDefaultDetail;
	bool						fTablet;
	bool						fBuilt;
	MobilePage*					fMaster;
	BMobileKit::NavigationView*	fNavigation;
	BView*						fDivider;
};


static const uint32 kMsgMobilePageRefresh = 'mpRf';


inline void
MobileRequestRefresh(BView* owner)
{
	for (BView* view = owner; view != NULL; view = view->Parent()) {
		if (dynamic_cast<MobilePage*>(view) != NULL) {
			if (view->Looper() != NULL)
				view->Looper()->PostMessage(kMsgMobilePageRefresh, view);
			return;
		}
	}
}


inline void
MobilePage::MessageReceived(BMessage* message)
{
	if (message->what == kMsgMobilePageRefresh) {
		Refresh();
		return;
	}
	if (message->what == kMsgMobilePageBack && fSettings != NULL) {
		// Back destroys this page: let the settings view do it after this
		// message is handled.
		if (Looper() != NULL)
			Looper()->PostMessage(kMsgMobilePageBack, fSettings);
		return;
	}
	BGroupView::MessageReceived(message);
}


// #pragma mark - MobileWindowSwitch


/*!	Swaps a window between its desktop layout and a mobile view. The panel
	builds its desktop layout in a view of its own (instead of in the window)
	and puts only that view in the window's group layout:

		BGroupView* desktop = new BGroupView(B_VERTICAL);
		BLayoutBuilder::Group<>(desktop) ... ;
		BLayoutBuilder::Group<>(this, B_VERTICAL, 0).Add(desktop);
		fMobile = new MobileWindowSwitch(this, desktop);

	While mobile the desktop view is hidden as a whole (its views keep their
	own shown or hidden states, which some panels use as their state: ask
	those with view->IsHidden(view), as IsHidden() is true for every view
	of the hidden desktop), the
	mobile view is shown in its place, and the window's flags, size limits
	and default button are taken away; they come back for the desktop.
*/
class MobileWindowSwitch {
public:
	MobileWindowSwitch(BWindow* window, BView* desktop)
		:
		fWindow(window),
		fDesktop(desktop),
		fMobile(false),
		fMobileView(NULL),
		fDefaultButton(NULL)
	{
	}

	bool IsMobile() const { return fMobile; }
	BView* MobileView() const { return fMobileView; }

	// Call with the window locked. `create` makes the mobile view the first
	// time it is needed.
	void Set(bool mobile, std::function<BView*()> create)
	{
		if (mobile == fMobile)
			return;
		BGroupLayout* layout = dynamic_cast<BGroupLayout*>(
			fWindow->GetLayout());
		if (layout == NULL)
			return;
		fMobile = mobile;

		if (mobile) {
			fFlags = fWindow->Flags();
			fWindow->GetSizeLimits(&fMinWidth, &fMaxWidth, &fMinHeight,
				&fMaxHeight);
			fDefaultButton = fWindow->DefaultButton();
			fWindow->SetDefaultButton(NULL);

			fWindow->SetFlags(fFlags & ~(B_NOT_RESIZABLE | B_NOT_ZOOMABLE
				| B_NOT_H_RESIZABLE | B_NOT_V_RESIZABLE
				| B_AUTO_UPDATE_SIZE_LIMITS));
			fWindow->SetSizeLimits(0, 32768, 0, 32768);

			if (!fDesktop->IsHidden(fDesktop))
				fDesktop->Hide();
			if (fMobileView == NULL) {
				fMobileView = create();
				layout->AddView(fMobileView, 1);
			} else if (fMobileView->IsHidden(fMobileView))
				fMobileView->Show();
			if (MobileSettingsView* settings
					= dynamic_cast<MobileSettingsView*>(fMobileView)) {
				settings->ForEachPage([](MobilePage* page) {
					page->PresentationChanged(true);
				});
			}
		} else {
			if (MobileSettingsView* settings
					= dynamic_cast<MobileSettingsView*>(fMobileView)) {
				settings->ForEachPage([](MobilePage* page) {
					page->PresentationChanged(false);
				});
			}
			if (fMobileView != NULL && !fMobileView->IsHidden(fMobileView))
				fMobileView->Hide();
			if (fDesktop->IsHidden(fDesktop))
				fDesktop->Show();
			fWindow->SetSizeLimits(fMinWidth, fMaxWidth, fMinHeight,
				fMaxHeight);
			fWindow->SetFlags(fFlags);
			if (fDefaultButton != NULL)
				fWindow->SetDefaultButton(fDefaultButton);
		}
		fWindow->InvalidateLayout(true);
	}

private:
	BWindow*					fWindow;
	BView*						fDesktop;
	bool						fMobile;
	BView*						fMobileView;
	uint32						fFlags;
	float						fMinWidth, fMaxWidth, fMinHeight, fMaxHeight;
	BButton*					fDefaultButton;
};


/*!	A panel's dialog window (a wizard, an order editor) under the mobile
	shell: call Prepare() at the end of its constructor and Set() from
	B_MOBILE_VIEW_CHANGED. The shell fits the window to its work area; this
	lifts the window's size limits and makes its controls touch sized, and
	gives them back for the desktop. Views that are added later need Update().
*/
class MobileDialogFitter {
public:
	MobileDialogFitter(BWindow* window)
		:
		fWindow(window),
		fMobile(false),
		fFlags(0)
	{
	}

	void Prepare()
	{
		BMobileKit::PrepareWindow(fWindow, [this](bool mobile) {
			Set(mobile);
		});
	}

	bool IsMobile() const
	{
		return fMobile;
	}

	void Set(bool mobile)
	{
		if (mobile == fMobile)
			return;
		fMobile = mobile;
		if (mobile) {
			fFlags = fWindow->Flags();
			fWindow->GetSizeLimits(&fLimits.left, &fLimits.right,
				&fLimits.top, &fLimits.bottom);
			fWindow->SetFlags(fFlags & ~(B_AUTO_UPDATE_SIZE_LIMITS
				| B_NOT_ZOOMABLE | B_NOT_RESIZABLE | B_NOT_H_RESIZABLE
				| B_NOT_V_RESIZABLE));
			fWindow->SetSizeLimits(0, 32768, 0, 32768);
			fSizer.Apply(fWindow);
		} else {
			fSizer.Restore();
			fWindow->SetFlags(fFlags);
			fWindow->SetSizeLimits(fLimits.left, fLimits.right, fLimits.top,
				fLimits.bottom);
		}
	}

	//! Before views are removed, and after views are added
	void Restore()
	{
		fSizer.Restore();
	}

	void Update()
	{
		if (fMobile)
			fSizer.Apply(fWindow);
	}

private:
	BWindow*			fWindow;
	bool				fMobile;
	uint32				fFlags;
	BRect				fLimits;
	MobileTouchSizer	fSizer;
};


}	// namespace BPrivate


using BPrivate::kMsgMobilePageBack;
using BPrivate::MobileDialogFitter;
using BPrivate::MobileFormSwitch;
using BPrivate::MobileFormView;
using BPrivate::MobileNoteRow;
using BPrivate::MobilePage;
using BPrivate::MobileSettingsView;
using BPrivate::MobileTableFiller;
using BPrivate::MobileTouchSizer;
using BPrivate::MobileValueRow;
using BPrivate::MobileWindowSwitch;


#endif	// _MOBILE_SETTINGS_VIEW_H
