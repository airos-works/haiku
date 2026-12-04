/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


#include "Playground.h"

#include <LayoutBuilder.h>
#include <ListView.h>
#include <StringView.h>


// #pragma mark - Push and pop


class DepthPage : public DemoPage {
public:
	DepthPage(int32 depth)
		:
		DemoPage(_Title(depth)),
		fDepth(depth)
	{
		if (depth == 1) {
			AddNote("Push pages and go back with the Back button (it carries "
				"the title of the page below; long titles say Back), Escape "
				"or Command-[. Pages slide in and out. Pop to root and Replace "
				"work on the whole stack. The strip lists the appearance "
				"hooks.");
		}
		BString text;
		text.SetToFormat("This is page %" B_PRId32 " of the stack.", depth);
		AddView(new BStringView("depth", text.String()));
		BGroupView* buttons = new BGroupView(B_VERTICAL);
		BLayoutBuilder::Group<>(buttons->GroupLayout())
			.Add(new MetalButton("push", "Push a page", new BMessage('dpPs'),
				B_PILL_BUTTON, B_GLYPH_ARROW_FORWARD))
			.Add(new MetalButton("long", "Push a page with a long title",
				new BMessage('dpLg'), B_PILL_BUTTON))
			.Add(new MetalButton("root", "Pop to root", new BMessage('dpRt'),
				B_PILL_BUTTON))
			.Add(new MetalButton("replace", "Replace the pages below this one",
				new BMessage('dpRp'), B_PILL_BUTTON));
		AddView(buttons);
		if (depth % 2 == 0) {
			MetalButton* info = new MetalButton("info", NULL, Log("Info"),
				B_PLAIN_BUTTON, B_GLYPH_INFO);
			SetRightItem(info);
		}
	}

	virtual void AttachedToWindow()
	{
		DemoPage::AttachedToWindow();
		if (BInvoker* item = dynamic_cast<BInvoker*>(RightItem()))
			item->SetTarget(this);
	}

	virtual void DidAppear(bool animated)
	{
		Status("%s: DidAppear(%s)", Title(), animated ? "animated" : "at once");
	}

	virtual void WillDisappear(bool animated)
	{
		Status("%s: WillDisappear", Title());
	}

	virtual bool Handle(BMessage* message)
	{
		NavigationController* controller = Controller();
		if (controller == NULL)
			return false;
		switch (message->what) {
			case 'dpPs':
				controller->Push(new DepthPage(fDepth + 1));
				return true;
			case 'dpLg':
			{
				DepthPage* page = new DepthPage(fDepth + 1);
				page->SetTitle("A page with a very long title indeed");
				controller->Push(page);
				return true;
			}
			case 'dpRt':
				controller->PopToRoot();
				return true;
			case 'dpRp':
			{
				// new pages under this one; the menu stays at the bottom
				std::vector<BView*> stack;
				stack.push_back(controller->PageAt(0));
				for (int32 i = 1; i <= 3; i++) {
					DepthPage* page = new DepthPage(i);
					page->SetTitle(_Title(i * 10).String());
					stack.push_back(page);
				}
				stack.push_back(this);
				controller->SetPages(stack);
				return true;
			}
		}
		return false;
	}

private:
	static BString _Title(int32 depth)
	{
		BString title;
		title.SetToFormat("Level %" B_PRId32, depth);
		return title;
	}

	int32 fDepth;
};


// #pragma mark - Split view


class DemoSplit : public SplitView {
public:
	DemoSplit(BView* master, BView* detail)
		: SplitView("split", master, detail) {}

protected:
	virtual void CollapsedChanged(bool collapsed)
	{
		BMessage message(kStatus);
		message.AddString("text", collapsed
			? "Split view collapsed: one column (phone width)"
			: "Split view: list beside detail (tablet width)");
		if (Window() != NULL)
			Window()->PostMessage(&message);
	}
};


class SplitPage : public NavigationPage {
public:
	SplitPage()
		:
		NavigationPage("Split view", "Split view")
	{
		fList = new BListView("mailboxes");
		const char* names[] = { "Inbox", "Drafts", "Sent", "Junk", "Trash",
			"Archive" };
		for (const char* name : names)
			fList->AddItem(new ListItem(name));
		fList->SetSelectionMessage(new BMessage('spSl'));
		fDetail = new BStringView("detail", "Choose a mailbox");
		fDetail->SetAlignment(B_ALIGN_CENTER);
		BGroupView* detail = new BGroupView(B_VERTICAL);
		detail->GroupLayout()->SetInsets(B_USE_WINDOW_INSETS);
		BLayoutBuilder::Group<>(detail->GroupLayout())
			.AddGlue()
			.Add(fDetail)
			.Add(new MetalButton("back", "Back to the list",
				new BMessage('spBk'), B_PILL_BUTTON))
			.AddGlue();
		fSplit = new DemoSplit(Scroll("list", fList), detail);
		GroupLayout()->AddView(fSplit, 1);
	}

