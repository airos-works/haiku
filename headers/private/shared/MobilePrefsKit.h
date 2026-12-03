/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 *
 * Helpers for the touch (Mobile Kit) presentation of preferences panels:
 * the iPhone Settings pattern of grouped TableView rows in drill-down pages.
 *
 * - WindowPresentation swaps a window's desktop views for a touch root view
 *   and back, lifting the window's size limits while mobile and restoring
 *   flags, limits and layout insets afterwards.
 * - SettingsPage is a page with a MetalBar (Back button named after the page
 *   it returns to, a title, optional buttons) above its content.
 * - ControlMirror turns the native controls of a desktop settings view into
 *   table rows (check boxes become ON/OFF switches, radio buttons check-mark
 *   rows, menu fields value rows with an ActionSheet, buttons action rows),
 *   and drives the desktop control itself when a row is tapped, so the
 *   panel's own code applies the change.
 */
#ifndef _MOBILE_PREFS_KIT_H
#define _MOBILE_PREFS_KIT_H


#include <Box.h>
#include <Button.h>
#include <CheckBox.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <Menu.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <MobileKit.h>
#include <RadioButton.h>
#include <ScrollBar.h>
#include <SeparatorView.h>
#include <SpaceLayoutItem.h>
#include <StringItem.h>
#include <StringView.h>
#include <TwoDimensionalLayout.h>
#include <Window.h>

#include <vector>


namespace BPrivate {
namespace MobilePrefs {


using namespace BMobileKit;


// A desktop label as a row title: without a trailing colon or ellipsis.
inline BString
RowTitle(const char* label)
{
	BString text(label);
	text.RemoveAll(B_UTF8_ELLIPSIS);
	text.RemoveAll("...");
	text.Trim();
	while (text.EndsWith(":"))
		text.Truncate(text.Length() - 1);
	return text;
}


// A window narrower than this is laid out as a phone (one column, drill-down
// with Back); a wider one as a tablet (list and page side by side). The
// settings lists need more room than a browser before a split pays off:
// 18 touch targets keep a 720 pixel wide phone (12 point font) a phone and
// make a 1024 pixel wide portrait tablet a tablet.
inline bool
IsPhoneWidth(float width)
{
	return width < 18 * TargetSize();
}


inline bool
IsPhone(BWindow* window)
{
	return IsPhoneWidth(window->Bounds().Width());
}


// #pragma mark - WindowPresentation


class WindowPresentation {
public:
	WindowPresentation()
		:
		fMobile(false),
		fRoot(NULL),
		fPhone(false)
	{
	}

	bool IsMobile() const { return fMobile; }
	BView* Root() const { return fRoot; }

	// Whether the last root was built for a phone-sized window.
	bool IsPhoneLayout() const { return fPhone; }

	// Whether the window changed between phone and tablet size since the
	// root was built (call from FrameResized() and rebuild from a posted
	// message, not from within the resize).
	bool NeedsRebuild(BWindow* window) const
	{
		return fMobile && IsPhone(window) != fPhone;
	}

	// Hides the desktop views and shows `root` filling the window. Called
	// again while mobile, it replaces the touch root view.
	void Enter(BWindow* window, BView* root)
	{
		fPhone = IsPhone(window);
		if (fMobile) {
			_SetRoot(window, root);
			return;
		}
		fMobile = true;
		fFlags = window->Flags();
		window->GetSizeLimits(&fMinWidth, &fMaxWidth, &fMinHeight,
			&fMaxHeight);
		window->SetFlags(fFlags & ~(B_NOT_RESIZABLE | B_NOT_H_RESIZABLE
			| B_NOT_V_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS));
		window->SetSizeLimits(0, 32768, 0, 32768);

		fHidden.clear();
		fHiddenItems.clear();
		if (BLayout* top = window->GetLayout()) {
			// nested layouts (BLayoutBuilder::AddGroup) are items, not views
			for (int32 i = 0; BLayoutItem* item = top->ItemAt(i); i++) {
				if (item->IsVisible()) {
					item->SetVisible(false);
					fHiddenItems.push_back(item);
				}
			}
		}
		for (int32 i = 0; BView* child = window->ChildAt(i); i++) {
			if (!child->IsHidden(child)) {
				child->Hide();
				fHidden.push_back(child);
			}
		}

		fInsetsSaved = false;
		BTwoDimensionalLayout* layout
			= dynamic_cast<BTwoDimensionalLayout*>(window->GetLayout());
		if (layout != NULL) {
			layout->GetInsets(&fInsets.left, &fInsets.top, &fInsets.right,
				&fInsets.bottom);
			layout->SetInsets(0, 0, 0, 0);
			fInsetsSaved = true;
		}
		_SetRoot(window, root);
	}

