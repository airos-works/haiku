/*
 * Minimal dual-presentation window. Add the MOBV resource to the app's rdef.
 * Distributed under the terms of the MIT License.
 */

#include <MobileKit.h>

#include <memory>


class ReaderWindow : public BWindow {
public:
	ReaderWindow()
		:
		BWindow(BRect(100, 100, 560, 580), "Reader", B_TITLED_WINDOW,
			B_ASYNCHRONOUS_CONTROLS)
	{
		using namespace BMobileKit;
		fDesktop = new BCheckBox("desktop unread", "Unread only", new BMessage(kUnread));
		BGroupView* desktop = new BGroupView(B_VERTICAL);
		desktop->GroupLayout()->SetInsets(B_USE_WINDOW_INSETS);
		desktop->GroupLayout()->AddView(fDesktop);
		desktop->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		BLayoutBuilder::Group<>(this, B_VERTICAL, 0).Add(desktop);

		NavigationPage* page = new NavigationPage("filters", "Filters");
		fTouch = new Checkbox("touch unread", "Unread only", new BMessage(kUnread));
		page->GroupLayout()->AddView(fTouch);
		page->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		NavigationController* touch = new NavigationController("reader", page);
		fMode.reset(new TouchPresentation(this, desktop, touch));
		PrepareWindow(this, [this](bool mobile) { (*fMode)(mobile); });
		WatchIdiom(this);
	}

	virtual ~ReaderWindow()
	{
		// BWindow owns the attached view tree.
		delete (fMode->IsMobile() ? fMode->DesktopRoot() : fMode->TouchRoot());
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case BMobileKit::B_MOBILE_VIEW_CHANGED:
				(*fMode)(message->GetBool("mobile", false));
				return;
			case kUnread:
				fUnread = message->GetInt32("be:value", 0) != 0;
				fDesktop->SetValue(fUnread);
				fTouch->SetValue(fUnread);
				return;
			default:
				BWindow::MessageReceived(message);
		}
	}

private:
	enum { kUnread = 'rUnr' };
	bool fUnread = false;
	BCheckBox* fDesktop;
	BMobileKit::Checkbox* fTouch;
	std::unique_ptr<BMobileKit::TouchPresentation> fMode;
};
