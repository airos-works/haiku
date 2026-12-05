/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


#include "Playground.h"

#include <Path.h>
#include <Screen.h>
#include <StringView.h>


// #pragma mark - Status bar and full screen


class ChromePage : public DemoPage {
public:
	ChromePage()
		:
		DemoPage("Status bar")
	{
		AddNote("How the shell's status bar looks while this window is in "
			"front. A tap in the middle of the status bar scrolls the page "
			"in front to its top; a tap at either end opens the drawer.");
		AddSection("Style");
		SegmentedControl* style = new SegmentedControl("style",
			new BMessage('chSt'));
		style->AddSegment("Theme");
		style->AddSegment("Light");
		style->AddSegment("Dark");
		style->SetValue(0);
		AddView(style);
		AddRow("Full screen", new Switch("full", new BMessage('chFs')));
		AddRow("Network activity", new Switch("network",
			new BMessage('chNa')));

		AddSection("Badge on the home screen icon");
		fBadge = new Stepper("badge", new BMessage('chBd'), 0, 99, 0);
		AddRow("Count", fBadge);
		AddRow("Word", new MetalButton("new", "\"New\"",
			new BMessage('chBw')));

		AddSection("Long page");
		for (int i = 1; i <= 30; i++) {
			BString line;
			line.SetToFormat("Line %d: tap the middle of the status bar to "
				"come back up.", i);
			AddView(new BStringView("line", line.String()));
		}
	}

	virtual void AttachedToWindow()
	{
		DemoPage::AttachedToWindow();
		Scroller()->SetScrollsToTop(true);
	}

	virtual void DetachedFromWindow()
	{
		// the next page gets the theme's bar back
		if (fChanged)
			SetStatusBarStyle(Window(), B_STATUS_BAR_DEFAULT, false);
		if (fNetwork)
			EndNetworkActivity();
		DemoPage::DetachedFromWindow();
	}

	virtual bool Handle(BMessage* message)
	{
		switch (message->what) {
			case 'chSt':
				fStyle = (StatusBarStyle)message->GetInt32("be:value", 0);
				fChanged = true;
				SetStatusBarStyle(Window(), fStyle, fFull);
				Status("Status bar style %d", (int)fStyle);
				return true;
			case 'chFs':
				fFull = message->GetInt32("be:value", 0) != 0;
				fChanged = true;
				SetFullScreen(Window(), fFull);
				Status(fFull ? "Full screen" : "Not full screen");
				return true;
			case 'chNa':
			{
				bool on = message->GetInt32("be:value", 0) != 0;
				if (on != fNetwork) {
					fNetwork = on;
					if (on)
						BeginNetworkActivity();
					else
						EndNetworkActivity();
				}
				Status(on ? "Network activity on" : "Network activity off");
				return true;
			}
			case 'chBd':
				SetApplicationBadge(fBadge->Value());
				Status("Badge %" B_PRId32, fBadge->Value());
				return true;
			case 'chBw':
				SetApplicationBadge("New");
				Status("Badge \"New\"");
				return true;
		}
		return false;
	}

private:
	Stepper* fBadge;
	StatusBarStyle fStyle = B_STATUS_BAR_DEFAULT;
	bool fFull = false;
	bool fNetwork = false;
	bool fChanged = false;
};


// #pragma mark - Device


class DevicePage : public DemoPage {
public:
	DevicePage()
		:
		DemoPage("Device")
	{
		AddNote("What the kit knows of where the window is. Turn the "
			"screen, or dock the keyboard: the lines update on "
			"B_MOBILE_IDIOM_CHANGED, B_MOBILE_ORIENTATION_CHANGED and "
			"B_MOBILE_KEYBOARD_CHANGED.");
		fIdiom = _Line();
		fOrientation = _Line();
		fSize = _Line();
		fKeyboard = _Line("Keyboard: not seen yet");
		fAccessibility = _Line();
		AddSection("Accessibility");
		AddNote("The switches, sliders, steppers, progress bars and table "
			"rows of the kit tell the accessibility server what they are "
			"(roles, values, actions): try the screen reader or the agent "
			"UI tools on the Controls tab.");
		AddRow("Announce", new MetalButton("announce", "Say hello",
			new BMessage('dvAn')));
	}

	virtual void AttachedToWindow()
	{
		DemoPage::AttachedToWindow();
		_Update();
		fFilter = new Watcher(this);
		Window()->AddCommonFilter(fFilter);
	}

	virtual void DetachedFromWindow()
	{
		Window()->RemoveCommonFilter(fFilter);
		delete fFilter;
		DemoPage::DetachedFromWindow();
	}

	virtual bool Handle(BMessage* message)
	{
		switch (message->what) {
			case 'dvAn':
#ifdef B_MOBILE_KIT_ACCESSIBILITY
				BAccessible::Announce("Hello from the Mobile Playground");
				Status(BAccessible::IsEnabled() ? "Announced"
					: "Announced (no assistive technology listens)");
#else
				Status("Built without accessibility");
#endif
				return true;
		}
		return false;
	}

	void Seen(BMessage* message)
	{
		if (message->what == B_MOBILE_KEYBOARD_CHANGED) {
			BRect frame = message->GetRect("frame", BRect());
			BString text;
			text.SetToFormat("Keyboard: %s, %.0f high",
				message->GetBool("visible", false) ? "up" : "down",
				frame.IsValid() ? frame.Height() + 1 : 0.0f);
			fKeyboard->SetText(text.String());
		}
		_Update();
	}

private:
	class Watcher : public BMessageFilter {
	public:
		explicit Watcher(DevicePage* page)
			:
			BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE),
			fPage(page)
		{
		}