	// Puts the desktop views back and deletes the touch root view.
	void Leave(BWindow* window)
	{
		if (!fMobile)
			return;
		fMobile = false;
		_SetRoot(window, NULL);
		BTwoDimensionalLayout* layout
			= dynamic_cast<BTwoDimensionalLayout*>(window->GetLayout());
		if (layout != NULL && fInsetsSaved) {
			layout->SetInsets(fInsets.left, fInsets.top, fInsets.right,
				fInsets.bottom);
		}
		for (size_t i = 0; i < fHidden.size(); i++)
			fHidden[i]->Show();
		fHidden.clear();
		for (size_t i = 0; i < fHiddenItems.size(); i++)
			fHiddenItems[i]->SetVisible(true);
		fHiddenItems.clear();
		window->SetFlags(fFlags);
		window->SetSizeLimits(fMinWidth, fMaxWidth, fMinHeight, fMaxHeight);
		if (window->GetLayout() != NULL)
			window->GetLayout()->InvalidateLayout();
	}

private:
	void _SetRoot(BWindow* window, BView* root)
	{
		if (fRoot != NULL) {
			fRoot->RemoveSelf();
			delete fRoot;
		}
		fRoot = root;
		if (root == NULL)
			return;
		BLayout* layout = window->GetLayout();
		if (layout != NULL) {
			if (BGroupLayout* group = dynamic_cast<BGroupLayout*>(layout))
				group->AddView(root, 1000.0f);
			else
				layout->AddView(root);
			// A replaced root is not always laid out by the next pass on
			// its own: lay the whole window out now.
			window->Layout(true);
		} else {
			root->SetResizingMode(B_FOLLOW_ALL);
			root->MoveTo(0, 0);
			root->ResizeTo(window->Bounds().Width(),
				window->Bounds().Height());
			window->AddChild(root);
		}
	}

	bool fMobile;
	BView* fRoot;
	bool fPhone;
	uint32 fFlags;
	float fMinWidth, fMaxWidth, fMinHeight, fMaxHeight;
	BRect fInsets;
	bool fInsetsSaved;
	std::vector<BView*> fHidden;
	std::vector<BLayoutItem*> fHiddenItems;
};


// #pragma mark - ScrollPane


// Holds a view that may be larger than the screen (a translator's or a
// screen saver's settings view) and lets it scroll, without passing the
// view's minimum size on to the page around it. Put it in Scrolled().
class ScrollPane : public BView {
public:
	ScrollPane(const char* name, BView* content)
		:
		BView(name, B_FRAME_EVENTS),
		fContent(content),
		fFixed(content->GetLayout() == NULL
			? content->Frame().Size() : BSize(0, 0))
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		AddChild(content);
	}

	BView* Content() const { return fContent; }

	virtual BSize MinSize()
	{
		return BLayoutUtils::ComposeSize(ExplicitMinSize(),
			BSize(TargetSize() * 2, TargetSize() * 2));
	}

	virtual BSize MaxSize()
	{
		return BLayoutUtils::ComposeSize(ExplicitMaxSize(),
			BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));
	}

	virtual BSize PreferredSize()
	{
		return BLayoutUtils::ComposeSize(ExplicitPreferredSize(),
			_ContentSize());
	}

	virtual void FrameResized(float width, float height)
	{
		BView::FrameResized(width, height);
		_Arrange();
	}

	virtual void AllAttached()
	{
		BView::AllAttached();
		_Arrange();
	}

