/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */

#include <Alert.h>
#include <Application.h>
#include <Bitmap.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <MobileKit.h>
#include <MobileLauncherSettings.h>
#include <ScrollView.h>
#include <TabletModeSettings.h>
#include <TranslationUtils.h>

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Mobile preferences"

using namespace BMobileKit;

enum {
	kDesktop = 'desk', kMobile = 'mobi', kButtons = 'btns', kGestures = 'gest',
	kMotion = 'motn', kPicture = 'pict', kUseDesktop = 'dPic'
};


class MobileWindow : public BWindow {
public:
	MobileWindow()
		:
		BWindow(BRect(100, 100, 569, 549), B_TRANSLATE("Mobile"),
			B_TITLED_WINDOW, B_ASYNCHRONOUS_CONTROLS | B_QUIT_ON_WINDOW_CLOSE),
		fTable(new TableView("mobile settings")),
		fPicker(NULL)
	{
		fTable->SetGrouped(true);
		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.Add(Scroll("scroll", fTable));
		Refresh();
		CenterOnScreen();
		PrepareWindow(this, [](bool) {});
	}

	~MobileWindow()
	{
		delete fPicker;
	}

	void MessageReceived(BMessage* message)
	{
		status_t status = B_OK;
		switch (message->what) {
			case kDesktop:
			case kMobile:
			{
				status = TabletModeSettings::SetView(message->what == kMobile
					? BPrivate::TABLET_VIEW_MOBILE : BPrivate::TABLET_VIEW_DESKTOP);
				if (status == B_OK)
					BMessenger(TABLET_SERVER_SIGNATURE).SendMessage(
						BPrivate::kMsgTabletSettingsChanged);
				break;
			}
			case kPicture:
				if (fPicker == NULL)
					fPicker = new ImagePicker(BMessenger(this));
				fPicker->Show();
				return;
			case B_REFS_RECEIVED:
			case kUseDesktop:
			case kButtons:
			case kMotion:
			case kGestures:
			{
				BMessage settings;
				MobileLauncher::Read(MobileLauncher::kPreferences, settings);
				if (message->what == B_REFS_RECEIVED) {
					entry_ref ref;
					if (message->FindRef("refs", &ref) != B_OK)
						return;
					BEntry entry(&ref, true);
					BPath path(&entry);
					if (path.InitCheck() != B_OK)
						return;
					BBitmap* picture = BTranslationUtils::GetBitmap(path.Path());
					if (picture == NULL) {
						(new BAlert("picture", B_TRANSLATE("This file could not be "
							"opened as a picture."), B_TRANSLATE("OK")))->Go(NULL);
						return;
					}
					delete picture;
					settings.SetString("picture", path.Path());
				} else if (message->what == kUseDesktop)
					settings.RemoveName("picture");
				else if (message->what == kMotion)
					settings.SetBool("reduce motion", !settings.GetBool("reduce motion", false));
				else
					settings.SetBool("gestures", message->what == kGestures);
				status = MobileLauncher::Write(MobileLauncher::kPreferences,
					settings);
				if (status == B_OK)
					BMessenger(MOBILE_SHELL_SIGNATURE).SendMessage(MobileLauncher::kChanged);
				break;
			}
			default:
				BWindow::MessageReceived(message);
				return;
		}
		if (status != B_OK) {
			BString error(B_TRANSLATE("Could not save Mobile preferences."));
			error << "\n" << strerror(status);
			(new BAlert("settings", error.String(), B_TRANSLATE("OK")))->Go(NULL);
		}
		Refresh();
	}

private:
	void Header(const char* title)
	{
		TableRow* row = new TableRow(title);
		row->SetHeader(true);
		fTable->AddItem(row);
	}

	void Choice(const char* title, const char* detail, uint32 what, bool on)
	{
		TableRow* row = new TableRow(title, detail, new BMessage(what));
		if (on)
			row->SetAccessory(B_ROW_CHECK);
		fTable->AddItem(row);
	}

	void Refresh()
	{
		TabletModeSettings tablet;
		tablet.Load();
		BMessage settings;
		MobileLauncher::Read(MobileLauncher::kPreferences, settings);
		bool gestures = settings.GetBool("gestures", false);
		const char* picture = settings.GetString("picture", "");
		fTable->RemoveRows();
		Header(B_TRANSLATE("When tablet mode starts"));
		Choice(B_TRANSLATE("Keep the desktop"), NULL, kDesktop,
			tablet.view == BPrivate::TABLET_VIEW_DESKTOP);
		Choice(B_TRANSLATE("Open air/OS Mobile (experimental)"), NULL, kMobile,
			tablet.view == BPrivate::TABLET_VIEW_MOBILE);
		Header(B_TRANSLATE("Navigation"));
		Choice(B_TRANSLATE("Buttons"), NULL, kButtons, !gestures);
		Choice(B_TRANSLATE("Gestures"), B_TRANSLATE("Swipe up for cards, again for apps. Tap the bar to switch. Swipe in from an edge for Back."), kGestures, gestures);
		Header(B_TRANSLATE("Accessibility"));
		Choice(B_TRANSLATE("Reduce motion"), B_TRANSLATE("Skip animated transitions and "
			"limit bounce when scrolling."), kMotion, settings.GetBool("reduce motion", false));
		Header(B_TRANSLATE("Launcher background"));
		Choice(B_TRANSLATE("Use desktop background"), NULL, kUseDesktop, !*picture);
		Choice(B_TRANSLATE("Choose a picture…"), *picture ? picture : NULL,
			kPicture, *picture);
	}

	TableView* fTable;
	ImagePicker* fPicker;
};


int
main()
{
	BApplication app("application/x-vnd.airOS-Mobile");
	(new MobileWindow())->Show();
	app.Run();
	return 0;
}
