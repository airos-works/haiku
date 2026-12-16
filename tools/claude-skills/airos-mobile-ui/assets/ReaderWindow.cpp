/*
 * Minimal dual-presentation window: a desktop layout and a Mobile Kit touch
 * layout over one model, switched by MobileShell. Follows idiom changes
 * (phone stack, tablet split) and keeps the selection by identity.
 *
 * Build (air/OS SDK):
 *   . /data1/airos/sdk/x86_64/env.sh
 *   ${CROSS}g++ --sysroot=$SYSROOT -specs=$UNWIND_SPECS -std=c++17 -Wall \
 *       ReaderWindow.cpp -o Reader -lbe
 *   $TOOLS/rc/rc -o Reader.rsrc Reader.rdef && $TOOLS/xres -o Reader Reader.rsrc
 *
 * Reader.rdef:
 *   resource app_signature "application/x-vnd.example-Reader";
 *   resource(1, "Mobile Kit") #'MOBV' $"01";
 *
 * Distributed under the terms of the MIT License.
 */

#include <MobileKit.h>

#include <Application.h>
#include <ListView.h>
#include <ScrollView.h>
#include <StringItem.h>
#include <TextView.h>

#include <memory>
#include <vector>


struct Article {
	int32		id;
	BString		title;
	BString		body;
};


class ReaderWindow : public BWindow {
public:
	ReaderWindow()
		:
		BWindow(BRect(100, 100, 700, 560), "Reader", B_TITLED_WINDOW,
			B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS),
		fSelectedId(-1),
		fUnread(false)
	{
		using namespace BMobileKit;
		fArticles = {
			{ 1, "Welcome", "Tap an article to read it." },
			{ 2, "Release notes", "What changed in this version." },
			{ 3, "Tips", "Swipe from the edge to go back." }
		};

		// Desktop: list beside the text, a check box, native controls.
		fList = new BListView("articles");
		fList->SetSelectionMessage(new BMessage(kSelectDesktop));
		for (const Article& article : fArticles)
			fList->AddItem(new BStringItem(article.title));
		// Body text that wraps: a read-only BTextView. A BStringView here
		// would cap the row's height (and, with B_AUTO_UPDATE_SIZE_LIMITS,
		// the window's) at one line.
		fText = new BTextView("text");
		fText->MakeEditable(false);
		fText->SetWordWrap(true);
		fText->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		// Read-only text has height-for-width: its maximum height is its
		// text, and a view centers vertically by default. Pin it to the top.
		fText->SetExplicitAlignment(
			BAlignment(B_ALIGN_USE_FULL_WIDTH, B_ALIGN_TOP));
		fDesktopUnread = new BCheckBox("desktop unread", "Unread only",
			new BMessage(kUnread));

		BGroupView* desktop = new BGroupView(B_VERTICAL);
		BLayoutBuilder::Group<>(desktop)
			.SetInsets(B_USE_WINDOW_INSETS)
			.AddGroup(B_HORIZONTAL)
				.Add(new BScrollView("scroll", fList, 0, false, true), 1)
				.Add(fText, 2)
			.End()
			// A check box's maximum width is its preferred width; alone in
			// a vertical group it would cap the group (and the window).
			.AddGroup(B_HORIZONTAL)
				.Add(fDesktopUnread)
				.AddGlue()
			.End();

		// Touch: a table on a navigation page; a split on a tablet.
		fTable = new TableView("touch articles");
		for (const Article& article : fArticles) {
			TableRow* row = new TableRow(article.title, NULL,
				new BMessage(kSelectTouch));
			row->SetAccessory(B_ROW_CHEVRON);
			fTable->AddItem(row);
		}
		fTouchUnread = new Switch("touch unread", new BMessage(kUnread));
		NavigationPage* listPage = new NavigationPage("articles page",
			"Articles");
		listPage->GroupLayout()->AddView(Scroll("table scroll", fTable));
		listPage->SetRightItem(fTouchUnread);

		fNavigation = new NavigationController("reader", listPage);
		fTouchRoot = new BGroupView(B_VERTICAL, 0);
		fTouchRoot->GroupLayout()->AddView(fNavigation);

		fMode.reset(new TouchPresentation(this, desktop, fTouchRoot));
		BLayoutBuilder::Group<>(this, B_VERTICAL, 0).Add(desktop);
		PrepareWindow(this, [this](bool mobile) { _SetMobile(mobile); });
		WatchIdiom(this);
	}