	virtual void LayoutChanged()
	{
		BView::LayoutChanged();
		_Arrange();
	}

private:
	BSize _ContentSize()
	{
		if (fContent->GetLayout() == NULL)
			return fFixed;
		BSize minimum = fContent->MinSize();
		BSize preferred = fContent->PreferredSize();
		return BSize(minimum.width, fmaxf(minimum.height, preferred.height));
	}

	void _Arrange()
	{
		BRect bounds = Bounds();
		BSize size = _ContentSize();
		float width = fmaxf(bounds.Width(), size.width);
		float height = fmaxf(bounds.Height(), size.height);
		fContent->MoveTo(0, 0);
		fContent->ResizeTo(width, height);
		if (BScrollBar* bar = ScrollBar(B_VERTICAL)) {
			float range = fmaxf(0, height - bounds.Height());
			bar->SetRange(0, range);
			bar->SetProportion(range > 0 ? bounds.Height() / height : 1);
			bar->SetSteps(be_plain_font->Size() * 2, bounds.Height() * 0.9f);
		}
		if (BScrollBar* bar = ScrollBar(B_HORIZONTAL)) {
			float range = fmaxf(0, width - bounds.Width());
			bar->SetRange(0, range);
			bar->SetProportion(range > 0 ? bounds.Width() / width : 1);
			bar->SetSteps(be_plain_font->Size() * 2, bounds.Width() * 0.9f);
		}
	}

	BView* fContent;
	BSize fFixed;
};


// A ScrollPane for `content` in a scroll view with a vertical scroll bar
// (and a horizontal one where the content can be wider than a phone).
inline BScrollView*
Scrolled(const char* name, BView* content, bool horizontal = true)
{
	return new BScrollView(name, new ScrollPane("pane", content), 0,
		horizontal, true, B_NO_BORDER);
}


// #pragma mark - Pages and tables


// A page: a metal bar with an optional Back button and buttons on the right,
// the page's title in the middle, and its content below.
class SettingsPage : public BGroupView {
public:
	SettingsPage(const char* name, const char* title,
		const char* backLabel = NULL, BMessage* back = NULL)
		:
		BGroupView(name, B_VERTICAL, 0),
		fBack(NULL),
		fContent(NULL)
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		fBar = new MetalBar("bar", B_MOBILE_TOP_BAR);
		fBar->SetExplicitMinSize(BSize(0, B_SIZE_UNSET));
		fLeading = new BGroupView(B_HORIZONTAL, 0);
		fLeading->SetViewColor(B_TRANSPARENT_COLOR);
		fTrailing = new BGroupView(B_HORIZONTAL, 0);
		fTrailing->SetViewColor(B_TRANSPARENT_COLOR);
		if (back != NULL) {
			fBack = new MetalButton("back", backLabel, back, B_BACK_BUTTON);
			fLeading->GroupLayout()->AddView(fBack);
		}
		fTitle = new TitleView("title", title);
		fTitle->SetExplicitMinSize(BSize(0, TargetSize()));
		fBar->GroupLayout()->AddView(fLeading, 0);
		fBar->GroupLayout()->AddView(fTitle, 1);
		fBar->GroupLayout()->AddView(fTrailing, 0);
		GroupLayout()->AddView(fBar, 0);
	}

	MetalBar* Bar() const { return fBar; }
	TitleView* Title() const { return fTitle; }
	BView* Content() const { return fContent; }

	// A button (MetalButton) at the right end of the bar.
	void AddTrailing(BView* view)
	{
		fTrailing->GroupLayout()->AddView(view);
	}

	// A button at the left end of the bar, after Back.
	void AddLeading(BView* view)
	{
		fLeading->GroupLayout()->AddView(view);
	}

	void SetContent(BView* content)
	{
		if (fContent != NULL) {
			fContent->RemoveSelf();
			delete fContent;
		}
		fContent = content;
		if (content != NULL) {
			// the page fills its column, whatever the content's own limits
			content->SetExplicitMaxSize(
				BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));
			GroupLayout()->AddView(content, 1);
		}
	}

	// Makes a TableView in a touch scroll view the page's content.
	TableView* SetTable(const char* name = "table")
	{
		TableView* table = new TableView(name);
		SetContent(Scroll("scroll", table));
		return table;
	}

	virtual void AttachedToWindow()
	{
		BGroupView::AttachedToWindow();
		_BalanceTitle();
	}

	virtual BSize MinSize()
	{
		BSize size = BGroupView::MinSize();
		size.width = fminf(size.width, TargetSize() * 4);
		return size;
	}

