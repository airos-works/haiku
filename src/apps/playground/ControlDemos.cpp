/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


#include "Playground.h"

#include <Bitmap.h>
#include <Button.h>
#include <LayoutBuilder.h>
#include <MessageRunner.h>
#include <Slider.h>
#include <StringView.h>

#include <stdio.h>
#include <time.h>


// #pragma mark - Switches and steppers


class SwitchPage : public DemoPage {
public:
	SwitchPage()
		:
		DemoPage("Switches")
	{
		AddNote("Tap a switch to flip it, or drag its knob across with a "
			"finger or the mouse. Arrow keys and Space work when it has the "
			"focus.");
		AddSection("Switch");
		AddRow("Wi-Fi", new Switch("wifi", Log("Switch wifi"), true));
		AddRow("Airplane", new Switch("airplane", Log("Switch airplane")));
		Switch* custom = new Switch("custom", Log("Switch I/O"), true);
		custom->SetLabels("I", "O");
		AddRow("I / O labels", custom);
		Switch* disabled = new Switch("disabled", Log("Switch disabled"));
		disabled->SetEnabled(false);
		AddRow("Disabled", disabled);
		fFollow = new Switch("follow", Log("Switch follower"));
		AddRow("Follows Wi-Fi", fFollow);

		AddSection("Stepper");
		AddNote("Tap − or +; hold to repeat (it speeds up). The end that "
			"cannot go further greys out unless the stepper wraps.");
		fStepper = new Stepper("stepper", new BMessage('stpA'), 0, 10, 3);
		fStepperValue = new BStringView("value", "3");
		BGroupView* row = new BGroupView(B_HORIZONTAL);
		row->GroupLayout()->AddView(fStepper);
		row->GroupLayout()->AddView(fStepperValue);
		row->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		AddRow("0 to 10", row);
		Stepper* wraps = new Stepper("wraps", Log("Stepper wraps"), 1, 12, 12);
		wraps->SetWraps(true);
		AddRow("Wraps 1–12", wraps);
		Stepper* step = new Stepper("by five", Log("Stepper by five"), 0, 100,
			50, 5);
		AddRow("Steps of 5", step);
	}

	virtual bool Handle(BMessage* message)
	{
		if (message->what == 'stpA') {
			BString value;
			value << fStepper->Value();
			fStepperValue->SetText(value.String());
			Status("Stepper value %" B_PRId32, fStepper->Value());
			return true;
		}
		if (message->what == kLog
			&& strcmp(message->GetString("name", ""), "Switch wifi") == 0) {
			fFollow->SetValue(message->GetInt32("be:value", 0));
		}
		return false;
	}

private:
	Switch* fFollow;
	Stepper* fStepper;
	BStringView* fStepperValue;
};


// #pragma mark - Sliders


class SliderPage : public DemoPage {
public:
	SliderPage()
		:
		DemoPage("Sliders")
	{
		AddNote("Drag a knob with a finger: it follows the finger from where "
			"it was. With the mouse, press anywhere on the track. The strip "
			"shows the modification messages while it moves and the final "
			"one when it is let go.");
		AddSection("TouchSlider");
		TouchSlider* plain = new TouchSlider("plain", Log("Slider 0-100"),
			0, 100, 40);
		plain->SetModificationMessage(Log("Slider moving"));
		AddView(plain);
		TouchSlider* volume = new TouchSlider("volume", Log("Slider volume"),
			0, 100, 70);
		volume->SetLimitGlyphs(B_GLYPH_SPEAKER, B_GLYPH_SPEAKER_LOUD);
		AddView(volume);
		TouchSlider* stepped = new TouchSlider("stepped",
			Log("Slider steps of 10"), 0, 100, 50);
		stepped->SetStep(10);
		stepped->SetLimitLabels("0", "100");
		AddView(stepped);
		TouchSlider* disabled = new TouchSlider("disabled", NULL, 0, 100, 30);
		disabled->SetEnabled(false);
		AddView(disabled);

		AddSection("MetalSlider in a bar (version 2)");
		MetalBar* bar = new MetalBar("bar", B_MOBILE_BOTTOM_BAR);
		MetalSlider* metal = new MetalSlider("metal", Log("MetalSlider"));
		bar->GroupLayout()->AddView(metal);
		AddView(bar);

		AddSection("BSlider (Interface Kit)");
		AddNote("A desktop slider: under the shell its knob follows a finger "
			"too.");
		BSlider* native = new BSlider("native", "BSlider", Log("BSlider"), 0,
			100, B_HORIZONTAL);
		native->SetValue(25);
		AddView(native);
	}
};