	virtual ~ReaderWindow()
	{
		// The window owns the attached tree; delete the detached one.
		delete (fMode->IsMobile() ? fMode->DesktopRoot()
			: fMode->TouchRoot());
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case BMobileKit::B_MOBILE_VIEW_CHANGED:
				_SetMobile(message->GetBool("mobile", false));
				return;

			case BMobileKit::B_MOBILE_IDIOM_CHANGED:
				// Phone: list, then detail pushed. Tablet: the same stack
				// here; a SplitView would show both (see the catalog).
				return;

			case kSelectDesktop:
				_Select(fList->CurrentSelection(), false);
				return;

			case kSelectTouch:
				_Select(message->GetInt32("index", -1), true);
				return;

			case kUnread:
				// One model, both presentations mirror it.
				fUnread = message->GetInt32("be:value", 0) != 0;
				fDesktopUnread->SetValue(fUnread);
				fTouchUnread->SetValue(fUnread);
				return;

			default:
				BWindow::MessageReceived(message);
		}
	}

private:
	enum {
		kUnread = 'rUnr',
		kSelectDesktop = 'rSlD',
		kSelectTouch = 'rSlT'
	};

	void _SetMobile(bool mobile)
	{
		if (mobile == fMode->IsMobile())
			return;
		(*fMode)(mobile);
		// Carry the selection across by identity.
		int32 index = _IndexOf(fSelectedId);
		if (mobile) {
			fNavigation->PopToRoot(false);
			if (index >= 0)
				_ShowDetail(index, false);
		} else if (index >= 0) {
			fList->Select(index);
		}
	}

	void _Select(int32 index, bool touch)
	{
		if (index < 0 || index >= (int32)fArticles.size())
			return;
		fSelectedId = fArticles[index].id;
		fText->SetText(fArticles[index].body);
		if (touch)
			_ShowDetail(index, true);
	}

	void _ShowDetail(int32 index, bool animated)
	{
		using namespace BMobileKit;
		// The controller owns pushed pages and deletes them when they are
		// popped: build a fresh page for each push, keep no pointer to it.
		if (fNavigation->CountPages() > 1)
			fNavigation->PopToRoot(false);
		NavigationPage* page = new NavigationPage("article page",
			fArticles[index].title);
		BTextView* text = new BTextView("detail text");
		text->SetText(fArticles[index].body);
		text->MakeEditable(false);
		text->SetWordWrap(true);
		text->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		text->SetExplicitAlignment(
			BAlignment(B_ALIGN_USE_FULL_WIDTH, B_ALIGN_TOP));
		page->GroupLayout()->SetInsets(Metrics::Space(2));
		page->GroupLayout()->AddView(text);
		fNavigation->Push(page, animated);
	}

	int32 _IndexOf(int32 id) const
	{
		for (size_t i = 0; i < fArticles.size(); i++) {
			if (fArticles[i].id == id)
				return (int32)i;
		}
		return -1;
	}

private:
	std::vector<Article>	fArticles;
	int32					fSelectedId;
	bool					fUnread;

	BListView*				fList;
	BTextView*				fText;
	BCheckBox*				fDesktopUnread;

	BMobileKit::TableView*	fTable;
	BMobileKit::Switch*		fTouchUnread;
	BMobileKit::NavigationController* fNavigation;
	BGroupView*				fTouchRoot;
	std::unique_ptr<BMobileKit::TouchPresentation> fMode;
};


int
main()
{
	BApplication app("application/x-vnd.example-Reader");
	(new ReaderWindow())->Show();
	app.Run();
	return 0;
}