	virtual void AttachedToWindow()
	{
		NavigationPage::AttachedToWindow();
		fList->SetTarget(this);
		TargetAll(this, this);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case 'spSl':
			{
				ListItem* item = dynamic_cast<ListItem*>(
					fList->ItemAt(fList->CurrentSelection()));
				if (item == NULL)
					return;
				BString text;
				text << item->Text() << ": 3 messages";
				fDetail->SetText(text.String());
				fSplit->ShowDetail(true);
				return;
			}
			case 'spBk':
				fSplit->ShowDetail(false);
				fList->DeselectAll();
				return;
		}
		NavigationPage::MessageReceived(message);
	}

private:
	BListView* fList;
	BStringView* fDetail;
	SplitView* fSplit;
};


// #pragma mark - Modal pages


class FormPage : public DemoPage {
public:
	FormPage()
		:
		DemoPage("New event")
	{
		AddNote("A modal page: it slid up over the window and blocks it. "
			"Cancel and Done close it; Push goes deeper inside it.");
		AddRow("All day", new Switch("all day", Log("All day")));
		AddRow("Alert", new Stepper("alert", Log("Alert minutes"), 0, 60, 15,
			5));
		AddView(new MetalButton("push", "Push a page inside",
			new BMessage('fmPs'), B_PILL_BUTTON));
		SetLeftItem(new MetalButton("cancel", "Cancel", new BMessage('fmCn')));
		MetalButton* done = new MetalButton("done", "Done",
			new BMessage('fmDn'));
		done->SetProminent(true);
		SetRightItem(done);
	}

	virtual void AttachedToWindow()
	{
		DemoPage::AttachedToWindow();
		if (BInvoker* item = dynamic_cast<BInvoker*>(LeftItem()))
			item->SetTarget(this);
		if (BInvoker* item = dynamic_cast<BInvoker*>(RightItem()))
			item->SetTarget(this);
	}

	virtual bool Handle(BMessage* message)
	{
		switch (message->what) {
			case 'fmCn':
			case 'fmDn':
				DismissModal(this);
				return true;
			case 'fmPs':
				if (Controller() != NULL)
					Controller()->Push(new DepthPage(2));
				return true;
		}
		return false;
	}
};


class ModalPage : public DemoPage {
public:
	ModalPage()
		:
		DemoPage("Modal pages")
	{
		AddNote("Automatic is full screen at phone width and a form sheet on "
			"a tablet. Modal windows stay out of the task switcher.");
		AddView(new MetalButton("auto", "Automatic", new BMessage('mdAu'),
			B_PILL_BUTTON));
		AddView(new MetalButton("full", "Full screen", new BMessage('mdFs'),
			B_PILL_BUTTON));
		AddView(new MetalButton("form", "Form sheet", new BMessage('mdFm'),
			B_PILL_BUTTON));
		AddView(new MetalButton("page", "Page sheet", new BMessage('mdPg'),
			B_PILL_BUTTON));
	}

	virtual bool Handle(BMessage* message)
	{
		ModalStyle style;
		switch (message->what) {
			case 'mdAu': style = B_MODAL_AUTOMATIC; break;
			case 'mdFs': style = B_MODAL_FULL_SCREEN; break;
			case 'mdFm': style = B_MODAL_FORM_SHEET; break;
			case 'mdPg': style = B_MODAL_PAGE_SHEET; break;
			default:
				return false;
		}
		PresentModal(Window(), new FormPage, style);
		return true;
	}
};


// #pragma mark - Tab badges


class BadgePage : public DemoPage {
public:
	BadgePage()
		:
		DemoPage("Tab badges")
	{
		AddNote("Badges on the tab bar: step the count for the Lists tab, or "
			"put a word on the System tab.");
		AddRow("Lists", new Stepper("count", new BMessage('bgCt'), 0, 120, 0));
		AddRow("System", new Switch("new", new BMessage('bgNw')));
		AddRow("Navigation", new Switch("enabled", new BMessage('bgDs'),
			true));
	}