		virtual filter_result Filter(BMessage* message, BHandler** target)
		{
			switch (message->what) {
				case B_MOBILE_IDIOM_CHANGED:
				case B_MOBILE_ORIENTATION_CHANGED:
				case B_MOBILE_KEYBOARD_CHANGED:
				case B_WINDOW_RESIZED:
					fPage->Seen(message);
					break;
			}
			return B_DISPATCH_MESSAGE;
		}

	private:
		DevicePage* fPage;
	};

	BStringView* _Line(const char* text = "")
	{
		BStringView* line = new BStringView("line", text);
		AddView(line);
		return line;
	}

	void _Update()
	{
		BWindow* window = Window();
		if (window == NULL)
			return;
		static const char* kIdioms[] = { "phone", "tablet", "desktop" };
		Idiom idiom = WindowIdiom(window);
		BString text;
		text.SetToFormat("Idiom: %s (IsPhone %s, mobile view %s)",
			idiom >= 0 && idiom < 3 ? kIdioms[idiom] : "?",
			IsPhone(window) ? "yes" : "no",
			IsMobileView(window) ? "yes" : "no");
		fIdiom->SetText(text.String());
		text.SetToFormat("Orientation: %s",
			IsPortrait(window) ? "portrait" : "landscape");
		fOrientation->SetText(text.String());
		BRect screen = BScreen(window).Frame();
		text.SetToFormat("Window %.0f × %.0f on a %.0f × %.0f screen; "
			"targets %.0f px", window->Bounds().Width() + 1,
			window->Bounds().Height() + 1, screen.Width() + 1,
			screen.Height() + 1, TargetSize());
		fSize->SetText(text.String());
	}

	BStringView* fIdiom;
	BStringView* fOrientation;
	BStringView* fSize;
	BStringView* fKeyboard;
	BStringView* fAccessibility;
	Watcher* fFilter = NULL;
};


// #pragma mark - Pictures


class PicturePage : public DemoPage {
public:
	PicturePage()
		:
		DemoPage("Pictures")
	{
		AddNote("ImagePicker opens the system's file panel on the Pictures "
			"folder, showing only pictures.");
		AddRow("ImagePicker", new MetalButton("pick", "Choose…",
			new BMessage('pcPk')));
		AddRow("Camera", new MetalButton("camera", "Take picture…",
			new BMessage('pcCa')));
		fChosen = new BStringView("chosen", "Nothing chosen yet");
		AddView(fChosen);
	}

	virtual ~PicturePage()
	{
		delete fPicker;
	}

	virtual bool Handle(BMessage* message)
	{
		switch (message->what) {
			case 'pcPk':
			case 'pcCa':
				if (fPicker == NULL)
					fPicker = new ImagePicker(BMessenger(this),
						new BMessage('pcCh'), true);
				if (message->what == 'pcCa') {
					status_t error = fPicker->ShowCamera();
					if (error != B_OK)
						Status("Camera: %s", strerror(error));
				} else
					fPicker->Show();
				return true;
			case 'pcCh':
			{
				BString text;
				entry_ref ref;
				for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK;
						i++) {
					if (i > 0)
						text << ", ";
					text << ref.name;
				}
				fChosen->SetText(text.IsEmpty() ? "Nothing chosen"
					: text.String());
				Status("Picked: %s", text.String());
				return true;
			}
		}
		return false;
	}

private:
	ImagePicker* fPicker = NULL;
	BStringView* fChosen;
};


// #pragma mark - Settings form


class SettingsPage : public NavigationPage {
public:
	SettingsPage()
		:
		NavigationPage("Settings form", "Settings")
	{
		FormView* form = new FormView("form");
		form->AddSection("Sounds");
		form->AddSwitch("Vibrate", Log("Form Vibrate"), true);
		form->AddSlider("Volume", Log("Form Volume"), 0, 100, 60);
		const char* tones[] = { "Marimba", "Xylophone", "Harp", NULL };
		form->AddChoice("Ringtone", tones, 0, Log("Form Ringtone"));
		form->AddSection("Account", "Your name is shown to the people you "
			"share with.");
		form->AddTextField("Name", "Your name", Log("Form Name"), "Ada");
		form->AddValue("Email", "ada@example.com", Log("Form Email"));
		form->AddSection();
		form->AddButton("Check for updates", Log("Form Updates"));
		form->AddButton("Reset all settings", Log("Form Reset"),
			B_ACTION_DESTRUCTIVE);
		form->AddNote("FormView: sections of rounded cards with switches, "
			"sliders, choices, text fields, values and buttons.");
		GroupLayout()->AddView(form, 1);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == kLog) {
			Window()->PostMessage(message);
			return;
		}
		NavigationPage::MessageReceived(message);
	}
};


static NavigationPage* MakeChrome() { return new ChromePage; }
static NavigationPage* MakeDevice() { return new DevicePage; }
static NavigationPage* MakePictures() { return new PicturePage; }
static NavigationPage* MakeSettings() { return new SettingsPage; }


void
AddSystemDemos(std::vector<Demo>& demos)
{
	demos.push_back({ "Status bar", "Style, full screen, network activity, "
		"badges", B_GLYPH_WIFI, MakeChrome });
	demos.push_back({ "Device", "Idiom, orientation, keyboard, "
		"accessibility", B_GLYPH_INFO, MakeDevice });
	demos.push_back({ "Pictures", "ImagePicker", B_GLYPH_PICTURE,
		MakePictures });
	demos.push_back({ "Settings form", "FormView", B_GLYPH_SETTINGS,
		MakeSettings });
}
