/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */

/*	Playground: every control of Mobile Kit on a few tabs, to try them with
	a finger on a tablet (an X12 in air/OS Mobile) or with a mouse on the
	desktop. Each page says what to try; whatever a control sends shows in
	the strip along the top.
*/


#include "Playground.h"

#include <Application.h>
#include <Bitmap.h>
#include <LayoutBuilder.h>
#include <Screen.h>
#include <Window.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>


static const char* kSignature = "application/x-vnd.airOS-MobilePlayground";


// #pragma mark - helpers


BMessage*
Log(const char* name)
{
	BMessage* message = new BMessage(kLog);
	message->AddString("name", name);
	return message;
}


void
TargetAll(BView* root, BHandler* handler)
{
	for (int32 i = 0; i < root->CountChildren(); i++) {
		BView* child = root->ChildAt(i);
		// a page inside a page wires its own
		if (dynamic_cast<NavigationController*>(child) != NULL
			|| dynamic_cast<DemoPage*>(child) != NULL)
			continue;
		if (BInvoker* invoker = dynamic_cast<BInvoker*>(child)) {
			if (!invoker->Messenger().IsValid())
				invoker->SetTarget(handler);
		}
		if (PagedView* paged = dynamic_cast<PagedView*>(child))
			paged->SetTarget(BMessenger(handler));
		if (GridView* grid = dynamic_cast<GridView*>(child))
			grid->SetTarget(BMessenger(handler));
		if (ScrollView* scroll = dynamic_cast<ScrollView*>(child))
			scroll->SetTarget(BMessenger(handler));
		TargetAll(child, handler);
	}
}


BBitmap*
MakeSampleIcon(float size, bool colour)
{
	BRect bounds(0, 0, size - 1, size - 1);
	BBitmap* bitmap = new BBitmap(bounds, B_RGBA32, true);
	BView* view = new BView(bounds, "icon", B_FOLLOW_NONE, 0);
	bitmap->AddChild(view);
	if (bitmap->Lock()) {
		memset(bitmap->Bits(), 0, bitmap->BitsLength());
		// A framed landscape. Leave the sky transparent for template tinting.
		float unit = size / 24;
		rgb_color ink = make_color(0, 0, 0);
		view->SetDrawingMode(B_OP_ALPHA);
		view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
		BRect frame = bounds.InsetByCopy(2 * unit, 4 * unit);
		if (colour) {
			view->SetHighColor(227, 245, 248);
			view->FillRoundRect(frame, 2 * unit, 2 * unit);
		}
		view->SetHighColor(colour ? make_color(37, 92, 107) : ink);
		view->SetPenSize(roundf(2 * unit));
		view->StrokeRoundRect(frame, 2 * unit, 2 * unit);
		view->SetPenSize(1);
		view->SetHighColor(colour ? make_color(245, 166, 20) : ink);
		view->FillEllipse(BPoint(16 * unit, 9 * unit), 2 * unit, 2 * unit);
		view->SetHighColor(colour ? make_color(44, 145, 102) : ink);
		BPoint peaks[] = {
			BPoint(4 * unit, 17 * unit), BPoint(9 * unit, 10 * unit),
			BPoint(14 * unit, 15 * unit), BPoint(16 * unit, 13 * unit),
			BPoint(20 * unit, 17 * unit)
		};
		view->FillPolygon(peaks, 5);
		view->Sync();
		bitmap->Unlock();
	}
	bitmap->RemoveChild(view);
	delete view;
	return bitmap;
}


// #pragma mark - DemoPage


DemoPage::DemoPage(const char* title)
	:
	NavigationPage(title, title)
{
	fContent = new BGroupView(B_VERTICAL, B_USE_DEFAULT_SPACING);
	fContent->GroupLayout()->SetInsets(B_USE_WINDOW_INSETS);
	fContent->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	fScroll = new ScrollView("scroll", fContent);
	GroupLayout()->AddView(fScroll, 1);
}


void
DemoPage::AttachedToWindow()
{
	if (!fGlued) {
		// whatever height is left goes below the controls
		fContent->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue(), 100);
		fGlued = true;
	}
	NavigationPage::AttachedToWindow();
	TargetAll(this, this);
}