// #pragma mark - Buttons and segments


class ButtonPage : public DemoPage {
public:
	ButtonPage()
		:
		DemoPage("Buttons")
	{
		AddNote("Bar buttons in each shape, with glyphs, icons, badges and "
			"the prominent Done style. Segments with labels, glyphs, icons and "
			"badges.");
		AddSection("MetalButton");
		MetalBar* bar = new MetalBar("bar");
		MetalButton* back = new MetalButton("back", "Settings", Log("Back"),
			B_BACK_BUTTON);
		MetalButton* done = new MetalButton("done", "Done", Log("Done"));
		done->SetProminent(true);
		BLayoutBuilder::Group<>(bar->GroupLayout())
			.Add(back)
			.Add(new TitleView("title", "Title"))
			.Add(done);
		AddView(bar);

		MetalBar* tools = new MetalBar("tools", B_MOBILE_BOTTOM_BAR);
		MetalButton* compose = new MetalButton("compose", NULL, Log("Compose"),
			B_PLAIN_BUTTON, B_GLYPH_COMPOSE);
		MetalButton* reply = new MetalButton("reply", NULL, Log("Reply"),
			B_PLAIN_BUTTON, B_GLYPH_REPLY);
		MetalButton* trash = new MetalButton("trash", NULL, Log("Trash"),
			B_PLAIN_BUTTON, B_GLYPH_TRASH);
		MetalButton* mail = new MetalButton("mail", NULL, Log("Inbox"),
			B_PLAIN_BUTTON, B_GLYPH_MAIL);
		mail->SetBadge("12");
		MetalButton* pages = new MetalButton("tabs", NULL, Log("Open tabs"),
			B_PLAIN_BUTTON, B_GLYPH_PAGES);
		pages->SetGlyphText("12");
		MetalButton* icon = new MetalButton("icon", NULL, Log("Icon button"),
			B_PLAIN_BUTTON);
		BBitmap* picture = MakeSampleIcon(64, false);
		icon->SetIconBitmap(picture, true);
		delete picture;
		// Six full touch targets fit a 320-unit phone. The glue already
		// distributes any spare width between them.
		tools->GroupLayout()->SetSpacing(0);
		for (MetalButton* button : { compose, reply, mail, pages, icon, trash })
			button->SetExplicitMinSize(BSize(TargetSize(), TargetSize()));
		BLayoutBuilder::Group<>(tools->GroupLayout())
			.Add(compose)
			.AddGlue()
			.Add(reply)
			.AddGlue()
			.Add(mail)
			.AddGlue()
			.Add(pages)
			.AddGlue()
			.Add(icon)
			.AddGlue()
			.Add(trash);
		AddView(tools);

		BGroupView* shapes = new BGroupView(B_HORIZONTAL);
		MetalButton* pill = new MetalButton("pill", "Pill", Log("Pill"),
			B_PILL_BUTTON);
		MetalButton* rounded = new MetalButton("rounded", "Edit",
			Log("Rounded"), B_ROUNDED_BUTTON, B_GLYPH_EDIT);
		MetalButton* colour = new MetalButton("colour", "Photo",
			Log("Colour icon"), B_ROUNDED_BUTTON);
		picture = MakeSampleIcon(64, true);
		colour->SetIconBitmap(picture, false);
		delete picture;
		MetalButton* disabled = new MetalButton("disabled", "Off", NULL);
		disabled->SetEnabled(false);
		BLayoutBuilder::Group<>(shapes->GroupLayout())
			.Add(pill)
			.Add(rounded)
			.Add(colour)
			.Add(disabled)
			.AddGlue();
		AddView(shapes);

		AddSection("SegmentedControl");
		SegmentedControl* labels = new SegmentedControl("labels",
			Log("Segments"));
		labels->AddSegment("Day");
		labels->AddSegment("Week");
		labels->AddSegment("Month");
		labels->AddSegment("Year");
		AddView(labels);
		SegmentedControl* glyphs = new SegmentedControl("glyphs",
			Log("Glyph segments"));
		glyphs->AddSegment("List", B_GLYPH_LIST);
		glyphs->AddSegment("Grid", B_GLYPH_GRID);
		glyphs->AddSegment("Map", B_GLYPH_LOCATION);
		glyphs->SetSegmentBadge(2, "3");
		AddView(glyphs);
		SegmentedControl* both = new SegmentedControl("both",
			Log("Labelled glyph segments"));
		both->SetShowsGlyphLabels(true);
		both->AddSegment("Mail", B_GLYPH_MAIL);
		both->AddSegment("Calendar", B_GLYPH_CALENDAR);
		both->AddSegment("Photos");
		Icon sample;
		picture = MakeSampleIcon(64, false);
		sample.SetBitmap(picture, true);
		delete picture;
		both->SetSegmentIcon(2, sample);
		// Let the labelled segments contract into the available width
		// without forcing the other examples beyond the viewport.
		BSize natural = both->MinSize();
		both->SetExplicitMaxSize(natural);
		both->SetExplicitPreferredSize(natural);
		both->SetExplicitMinSize(BSize(3 * TargetSize(), natural.height));
		AddView(both);
		SegmentedControl* momentary = new SegmentedControl("transport",
			NULL, true);
		momentary->AddSegment(NULL, B_GLYPH_REWIND, Log("Rewind"));
		momentary->AddSegment(NULL, B_GLYPH_PLAY, Log("Play"));
		momentary->AddSegment(NULL, B_GLYPH_FAST_FORWARD, Log("Forward"));
		AddView(momentary);
	}
};


