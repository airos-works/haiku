/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


#include "Playground.h"


class FiltersPage : public DemoPage {
public:
	FiltersPage()
		:
		DemoPage("Filters")
	{
		AddSection("Show");
		Checkbox* unread = new Checkbox("unread", "Unread only", Log("Unread"));
		unread->SetValue(1);
		AddView(unread);
		AddView(new Checkbox("attachments", "With attachments", Log("Attachments")));
		AddSection("Order");
		RadioGroup* sort = new RadioGroup("sort", Log("Sort order"));
		sort->AddOption("Newest first");
		sort->AddOption("Oldest first");
		sort->AddOption("By sender");
		sort->SetValue(0);
		AddView(sort);
		AddSection("Size in MB");
		RangeSlider* range = new RangeSlider("size", new BMessage('rAng'));
		range->SetRange(15, 75);
		AddView(range);
		AddNote("Use Space to switch handles and the arrow keys to adjust.");
		BGroupView* chips = new BGroupView(B_HORIZONTAL, Metrics::Space());
		fWork = new Chip("work", "Work", new BMessage('cHip'), true);
		fWork->SetValue(1);
		chips->GroupLayout()->AddView(fWork);
		chips->GroupLayout()->AddView(new Chip("family", "Family", Log("Family")));
		AddView(chips);
		AddView(new ExpansionPanel("More filters",
			new Checkbox("flagged", "Flagged only", Log("Flagged"))));
	}

	virtual bool Handle(BMessage* message)
	{
		switch (message->what) {
			case 'rAng':
				Status("%d to %d MB", (int)message->GetInt32("lower", 0),
					(int)message->GetInt32("upper", 0));
				return true;
			case 'cHip':
				if (message->GetBool("remove", false)) {
					fWork->Hide();
					ShowToast(Window(), "Work filter removed", BMessenger(this), BMessage('uHip'));
				} else
					Status("Work filter %s", fWork->Value() ? "on" : "off");
				return true;
			case 'uHip':
				if (fWork->IsHidden(fWork))
					fWork->Show();
				return true;
		}
		return false;
	}

private:
	Chip* fWork;
};


// Keep the resting edge aligned with the page when the display scale
// changes. The two windows have separate loopers, so request scrolling
// asynchronously and measure the actual empty state on the page thread.
class FolderSheet : public BottomSheet {
public:
	FolderSheet(BView* page, BView* body, const std::vector<float>& anchors)
		:
		BottomSheet(page->Window(), "Folders", body),
		fPage(page),
		fAnchors(anchors),
		fHeight(page->Window()->Frame().Height())
	{
		_UpdateHeight();
	}

	virtual void MessageReceived(BMessage* message)
	{
		BRect frame;
		if (message->what == B_REPLY && message->FindRect("result", &frame) == B_OK
			&& frame.IsValid() && frame.Height() != fHeight) {
			fHeight = frame.Height();
			_UpdateHeight();
			BottomSheet::MessageReceived(message);
			BMessage align('bFit');
			align.SetFloat("height", CollapsedHeight());
			fPage.SendMessage(&align);
			return;
		}
		BottomSheet::MessageReceived(message);
	}

private:
	void _UpdateHeight()
	{
		// Scroll past whole banners until the drawer can fit the header,
		// instructions and a couple of rows. Keep Compose on screen.
		float height = 0;
		for (float anchor : fAnchors) {
			height = fHeight - anchor;
			if (height >= 5 * TargetSize())
				break;
		}
		SetCollapsedHeight(fmaxf(1, height));
	}

	BMessenger fPage;
	std::vector<float> fAnchors;
	float fHeight;
};


class FeedbackPage : public DemoPage {
public:
	FeedbackPage()
		:
		DemoPage("Feedback")
	{
		AddView(new InlineBanner("Sync is paused on mobile data."));
		AddView(new InlineBanner("All changes saved.", B_TONE_SUCCESS));
		AddView(new InlineBanner("Storage is almost full.", B_TONE_WARNING));
		AddView(new InlineBanner("Couldn’t refresh messages.", B_TONE_ERROR,
			new MetalButton("retry", "Retry", Log("Retry"))));
		fEmpty = new EmptyState(B_GLYPH_MAIL, "No messages",
			"New messages will appear here.",
			new MetalButton("compose", "Compose", Log("Compose"),
				B_PILL_BUTTON, B_GLYPH_COMPOSE));
		AddView(fEmpty);
		AddSection("Loading");
		AddView(new SkeletonView(2));
		AddView(new MetalButton("sheet", "Show drawer", new BMessage('bShw')));
		fHold = new MetalButton("hold", "Hold for actions", Log("Short tap"));
		AddView(fHold);
	}

	virtual void AttachedToWindow()
	{
		DemoPage::AttachedToWindow();
		if (fMenu == NULL) {
			fMenu = new ContextMenu("Message", BMessenger(this));
			fMenu->AddAction("Reply", BMessage('repl'));
			fMenu->AddAction("Forward", BMessage('fwdM'));
			fHold->AddFilter(fMenu);
		}
	}