private:
	// Keeps the title centred: both ends get the width of the wider one.
	void _BalanceTitle()
	{
		float width = fmaxf(fLeading->MinSize().width,
			fTrailing->MinSize().width);
		fLeading->SetExplicitMinSize(BSize(width, B_SIZE_UNSET));
		fTrailing->SetExplicitMinSize(BSize(width, B_SIZE_UNSET));
	}

	MetalBar* fBar;
	BGroupView* fLeading;
	BGroupView* fTrailing;
	MetalButton* fBack;
	TitleView* fTitle;
	BView* fContent;
};


inline TableRow*
AddHeader(TableView* table, const char* title)
{
	TableRow* row = new TableRow(title);
	row->SetHeader(true);
	table->AddItem(row);
	return row;
}


inline TableRow*
AddRow(TableView* table, const char* title, const char* detail,
	BMessage* message, RowAccessory accessory = B_ROW_NO_ACCESSORY)
{
	TableRow* row = new TableRow(title, detail, message);
	row->SetAccessory(accessory);
	table->AddItem(row);
	return row;
}


inline TableRow*
AddSwitch(TableView* table, const char* title, bool on, BMessage* message,
	const char* detail = NULL)
{
	TableRow* row = new TableRow(title, detail, message);
	row->SetAccessory(B_ROW_SWITCH);
	row->SetSwitch(on);
	table->AddItem(row);
	return row;
}


// Lights a row as the one on show (the iPad's master list) without sending
// its message: TableView::Select() would send it, as a tap does.
inline void
HighlightRow(TableView* table, int32 index)
{
	BListItem* item = table->ItemAt(index);
	if (item == NULL || item->IsSelected())
		return;
	item->Select();
	table->InvalidateItem(index);
}


// Empties a table before it is filled again, keeping its scroll position.
class TableRefill {
public:
	explicit TableRefill(TableView* table)
		:
		fTable(table),
		fTop(table != NULL ? table->Bounds().top : 0)
	{
		if (fTable != NULL)
			fTable->RemoveRows();
	}

	~TableRefill()
	{
		if (fTable == NULL)
			return;
		fTable->Invalidate();
		if (fTable->Window() != NULL) {
			fTable->Window()->UpdateIfNeeded();
			BScrollBar* bar = fTable->ScrollBar(B_VERTICAL);
			float maximum = 0, minimum = 0;
			if (bar != NULL)
				bar->GetRange(&minimum, &maximum);
			fTable->ScrollTo(0, fminf(fTop, fmaxf(0, maximum)));
		}
	}

private:
	TableView* fTable;
	float fTop;
};


// Shows `page` alone in `navigation` (the detail side of a tablet split):
// the pages that were there are deleted.
inline void
ReplacePages(NavigationView* navigation, BView* page)
{
	BCardLayout* layout = navigation->CardLayout();
	navigation->Push(page);
	while (layout->CountItems() > 1) {
		BView* old = layout->ItemAt(0)->View();
		layout->RemoveView(old);
		delete old;
	}
	if (navigation->Window() != NULL)
		navigation->Window()->Layout(true);
}


// The master column of a tablet split: a fixed share of the window width.
inline void
SetMasterWidth(BView* master, float windowWidth)
{
	float width = fmaxf(TargetSize() * 7, floorf(windowWidth * 0.36f));
	master->SetExplicitMinSize(BSize(width, B_SIZE_UNSET));
	master->SetExplicitMaxSize(BSize(width, B_SIZE_UNLIMITED));
}