void
DemoPage::MessageReceived(BMessage* message)
{
	if (Handle(message))
		return;
	if (message->what == kLog || message->what == kStatus) {
		if (Window() != NULL)
			Window()->PostMessage(message);
		return;
	}
	NavigationPage::MessageReceived(message);
}


void
DemoPage::AddSection(const char* title)
{
	fContent->GroupLayout()->AddView(new BMobileKit::Detail::SectionHeading(title));
}


BTextView*
DemoPage::AddNote(const char* text)
{
	BTextView* note = new BTextView("note");
	note->SetText(text);
	note->MakeEditable(false);
	note->MakeSelectable(false);
	note->SetWordWrap(true);
	note->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	rgb_color color = tint_color(ui_color(B_PANEL_TEXT_COLOR),
		ui_color(B_PANEL_BACKGROUND_COLOR).IsDark()
			? B_DARKEN_2_TINT : B_LIGHTEN_1_TINT);
	note->SetFontAndColor(be_plain_font, B_FONT_ALL, &color);
	note->SetInsets(0, 0, 0, 0);
	fContent->GroupLayout()->AddView(note);
	return note;
}


void
DemoPage::AddRow(const char* label, BView* view)
{
	BGroupView* row = new BGroupView(B_HORIZONTAL, B_USE_DEFAULT_SPACING);
	BStringView* name = new BStringView("label", label);
	name->SetExplicitMinSize(BSize(be_plain_font->Size() * 8, B_SIZE_UNSET));
	row->GroupLayout()->AddView(name, 0);
	row->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
	row->GroupLayout()->AddView(view, 0);
	fContent->GroupLayout()->AddView(row);
}


void
DemoPage::AddView(BView* view)
{
	fContent->GroupLayout()->AddView(view);
}


void
DemoPage::Status(const char* format, ...)
{
	char text[512];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	BMessage message(kStatus);
	message.AddString("text", text);
	if (Window() != NULL)
		Window()->PostMessage(&message);
}


// #pragma mark - MenuPage


// The first page of a tab: the demos as a table.
class MenuPage : public NavigationPage {
public:
	MenuPage(const char* title, int32 tab, const std::vector<Demo>& demos)
		:
		NavigationPage(title, title)
	{
		fTable = new TableView("demos");
		for (size_t i = 0; i < demos.size(); i++) {
			BMessage* open = new BMessage(kOpenDemo);
			open->AddInt32("tab", tab);
			open->AddInt32("demo", i);
			TableRow* row = new TableRow(demos[i].title, demos[i].detail,
				open);
			row->SetGlyph(demos[i].glyph);
			row->SetAccessory(B_ROW_CHEVRON);
			fTable->AddItem(row);
		}
		GroupLayout()->AddView(Scroll("demos scroll", fTable), 1);
	}

private:
	TableView* fTable;
};


// #pragma mark - PlaygroundWindow


class PlaygroundWindow : public BWindow {
public:
	PlaygroundWindow()
		:
		BWindow(BRect(80, 60, 80 + 460, 60 + 800), "Mobile Playground",
			B_TITLED_WINDOW, B_ASYNCHRONOUS_CONTROLS | B_QUIT_ON_WINDOW_CLOSE
				| B_AUTO_UPDATE_SIZE_LIMITS)
	{
		fStrip = new BStringView("events", "Touch a control: what it sends "
			"shows here.");
		fStrip->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fStrip->SetTruncation(B_TRUNCATE_END);
		BFont font(be_fixed_font);
		font.SetSize(ceilf(be_plain_font->Size() * 0.9f));
		fStrip->SetFont(&font);

		AddDemos(0, "Controls", B_GLYPH_SETTINGS, AddControlDemos);
		AddDemos(1, "Lists", B_GLYPH_LIST, AddListDemos);
		AddDemos(2, "Navigation", B_GLYPH_LAYERS, AddNavigationDemos);
		AddDemos(3, "Input", B_GLYPH_KEYBOARD, AddInputDemos);
		AddDemos(4, "System", B_GLYPH_INFO, AddSystemDemos);

		fTabs = new TabbedView("tabs");
		for (size_t i = 0; i < fControllers.size(); i++)
			fTabs->AddTab(fControllers[i], fTabNames[i], fTabGlyphs[i]);

		BGroupView* strip = new BGroupView(B_HORIZONTAL);
		strip->GroupLayout()->SetInsets(B_USE_HALF_ITEM_INSETS, 2,
			B_USE_HALF_ITEM_INSETS, 2);
		strip->GroupLayout()->AddView(fStrip);

		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.Add(strip)
			.Add(fTabs, 1);

		PrepareWindow(this, [this](bool mobile) {
			fMobile = mobile;
		});
		WatchIdiom(this);
	}