	virtual bool Handle(BMessage* message)
	{
		TabbedView* tabs = _Tabs();
		if (tabs == NULL)
			return false;
		switch (message->what) {
			case 'bgCt':
			{
				int32 count = message->GetInt32("be:value", 0);
				BString badge;
				if (count > 99)
					badge = "99+";
				else if (count > 0)
					badge << count;
				tabs->SetBadge(1, badge.String());
				return true;
			}
			case 'bgNw':
				tabs->SetBadge(4, message->GetInt32("be:value", 0) ? "New"
					: NULL);
				return true;
			case 'bgDs':
				tabs->TabBar()->SetItemEnabled(3,
					message->GetInt32("be:value", 1) != 0);
				Status("Input tab %s", message->GetInt32("be:value", 1)
					? "enabled" : "disabled");
				return true;
		}
		return false;
	}

private:
	TabbedView* _Tabs()
	{
		for (BView* parent = Parent(); parent != NULL;
				parent = parent->Parent()) {
			if (TabbedView* tabs = dynamic_cast<TabbedView*>(parent))
				return tabs;
		}
		return NULL;
	}
};


// #pragma mark - Skins and tint


class SkinPage : public DemoPage {
public:
	SkinPage()
		:
		DemoPage("Skins and tint")
	{
		AddNote("The materials follow the panel colour, or a window chooses "
			"aluminium or graphite. A tint colours what is on and selected: "
			"switches, sliders, progress, picker bands and the lit tab.");
		SegmentedControl* skins = new SegmentedControl("skin",
			new BMessage('skSk'));
		skins->AddSegment("Panel");
		skins->AddSegment("Aluminium");
		skins->AddSegment("Graphite");
		skins->AddSegment("Custom");
		AddView(skins);
		SegmentedControl* tints = new SegmentedControl("tint",
			new BMessage('skTn'));
		tints->AddSegment("Blue");
		tints->AddSegment("Red");
		tints->AddSegment("Green");
		tints->AddSegment("Purple");
		AddView(tints);
		AddRow("Switch", new Switch("switch", NULL, true));
		TouchSlider* slider = new TouchSlider("slider", NULL, 0, 100, 60);
		AddView(slider);
		ProgressView* progress = new ProgressView("progress");
		progress->SetProgress(0.45f);
		AddView(progress);
	}

	virtual bool Handle(BMessage* message)
	{
		switch (message->what) {
			case 'skSk':
			{
				int32 index = message->GetInt32("index", 0);
				if (index == 3) {
					Skin skin = CurrentSkin();
					skin.barTop = make_color(120, 70, 50);
					skin.barBottom = make_color(70, 36, 24);
					skin.controlTop = make_color(150, 96, 70);
					skin.controlBottom = make_color(98, 56, 38);
					skin.controlText = make_color(255, 240, 220);
					SetWindowSkin(Window(), skin);
				} else {
					SetWindowSkin(Window(), (SkinStyle)index);
				}
				return true;
			}
			case 'skTn':
			{
				static const rgb_color tints[] = {
					{ 0, 0, 0, 0 }, { 214, 48, 40, 255 },
					{ 40, 160, 70, 255 }, { 130, 70, 200, 255 } };
				SetTint(Window(), tints[message->GetInt32("index", 0) % 4]);
				return true;
			}
		}
		return false;
	}
};


// #pragma mark -


static NavigationPage* MakeDepth() { return new DepthPage(1); }
static NavigationPage* MakeSplit() { return new SplitPage; }
static NavigationPage* MakeModal() { return new ModalPage; }
static NavigationPage* MakeBadges() { return new BadgePage; }
static NavigationPage* MakeSkins() { return new SkinPage; }


void
AddNavigationDemos(std::vector<Demo>& demos)
{
	demos.push_back({ "Push and pop", "NavigationController (#308)",
		B_GLYPH_ARROW_FORWARD, MakeDepth });
	demos.push_back({ "Split view", "SplitView and the idiom (#318)",
		B_GLYPH_LAYERS, MakeSplit });
	demos.push_back({ "Modal pages", "PresentModal (#319)", B_GLYPH_PAGES,
		MakeModal });
	demos.push_back({ "Tab badges", "TabbedView, More (#309)", B_GLYPH_STAR,
		MakeBadges });
	demos.push_back({ "Skins and tint", "SetWindowSkin, SetTint (#329)",
		B_GLYPH_BRUSH, MakeSkins });
}