// A tablet split: master page, a thin line, detail.
inline BGroupView*
MakeSplit(BView* master, BView* detail, float windowWidth)
{
	SetMasterWidth(master, windowWidth);
	BGroupView* split = new BGroupView("split", B_HORIZONTAL, 0);
	split->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	split->GroupLayout()->AddView(master, 0);
	split->GroupLayout()->AddView(new BSeparatorView(B_VERTICAL,
		B_PLAIN_BORDER), 0);
	split->GroupLayout()->AddView(detail, 1);
	return split;
}


// Sends a menu item's message as a click on it would (BMenuItem::Invoke()
// is protected): with "when", "source" and "index", to its target or else
// to `window`.
inline void
InvokeMenuItem(BMenuItem* item, BWindow* window)
{
	if (item->Message() == NULL)
		return;
	BMessage message(*item->Message());
	message.AddInt64("when", system_time());
	message.AddPointer("source", item);
	if (item->Menu() != NULL)
		message.AddInt32("index", item->Menu()->IndexOf(item));
	BMessenger target = item->Messenger();
	if (!target.IsValid() && window != NULL)
		target = BMessenger(window);
	target.SendMessage(&message);
}


// #pragma mark - ControlMirror


// Mirrors the native controls of a desktop view as table rows. Tapping a
// row works the desktop control (value + Invoke), so the panel's own message
// handling applies the change; refill the table afterwards to show it.
class ControlMirror {
public:
	enum {
		kSelectItem = -1
	};

	ControlMirror() : fWhat(0), fOwner(NULL) {}

	void Clear() { fEntries.clear(); }

	// Adds rows for the visible, enabled controls below `root`. Row taps
	// send `what` with "mirror" (the entry) to the table's target.
	void Fill(TableView* table, BView* root, uint32 what, BWindow* owner)
	{
		fWhat = what;
		fOwner = owner;
		fEntries.clear();
		fPendingHeader = NULL;
		_Walk(table, root, root);
		if (fPendingHeader != NULL) {
			table->RemoveItem(fPendingHeader);
			delete fPendingHeader;
			fPendingHeader = NULL;
		}
	}

	// Handles a row tap (or an ActionSheet choice). Returns false if the
	// message was not one of this mirror's.
	bool Activate(BMessage* message)
	{
		int32 index;
		if (message->what != fWhat
			|| message->FindInt32("mirror", &index) != B_OK
			|| index < 0 || index >= (int32)fEntries.size())
			return false;
		Entry& entry = fEntries[index];
		if (BMenuField* field = dynamic_cast<BMenuField*>(entry.view)) {
			BMenu* menu = field->Menu();
			int32 item;
			if (message->FindInt32("item", &item) == B_OK) {
				BMenuItem* menuItem = menu != NULL ? menu->ItemAt(item) : NULL;
				if (menuItem != NULL && menuItem->IsEnabled()) {
					if (menu->IsRadioMode())
						menuItem->SetMarked(true);
					InvokeMenuItem(menuItem, field->Window());
				}
				return true;
			}
			if (menu == NULL || fOwner == NULL)
				return true;
			ActionSheet* sheet = new ActionSheet(fOwner,
				RowTitle(field->Label()));
			for (int32 i = 0; BMenuItem* menuItem = menu->ItemAt(i); i++) {
				if (menuItem->Label() == NULL || menuItem->Label()[0] == '\0'
					|| !menuItem->IsEnabled() || menuItem->Submenu() != NULL)
					continue;
				BMessage choice(fWhat);
				choice.AddInt32("mirror", index);
				choice.AddInt32("item", i);
				sheet->AddAction(menuItem->Label(), choice);
			}
			sheet->Open();
			return true;
		}
		if (BListView* list = dynamic_cast<BListView*>(entry.view)) {
			list->Select(entry.item);
			list->ScrollToSelection();
			return true;
		}
		if (BRadioButton* radio = dynamic_cast<BRadioButton*>(entry.view)) {
			if (radio->Value() == B_CONTROL_ON)
				return true;
			radio->SetValue(B_CONTROL_ON);
			radio->Invoke();
			return true;
		}
		if (BCheckBox* box = dynamic_cast<BCheckBox*>(entry.view)) {
			box->SetValue(box->Value() == B_CONTROL_ON
				? B_CONTROL_OFF : B_CONTROL_ON);
			box->Invoke();
			return true;
		}
		if (BButton* button = dynamic_cast<BButton*>(entry.view)) {
			button->Invoke();
			return true;
		}
		return true;
	}

private:
	struct Entry {
		BView* view;
		int32 item;
	};