	TabbedView* Tabs() const { return fTabs; }

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kOpenDemo:
			{
				int32 tab = message->GetInt32("tab", 0);
				int32 index = message->GetInt32("demo", 0);
				if (tab < 0 || tab >= (int32)fDemos.size()
					|| index < 0 || index >= (int32)fDemos[tab].size())
					return;
				NavigationPage* page = fDemos[tab][index].make();
				if (page != NULL)
					fControllers[tab]->Push(page, true);
				return;
			}
			case kLog:
				_Describe(message);
				return;
			case kStatus:
				fStrip->SetText(message->GetString("text", ""));
				return;
			case B_MOBILE_IDIOM_CHANGED:
			{
				static const char* names[] = { "phone", "tablet", "desktop" };
				int32 idiom = message->GetInt32("idiom", 0);
				BString text;
				text.SetToFormat("Idiom: %s (%s)", names[idiom % 3],
					fMobile ? "touch layout" : "desktop layout");
				fStrip->SetText(text.String());
				return;
			}
		}
		BWindow::MessageReceived(message);
	}

private:
	void AddDemos(int32 tab, const char* name, Glyph glyph,
		void (*add)(std::vector<Demo>&))
	{
		std::vector<Demo> demos;
		add(demos);
		fDemos.push_back(demos);
		fTabNames.push_back(name);
		fTabGlyphs.push_back(glyph);
		fControllers.push_back(new NavigationController(name,
			new MenuPage(name, tab, demos)));
	}

	void _Describe(BMessage* message)
	{
		BString text = message->GetString("name", "?");
		text << ":";
		char* name;
		type_code type;
		int32 count;
		for (int32 i = 0; message->GetInfo(B_ANY_TYPE, i, &name, &type,
				&count) == B_OK; i++) {
			BString field(name);
			if (field == "name" || field == "when" || field == "source"
				|| field == "be:sender")
				continue;
			text << " " << field << "=";
			switch (type) {
				case B_INT32_TYPE:
					text << message->GetInt32(name, 0);
					break;
				case B_INT64_TYPE:
					text << message->GetInt64(name, 0);
					break;
				case B_FLOAT_TYPE:
					text.SetToFormat("%s%.2f", text.String(),
						message->GetFloat(name, 0));
					break;
				case B_BOOL_TYPE:
					text << (message->GetBool(name, false) ? "true" : "false");
					break;
				case B_STRING_TYPE:
					text << "\"" << message->GetString(name, "") << "\"";
					break;
				default:
					text << "…";
					break;
			}
		}
		fStrip->SetText(text.String());
	}

	BStringView* fStrip;
	TabbedView* fTabs;
	std::vector<std::vector<Demo> > fDemos;
	std::vector<const char*> fTabNames;
	std::vector<Glyph> fTabGlyphs;
	std::vector<NavigationController*> fControllers;
	bool fMobile = false;
};


// #pragma mark - App


class PlaygroundApp : public BApplication {
public:
	PlaygroundApp() : BApplication(kSignature) {}

	virtual void ReadyToRun()
	{
		(new PlaygroundWindow())->Show();
	}
};


int
main(int argc, char** argv)
{
	PlaygroundApp app;
	if (argc >= 2 && strcmp(argv[1], "--visual-test") == 0)
		return RunVisualMatrix(argc >= 3 ? argv[2] : NULL);
	app.Run();
	return 0;
}