// #pragma mark - Pickers


class PickerPage : public DemoPage {
public:
	PickerPage()
		:
		DemoPage("Pickers")
	{
		AddNote("Spin a wheel with a finger (flick it to let it run on), "
			"tap the row above or below the band, or use the mouse wheel. "
			"Arrow keys move between wheels and rows.");
		AddSection("PickerView, two components");
		PickerView* picker = new PickerView("fruit", Log("Picker"));
		int32 fruit = picker->AddComponent(2, B_ALIGN_LEFT);
		const char* fruits[] = { "Apples", "Bananas", "Cherries", "Dates",
			"Figs", "Grapes", "Kiwis", "Lemons", "Mangoes", "Oranges",
			"Pears", "Plums" };
		for (const char* name : fruits)
			picker->AddRow(fruit, name);
		int32 count = picker->AddComponent(1);
		for (int i = 1; i <= 20; i++) {
			BString number;
			number << i;
			picker->AddRow(count, number.String());
		}
		picker->SetRowEnabled(count, 12, false);
		picker->SelectRow(fruit, 3);
		AddView(picker);
		AddNote("Row 13 of the second wheel is disabled: the wheel moves off "
			"it.");

		AddSection("DatePicker: date");
		AddView(new DatePicker("date", Log("Date"), B_DATE_PICKER_DATE));
		AddSection("DatePicker: time, minutes in fives");
		DatePicker* time = new DatePicker("time", Log("Time"),
			B_DATE_PICKER_TIME);
		time->SetMinuteInterval(5);
		AddView(time);
		AddSection("DatePicker: date and time, 12-hour clock");
		DatePicker* both = new DatePicker("both", Log("Date and time"),
			B_DATE_PICKER_DATE_AND_TIME);
		both->Use24HourClock(false);
		AddView(both);
		AddSection("DatePicker: countdown");
		DatePicker* countdown = new DatePicker("countdown", Log("Countdown"),
			B_DATE_PICKER_COUNTDOWN);
		countdown->SetDuration(90 * 60);
		AddView(countdown);
	}
};


// #pragma mark - Calendar


class CalendarPage : public DemoPage {
public:
	CalendarPage()
		:
		DemoPage("Calendar")
	{
		AddNote("Tap a day to select it; tap the arrows or swipe across to "
			"turn the month. Days with a dot have events. Today has a red "
			"ring.");
		MonthView* month = new MonthView("month", Log("Day"));
		BDate today = BDate::CurrentDate(B_LOCAL_TIME);
		for (int32 offset : { -3, 1, 2, 9, 15 }) {
			BDate day = today;
			day.AddDays(offset);
			month->SetMarked(day, true);
		}
		month->SetExplicitMinSize(BSize(B_SIZE_UNSET,
			TargetSize() * 7));
		AddView(month);
	}
};


// #pragma mark - Progress