	virtual bool Handle(BMessage* message)
	{
		switch (message->what) {
			case 'bShw':
			{
				BGroupView* body = new BGroupView(B_VERTICAL, Metrics::Space());
				body->GroupLayout()->SetInsets(Metrics::Space(2));
				body->GroupLayout()->AddView(new InlineBanner(
					"Drag the handle up for more options or down to close."));
				const char* labels[] = { "Inbox", "Sent", "Drafts", "Archive", "Starred",
					"Personal", "Travel", "Work", "Receipts", "Family" };
				for (const char* label : labels)
					body->GroupLayout()->AddView(new Checkbox(label, label, NULL));
				float anchor = Window()->Frame().Height() - _Room()
					+ Scroller()->ScrollOffset().y;
				BGroupLayout* layout = Content()->GroupLayout();
				float first = layout->ItemAt(0)->Frame().top;
				std::vector<float> anchors;
				for (int32 i = 0; i < layout->CountItems(); i++) {
					BLayoutItem* item = layout->ItemAt(i);
					anchors.push_back(anchor - (item->Frame().top - first));
					if (item->View() == fEmpty)
						break;
				}
				FolderSheet* sheet = new FolderSheet(this, body, anchors);
				_Align(sheet->CollapsedHeight());
				sheet->Open();
				return true;
			}
			case 'bFit':
				_Align(message->GetFloat("height", 0));
				return true;
			case 'repl':
			case 'fwdM':
				Status("%s", message->what == 'repl' ? "Reply" : "Forward");
				return true;
		}
		return false;
	}

private:
	float _Room() const
	{
		return Window()->Frame().bottom - fEmpty->ConvertToScreen(fEmpty->Bounds()).bottom - 1;
	}

	void _Align(float height)
	{
		BPoint offset = Scroller()->ScrollOffset();
		offset.y += height - _Room();
		Scroller()->ScrollTo(offset);
	}

	EmptyState* fEmpty;
	MetalButton* fHold;
	ContextMenu* fMenu = NULL;
};


class SwipePage : public NavigationPage {
public:
	SwipePage()
		:
		NavigationPage("swipes", "Swipe actions")
	{
		fList = new TableView("messages");
		GroupLayout()->AddView(new InlineBanner(
			"Swipe to reveal actions. Swipe fully left to dismiss, or tap to archive."));
		GroupLayout()->AddView(Scroll("messages scroll", fList), 1);
		fList->SetEmptyText("All caught up");
		_Refresh();
	}

	virtual void AttachedToWindow()
	{
		NavigationPage::AttachedToWindow();
		fList->SetTarget(this);
	}

	virtual void MessageReceived(BMessage* message)
	{
		int32 id = message->GetInt32("id", -1);
		if (id < 0 || id >= kCount)
			return NavigationPage::MessageReceived(message);
		switch (message->what) {
			case 'favr':
				fStar[id] = !fStar[id];
				break;
			case 'undo':
				fHidden[id] = false;
				break;
			case 'arch':
			case 'delM':
			{
				fHidden[id] = true;
				BMessage undo('undo');
				undo.SetInt32("id", id);
				ShowToast(Window(), message->what == 'arch' ? "Message archived"
					: "Message deleted", BMessenger(this), undo);
				break;
			}
			default:
				return NavigationPage::MessageReceived(message);
		}
		_Refresh();
	}

private:
	BMessage* _Event(uint32 what, int32 id)
	{
		BMessage* event = new BMessage(what);
		event->SetInt32("id", id);
		return event;
	}

	void _Refresh()
	{
		static const char* const titles[] = { "Weekend plans", "Your tickets",
			"Studio notes", "New photos", "Shared album", "Travel update" };
		fList->RemoveRows();
		for (int32 i = 0; i < kCount; i++) {
			if (fHidden[i])
				continue;
			TableRow* row = new TableRow(titles[i], NULL, _Event('arch', i));
			row->SetGlyph(fStar[i] ? B_GLYPH_STAR : B_GLYPH_MAIL);
			row->SetBadge(i % 2 ? "New" : "2", (Tone)(1 + i % 4));
			row->SetDeleteMessage(_Event('delM', i));
			row->SetSwipeToDismiss(true);
			row->AddArchiveAction("Archive", _Event('arch', i));
			row->AddFavouriteAction(fStar[i] ? "Unstar" : "Star", _Event('favr', i));
			fList->AddItem(row);
		}
	}

	static const int32 kCount = 6;
	TableView* fList;
	bool fHidden[kCount] = {};
	bool fStar[kCount] = {};
};


void
AddInteractionDemos(std::vector<Demo>& demos)
{
	demos.push_back({ "Filters", "Choices, ranges and chips", B_GLYPH_FILTER,
		[]() -> NavigationPage* { return new FiltersPage; } });
	demos.push_back({ "Feedback", "Banners, drawers and menus", B_GLYPH_INFO,
		[]() -> NavigationPage* { return new FeedbackPage; } });
	demos.push_back({ "Swipe actions", "Archive, star, delete and undo", B_GLYPH_MAIL,
		[]() -> NavigationPage* { return new SwipePage; } });
}