	BMessage* _Message(int32 entry)
	{
		BMessage* message = new BMessage(fWhat);
		message->AddInt32("mirror", entry);
		return message;
	}

	int32 _Add(BView* view, int32 item = kSelectItem)
	{
		Entry entry = { view, item };
		fEntries.push_back(entry);
		fPendingHeader = NULL;
		return (int32)fEntries.size() - 1;
	}

	void _Header(TableView* table, const char* title)
	{
		if (title == NULL || title[0] == '\0')
			return;
		if (fPendingHeader != NULL) {
			fPendingHeader->SetTitle(title);
			return;
		}
		fPendingHeader = AddHeader(table, title);
	}

	static const char* _Label(const char* label, BView* view)
	{
		if (label != NULL && label[0] != '\0')
			return label;
		return view->Name() != NULL ? view->Name() : "";
	}

	static BString _Strip(const char* label)
	{
		return RowTitle(label);
	}

	void _Walk(TableView* table, BView* root, BView* view)
	{
		for (int32 i = 0; BView* child = view->ChildAt(i); i++) {
			if (child->IsHidden(root))
				continue;
			if (BMenuField* field = dynamic_cast<BMenuField*>(child)) {
				if (!field->IsEnabled() || field->Menu() == NULL)
					continue;
				BMenuItem* marked = field->Menu()->FindMarked();
				const char* value = marked != NULL ? marked->Label()
					: field->MenuItem() != NULL ? field->MenuItem()->Label()
					: NULL;
				BString title = _Strip(field->Label());
				if (title.IsEmpty() && value != NULL) {
					title = value;
					value = NULL;
				}
				AddRow(table, title, value, _Message(_Add(field)),
					B_ROW_CHEVRON);
				continue;
			}
			if (BListView* list = dynamic_cast<BListView*>(child)) {
				bool any = false;
				for (int32 j = 0; j < list->CountItems(); j++) {
					BStringItem* item
						= dynamic_cast<BStringItem*>(list->ItemAt(j));
					if (item == NULL)
						continue;
					AddRow(table, item->Text(), NULL,
						_Message(_Add(list, j)), list->IsItemSelected(j)
							? B_ROW_CHECK : B_ROW_NO_ACCESSORY);
					any = true;
				}
				(void)any;
				continue;
			}
			if (BControl* control = dynamic_cast<BControl*>(child)) {
				if (!control->IsEnabled())
					continue;
				if (dynamic_cast<BRadioButton*>(control) != NULL) {
					AddRow(table, _Label(control->Label(), control), NULL,
						_Message(_Add(control)),
						control->Value() == B_CONTROL_ON
							? B_ROW_CHECK : B_ROW_NO_ACCESSORY);
				} else if (dynamic_cast<BCheckBox*>(control) != NULL) {
					AddSwitch(table, _Label(control->Label(), control),
						control->Value() == B_CONTROL_ON,
						_Message(_Add(control)));
				} else if (dynamic_cast<BButton*>(control) != NULL) {
					AddRow(table, _Strip(control->Label()), NULL,
						_Message(_Add(control)));
				}
				continue;
			}
			if (BBox* box = dynamic_cast<BBox*>(child)) {
				if (box->Label() != NULL)
					_Header(table, _Strip(box->Label()));
			} else if (BStringView* text = dynamic_cast<BStringView*>(child)) {
				_Header(table, _Strip(text->Text()));
				continue;
			}
			_Walk(table, root, child);
		}
	}

	std::vector<Entry> fEntries;
	uint32 fWhat;
	BWindow* fOwner;
	TableRow* fPendingHeader;
};


}	// namespace MobilePrefs
}	// namespace BPrivate


#endif	// _MOBILE_PREFS_KIT_H