class ProgressPage : public DemoPage {
public:
	ProgressPage()
		:
		DemoPage("Progress"),
		fHUD(NULL),
		fRunner(NULL)
	{
		AddNote("Spinners (they hide when stopped), progress bars, and a HUD "
			"over the window that shows a spinner, then progress, then a "
			"check mark.");
		AddSection("ActivityIndicator");
		fSmall = new ActivityIndicator("small");
		fLarge = new ActivityIndicator("large", B_INDICATOR_LARGE_DARK);
		fLarge->SetHidesWhenStopped(false);
		BGroupView* spinners = new BGroupView(B_HORIZONTAL);
		BLayoutBuilder::Group<>(spinners->GroupLayout())
			.Add(fSmall)
			.Add(fLarge)
			.AddGlue()
			.Add(new MetalButton("start", "Start", new BMessage('prSt')))
			.Add(new MetalButton("stop", "Stop", new BMessage('prSp')));
		AddView(spinners);

		AddSection("ProgressView");
		fBar = new ProgressView("progress");
		fBar->SetProgress(0.3f);
		fThin = new ProgressView("thin", B_PROGRESS_BAR);
		fThin->SetProgress(0.6f);
		AddView(fBar);
		AddView(fThin);
		BGroupView* buttons = new BGroupView(B_HORIZONTAL);
		BLayoutBuilder::Group<>(buttons->GroupLayout())
			.Add(new MetalButton("less", NULL, new BMessage('prLs'),
				B_ROUNDED_BUTTON, B_GLYPH_REMOVE))
			.Add(new MetalButton("more", NULL, new BMessage('prMr'),
				B_ROUNDED_BUTTON, B_GLYPH_ADD))
			.AddGlue();
		AddView(buttons);

		AddSection("HUD");
		AddView(new MetalButton("hud", "Show a HUD", new BMessage('prHd'),
			B_PILL_BUTTON));
	}

	virtual ~ProgressPage()
	{
		delete fRunner;
	}

	virtual bool Handle(BMessage* message)
	{
		switch (message->what) {
			case 'prSt':
				fSmall->StartAnimating();
				fLarge->StartAnimating();
				return true;
			case 'prSp':
				fSmall->StopAnimating();
				fLarge->StopAnimating();
				return true;
			case 'prLs':
			case 'prMr':
			{
				float step = message->what == 'prMr' ? 0.1f : -0.1f;
				fBar->SetProgress(fBar->Progress() + step);
				fThin->SetProgress(fThin->Progress() + step);
				Status("Progress %.0f%%", fBar->Progress() * 100);
				return true;
			}
			case 'prHd':
			{
				if (fHUD != NULL)
					return true;
				fHUD = ShowHUD(Window(), "Working…");
				fStep = 0;
				BMessage tick('prTk');
				delete fRunner;
				fRunner = new BMessageRunner(BMessenger(this), &tick, 100000);
				return true;
			}
			case 'prTk':
			{
				fStep++;
				if (fStep == 15) {
					fHUD->SetText("Uploading");
					fHUD->SetProgress(0);
				} else if (fStep > 15 && fStep <= 35)
					fHUD->SetProgress((fStep - 15) / 20.0f);
				else if (fStep == 36) {
					fHUD->Dismiss(B_GLYPH_CHECK, "Done");
					fHUD = NULL;
					delete fRunner;
					fRunner = NULL;
				}
				return true;
			}
		}
		return false;
	}

private:
	ActivityIndicator* fSmall;
	ActivityIndicator* fLarge;
	ProgressView* fBar;
	ProgressView* fThin;
	HUD* fHUD;
	BMessageRunner* fRunner;
	int32 fStep = 0;
};


// #pragma mark - Pages


