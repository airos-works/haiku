/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	The touch layout of Media under air/OS Mobile (see MobileKit.h):
	the sidebar's pages as a list, each opening the page the desktop shows,
	with its device choices and the add-ons' settings. The window's page
	holder moves into the page on top, so the panel's own code keeps
	showing and updating its pages.
*/


#include "MediaWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <GroupView.h>
#include <MobileKit.h>

#include "MediaMessages.h"
#include "Sidebar.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Media mobile"


using namespace BMobileKit::Settings;


static const char* kSlotName = "media page slot";


namespace {

//! Where the page holder goes while its page is on top.
class PageSlot : public BGroupView {
public:
	PageSlot(BView* holder, std::function<void()> release)
		:
		BGroupView(kSlotName, B_VERTICAL, 0),
		fHolder(holder),
		fRelease(release)
	{
		SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));
	}

	virtual ~PageSlot()
	{
		// the desktop layout keeps the holder until another page takes it
		if (fHolder->Parent() == this)
			fRelease();
	}

private:
	BView*					fHolder;
	std::function<void()>	fRelease;
};

}	// namespace


void
MediaWindow::PrepareMobile()
{
	BMobileKit::PrepareWindow(this, [this](bool mobile) {
		_SetMobileView(mobile);
	});
}


void
MediaWindow::_SetMobileView(bool mobile)
{
	if (mobile) {
		if (fNavigator == NULL) {
			fNavigator = new FormNavigator(B_TRANSLATE_SYSTEM_NAME("Media"),
				[this]() { return _MobileRoot(); });
		}
		fMobileMode.Enter(this, fNavigator);
		fNavigator->Reset();
	} else {
		_MobileRelease();
		fMobileMode.Leave();
	}
}


FormPage*
MediaWindow::_MobileRoot()
{
	return new FormPage(B_TRANSLATE_SYSTEM_NAME("Media"),
		[this](FormPage* page) {
		if (fPageKey == kServerPageKey && fRestartThread < 0) {
			page->AddSection();
			page->AddText(B_TRANSLATE("Sound and video need the media "
				"services. Start them to use and set up your devices."));
			page->AddRow(B_TRANSLATE("Start media services"),
				[this]() { PostMessage(kMsgStartServices); });
			page->AddSpace();
			return;
		}

		for (int32 i = 0; i < fSidebar->CountItems(); i++) {
			SidebarItem* item
				= dynamic_cast<SidebarItem*>(fSidebar->ItemAt(i));
			if (item == NULL)
				continue;
			if (item->IsHeading()) {
				page->AddSection(item->Title().String());
				continue;
			}
			BString key(item->Key());
			BString title(item->Title());
			page->AddLink(title.String(),
				[this, key, title]() { return _MobilePage(key, title); },
				[this, key]() {
					// the sidebar's items are made again on each change
					for (int32 i = 0; i < fSidebar->CountItems(); i++) {
						SidebarItem* item
							= dynamic_cast<SidebarItem*>(fSidebar->ItemAt(i));
						if (item != NULL && item->Key() == key)
							return item->Subtitle();
					}
					return BString();
				});
		}

		page->AddSection();
		page->AddButton(fRestartButton->Label(), [this, page]() {
			PostMessage(kMsgRestartServices);
			// the page holder shows how far the restart is
			fNavigator->Open(page, [this]() {
				return _MobilePage("", B_TRANSLATE("Media services"));
			});
		}, [this]() { return fRestartButton->IsEnabled(); });
		page->AddText(B_TRANSLATE("Restarting the media services can help "
			"when sound or video stopped working."));
		page->AddSpace();
	});
}


//! A sidebar page; an empty key shows whatever the holder shows.
FormPage*
MediaWindow::_MobilePage(const BString& key, const BString& title)
{
	FormPage* page = new FormPage(title.String(), [this](FormPage* page) {
		page->AddFill(new PageSlot(fPageHolder,
			[this]() { _MobileRelease(); }));
	});
	page->SetShownHook([this, page, key]() { _MobileClaim(page, key); });
	return page;
}


//! A page's link to another page (a device's settings) pushes that one.
void
MediaWindow::_MobileOpen(const char* key)
{
	BString title(key);
	for (int32 i = 0; i < fSidebar->CountItems(); i++) {
		SidebarItem* item = dynamic_cast<SidebarItem*>(fSidebar->ItemAt(i));
		if (item != NULL && item->Key() == key)
			title = item->Title();
	}
	BString pageKey(key);
	fNavigator->Open(fNavigator->TopPage(),
		[this, pageKey, title]() { return _MobilePage(pageKey, title); });
}


//! The page on top takes the page holder and shows its own page in it.
void
MediaWindow::_MobileClaim(FormPage* page, const BString& key)
{
	BGroupView* slot = dynamic_cast<BGroupView*>(page->FindView(kSlotName));
	if (slot == NULL)
		return;
	if (fPageHolder->Parent() != slot) {
		fPageHolder->RemoveSelf();
		slot->GroupLayout()->AddView(fPageHolder);
	}
	if (!key.IsEmpty() && fRestartThread < 0 && fPageKey != kServerPageKey) {
		fPendingKey = "";
		_ShowPage(key.String());
	}
}


void
MediaWindow::_MobileRelease()
{
	if (fPageHolder->Parent() == fDesktopSlot)
		return;
	fPageHolder->RemoveSelf();
	fDesktopSlot->GroupLayout()->AddView(fPageHolder);
}


//! The sidebar changed: new rows when pages came or went, else new details.
void
MediaWindow::_MobileSidebarChanged()
{
	if (fNavigator == NULL || !fMobileMode.IsMobile())
		return;
	BString keys(fPageKey == kServerPageKey ? "server" : "");
	for (int32 i = 0; i < fSidebar->CountItems(); i++) {
		SidebarItem* item = dynamic_cast<SidebarItem*>(fSidebar->ItemAt(i));
		if (item != NULL)
			keys << "\n" << item->Key();
	}
	// after the message that changed the sidebar is done with the page
	if (keys != fMobileKeys) {
		fMobileKeys = keys;
		fNavigator->RebuildSoon();
	} else
		fNavigator->RefreshSoon();
}