class ColourPage : public BView {
public:
	ColourPage(int32 index)
		:
		BView("colour page", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
		fIndex(index)
	{
		static const rgb_color colours[] = {
			{ 70, 130, 220, 255 }, { 230, 120, 50, 255 },
			{ 60, 170, 110, 255 }, { 180, 70, 160, 255 },
			{ 220, 190, 60, 255 } };
		SetViewColor(colours[index % 5]);
	}

	virtual void Draw(BRect update)
	{
		BFont font(be_bold_font);
		font.SetSize(be_plain_font->Size() * 4);
		SetFont(&font);
		SetHighColor(255, 255, 255);
		SetLowColor(ViewColor());
		BString text;
		text << "Page " << fIndex + 1;
		DrawString(text.String(), BPoint((Bounds().Width()
			- font.StringWidth(text.String())) / 2, Bounds().Height() / 2));
	}

private:
	int32 fIndex;
};


class PagesPage : public DemoPage {
public:
	PagesPage()
		:
		DemoPage("Pages")
	{
		AddNote("Swipe sideways: the page follows the finger and settles on "
			"the nearest one, or the next after a flick. Tap the dots left or "
			"right of the lit one. The arrow keys turn pages when it has the "
			"focus.");
		PagedView* paged = new PagedView("paged", Log("Page"));
		for (int32 i = 0; i < 5; i++)
			paged->AddPage(new ColourPage(i));
		paged->SetExplicitMinSize(BSize(B_SIZE_UNSET, TargetSize() * 6));
		PageControl* dots = new PageControl("dots", NULL);
		paged->SetPageControl(dots);
		AddView(paged);
		AddView(dots);
	}
};


// #pragma mark - Glyphs


class GlyphPage : public DemoPage {
public:
	GlyphPage()
		:
		DemoPage("Glyphs")
	{
		static const char* const names[] = {
			"Play", "Pause", "Previous", "Next", "Repeat", "Repeat one",
			"Shuffle", "Back", "Search", "Clear", "Speaker", "Volume up",
			"Music note", "Back arrow", "Forward arrow", "Reload",
			"Stop loading", "Add", "Open tabs", "Bookmarks", "Share", "Clock",
			"Folder", "Star", "Reading list", "Private browsing", "Chevron",
			"Check", "Globe", "More", "Lock", "Download", "Compose", "Reply",
			"Forward mail", "Trash", "Camera", "Picture", "Edit", "Info",
			"Settings", "Undo", "Redo", "Remove", "Close", "Rewind",
			"Fast forward", "Archive", "Mail", "Attach", "Flag", "Contact",
			"Location", "Home", "Calendar", "List", "Grid", "Filter", "Sort",
			"Print", "Heart", "Eye", "Microphone", "Wi-Fi", "Warning",
			"Zoom in", "Zoom out", "Hide keyboard", "Layers", "Brush",
			"Chevron up", "Chevron down",
		};
		static_assert(sizeof(names) / sizeof(names[0]) == B_GLYPH_COUNT - 1,
			"Give each glyph a caption");
		GridView* grid = new GridView("glyphs", Log("Glyph"));
		grid->SetTileSize(TargetSize() * 2.2f, TargetSize() * 2.1f);
		for (int32 glyph = B_GLYPH_PLAY; glyph < B_GLYPH_COUNT; glyph++)
			grid->AddItem(names[glyph - 1], NULL, (Glyph)glyph);
		AddView(grid);
	}
};


// #pragma mark -


static NavigationPage* MakeSwitches() { return new SwitchPage; }
static NavigationPage* MakeSliders() { return new SliderPage; }
static NavigationPage* MakeButtons() { return new ButtonPage; }
static NavigationPage* MakePickers() { return new PickerPage; }
static NavigationPage* MakeCalendar() { return new CalendarPage; }
static NavigationPage* MakeProgress() { return new ProgressPage; }
static NavigationPage* MakePages() { return new PagesPage; }
static NavigationPage* MakeGlyphs() { return new GlyphPage; }


void
AddControlDemos(std::vector<Demo>& demos)
{
	AddInteractionDemos(demos);
	demos.push_back({ "Switches and steppers", "Switch, Stepper",
		B_GLYPH_SETTINGS, MakeSwitches });
	demos.push_back({ "Sliders", "TouchSlider, MetalSlider, BSlider",
		B_GLYPH_SPEAKER_LOUD, MakeSliders });
	demos.push_back({ "Buttons and segments",
		"Icons, badges, Done", B_GLYPH_STAR, MakeButtons });
	demos.push_back({ "Pickers", "PickerView, DatePicker",
		B_GLYPH_CLOCK, MakePickers });
	demos.push_back({ "Calendar", "MonthView", B_GLYPH_CALENDAR,
		MakeCalendar });
	demos.push_back({ "Progress", "Spinners, bars, HUD",
		B_GLYPH_RELOAD, MakeProgress });
	demos.push_back({ "Pages", "PagedView, PageControl",
		B_GLYPH_PAGES, MakePages });
	demos.push_back({ "Glyphs", "All the kit's glyphs", B_GLYPH_GRID,
		MakeGlyphs });
}
