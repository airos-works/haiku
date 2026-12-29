/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


//! The touch layout of Time under air/OS Mobile (see MobileKit.h).


#include "TimeWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <DateFormat.h>
#include <DateTime.h>
#include <DateTimeFormat.h>
#include <LayoutBuilder.h>
#include <LocaleRoster.h>
#include <ListView.h>
#include <MobileKit.h>
#include <MobileKit.h>
#include <OutlineListView.h>
#include <RadioButton.h>
#include <TextControl.h>
#include <TimeFormat.h>
#include <TimeZone.h>

#include <CalendarView.h>

#include <time.h>

#include "AnalogClock.h"
#include "BaseView.h"
#include "ClockView.h"
#include "DateTimeView.h"
#include "NetworkTimeView.h"
#include "TimeMessages.h"
#include "TimeZoneListItem.h"
#include "TimeZoneListView.h"
#include "ZoneView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Time mobile"


using namespace BMobileKit::Settings;
using BPrivate::BCalendarView;


static BString
offset_text(int offset)
{
	// seconds east of GMT -> "GMT+1:00"
	BString text("GMT");
	if (offset == 0)
		return text;
	text << (offset < 0 ? "−" : "+");
	offset = abs(offset);
	text << offset / 3600 << ":";
	int minutes = offset % 3600 / 60;
	if (minutes < 10)
		text << "0";
	text << minutes;
	return text;
}


static BString
now_text(BDateFormatStyle dateStyle, BTimeFormatStyle timeStyle)
{
	BString text;
	BDateTimeFormat().Format(text, time(NULL), dateStyle, timeStyle);
	return text;
}


//! The analog clock at a size for the page.
class TouchClock : public TAnalogClock {
public:
	TouchClock()
		:
		TAnalogClock("clock", true, false)
	{
	}

	virtual BSize MinSize()
	{
		return BSize(TargetSize() * 4, TargetSize() * 4);
	}

	virtual BSize MaxSize()
	{
		return BSize(TargetSize() * 4.5f, TargetSize() * 4.5f);
	}

	virtual BSize PreferredSize()
	{
		return MaxSize();
	}
};


//! "‹  December 2026  ›": moves the date by a month.
class MonthBar : public MetalBar {
public:
	MonthBar(FormPage* page, BMessenger window)
		:
		MetalBar("month", B_MOBILE_TOP_BAR),
		fWindow(window)
	{
		SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, TargetSize() + 2));
		fTitle = new TitleView("month");
		BLayoutBuilder::Group<>(GroupLayout())
			.Add(page->Target(new MetalButton("previous", "",
				page->ActionMessage([this]() { _Move(-1); }),
				B_PLAIN_BUTTON, B_GLYPH_ARROW_BACK)))
			.Add(fTitle, 10)
			.Add(page->Target(new MetalButton("next", "",
				page->ActionMessage([this]() { _Move(1); }),
				B_PLAIN_BUTTON, B_GLYPH_ARROW_FORWARD)));
	}

	void Update()
	{
		BDate date = BDate::CurrentDate(B_LOCAL_TIME);
		BString month;
		BDateFormat().GetMonthName(date.Month(), month, B_FULL_DATE_FORMAT);
		month << " " << date.Year();
		fTitle->SetTitle(month.String());
	}

private:
	void _Move(int32 months)
	{
		BDate date = BDate::CurrentDate(B_LOCAL_TIME);
		date.AddMonths(months);
		BMessage message(H_USER_CHANGE);
		message.AddBool("time", false);
		message.AddInt32("day", date.Day());
		message.AddInt32("month", date.Month());
		message.AddInt32("year", date.Year());
		fWindow.SendMessage(&message);
	}

	BMessenger fWindow;
	TitleView* fTitle;
};


void
TTimeWindow::_SetMobileView(bool mobile)
{
	if (mobile) {
		if (fNavigator == NULL) {
			fNavigator = new FormNavigator(B_TRANSLATE_SYSTEM_NAME("Time"),
				[this]() { return _MobileRoot(); });
			// the clock on the pages moves with the panel's own
			fBaseView->StartWatchingAll(this);
		}
		fMobileMode.Enter(this, fNavigator);
		fNavigator->Refresh();
	} else
		fMobileMode.Leave();
}


FormPage*
TTimeWindow::_MobileRoot()
{
	return new FormPage(B_TRANSLATE_SYSTEM_NAME("Time"), [this](FormPage* page) {
		page->AddSection();
		FormRow* row = page->AddLink(B_TRANSLATE("Date and time"),
			[this]() { return _MobileDateTimePage(); });
		page->TickRow(row, [](FormRow* row) {
			row->SetDetail(now_text(B_MEDIUM_DATE_FORMAT,
				B_SHORT_TIME_FORMAT).String());
		});
		page->AddLink(B_TRANSLATE("Time zone"),
			[this]() { return _MobileZonePage(); },
			[this]() {
				TimeZoneListItem* item = fTimeZoneView->fCurrentZoneItem;
				BString text;
				if (item != NULL && item->HasTimeZone()) {
					text << item->Text() << " ("
						<< offset_text(item->OffsetFromGMT()) << ")";
				} else {
					BTimeZone zone;
					BLocaleRoster::Default()->GetDefaultTimeZone(&zone);
					text << zone.ID() << " ("
						<< offset_text(zone.OffsetFromGMT()) << ")";
				}
				return text;
			});
		page->AddLink(B_TRANSLATE("Network time"),
			[this]() { return _MobileNetworkPage(); },
			[this]() {
				const ::Settings& settings = fNetworkTimeView->fSettings;
				const char* server = settings.GetServer(
					settings.GetDefaultServer());
				return BString(server != NULL ? server : "");
			});
		page->AddLink(B_TRANSLATE("Clock"),
			[this]() { return _MobileClockPage(); },
			[this]() {
				return BString(fClockView->fShowClock->Value() == B_CONTROL_ON
					? B_TRANSLATE("Shown in Deskbar")
					: B_TRANSLATE("Hidden"));
			});

		page->AddSection();
		AddMirrorButton(page, fRevertButton, NULL, true);
		page->AddSpace();
	});
}


FormPage*
TTimeWindow::_MobileDateTimePage()
{
	return new FormPage(B_TRANSLATE("Date and time"), [this](FormPage* page) {
		BMessenger window(this);

		page->AddSection(B_TRANSLATE("Date"));
		FormRow* today = page->AddRow(B_TRANSLATE("Today"), NULL);
		page->TickRow(today, [](FormRow* row) {
			row->SetDetail(now_text(B_FULL_DATE_FORMAT,
				B_SHORT_TIME_FORMAT).String());
		});

		MonthBar* month = new MonthBar(page, window);
		page->AddView(month, false, false);

		BCalendarView* calendar = new BCalendarView("calendar");
		calendar->SetWeekNumberHeaderVisible(false);
		calendar->SetSelectionMessage(new BMessage(kDayChanged));
		calendar->SetInvocationMessage(new BMessage(kDayChanged));
		// the desktop page turns the day into a change of the date
		calendar->SetTarget(fDateTimeView);
		float size = TargetSize();
		calendar->SetExplicitMinSize(BSize(size * 6, size * 5));
		calendar->SetExplicitMaxSize(BSize(size * 11, size * 6.5f));
		BGroupView* holder = new BGroupView(B_HORIZONTAL, 0);
		holder->SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		BLayoutBuilder::Group<>(holder)
			.AddGlue()
			.Add(calendar, 20)
			.AddGlue();
		page->AddView(holder);

		page->AddTicker([month, calendar]() {
			month->Update();
			BDate date = BDate::CurrentDate(B_LOCAL_TIME);
			if (calendar->Date() != date)
				calendar->SetDate(date);
		});

		page->AddSection(B_TRANSLATE("Time"));
		TAnalogClock* clock = new TouchClock();
		BGroupView* clockHolder = new BGroupView(B_HORIZONTAL, 0);
		clockHolder->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		BLayoutBuilder::Group<>(clockHolder)
			.AddGlue()
			.Add(clock)
			.AddGlue();
		page->AddView(clockHolder, true);
		page->AddTicker([clock]() {
			BTime time = BTime::CurrentTime(B_LOCAL_TIME);
			clock->SetTime(time.Hour(), time.Minute(), time.Second());
		});

		auto setTime = [window](const char* field, int32 value) {
			BMessage message(H_USER_CHANGE);
			message.AddBool("time", true);
			message.AddInt32(field, value);
			window.SendMessage(&message);
		};
		page->AddSlider(B_TRANSLATE("Hour"), 0, 23,
			[]() { return BTime::CurrentTime(B_LOCAL_TIME).Hour(); },
			[setTime](int32 value) { setTime("hour", value); },
			[]() {
				BString text;
				text.SetToFormat("%02d",
					BTime::CurrentTime(B_LOCAL_TIME).Hour());
				return text;
			});
		page->AddSlider(B_TRANSLATE("Minute"), 0, 59,
			[]() { return BTime::CurrentTime(B_LOCAL_TIME).Minute(); },
			[setTime](int32 value) { setTime("minute", value); },
			[]() {
				BString text;
				text.SetToFormat("%02d",
					BTime::CurrentTime(B_LOCAL_TIME).Minute());
				return text;
			});
		page->AddSpace();
	});
}


FormPage*
TTimeWindow::_MobileZonePage()
{
	FormPage* zones = new FormPage(B_TRANSLATE("Time zone"),
		[this](FormPage* page) {
		TimeZoneView* view = fTimeZoneView;
		TimeZoneListView* list = view->fZoneList;

		if (page->SearchText()[0] == '\0') {
			page->AddSection(B_TRANSLATE("Hardware clock set to"));
			AddMirrorRadios(page, { view->fLocalTime, view->fGmtTime });
		}

		BString region, country;
		bool regionShown = false;
		for (int32 i = 0; i < list->FullListCountItems(); i++) {
			TimeZoneListItem* item = dynamic_cast<TimeZoneListItem*>(
				list->FullListItemAt(i));
			if (item == NULL)
				continue;
			uint32 level = item->OutlineLevel();
			if (level == 0) {
				region = item->Text();
				regionShown = false;
				continue;
			}
			if (level == 1)
				country = item->Text();
			if (!item->HasTimeZone())
				continue;

			// "Europe/Berlin" -> "Berlin", shown when the row is a country
			BString city(item->ID());
			city.Remove(0, city.FindLast('/') + 1);
			city.ReplaceAll('_', ' ');
			BString detail;
			if (level == 2 && country != item->Text())
				detail << country << " · ";
			if (BString(item->Text()).IFindFirst(city) < 0)
				detail << city << " · ";
			detail << offset_text(item->OffsetFromGMT());
			if (!page->Matches(item->Text()) && !page->Matches(detail)
				&& !page->Matches(region) && !page->Matches(item->ID()))
				continue;
			if (!regionShown) {
				page->AddSection(region.String());
				regionShown = true;
			}
			FormRow* row = page->AddCheck(item->Text(),
				[view, item]() { return view->fCurrentZoneItem == item; },
				[view, list, item]() {
					for (BListItem* super = list->Superitem(item);
							super != NULL; super = list->Superitem(super)) {
						list->Expand(super);
					}
					list->Select(list->IndexOf(item));
					list->ScrollToSelection();
					BMessenger(view).SendMessage(H_SET_TIME_ZONE);
				});
			row->SetDetail(detail.String());
		}
		page->AddSpace();
	});
	zones->SetSearchable(B_TRANSLATE("Search time zones"), 150000);
	return zones;
}


FormPage*
TTimeWindow::_MobileNetworkPage()
{
	return new FormPage(B_TRANSLATE("Network time"), [this](FormPage* page) {
		NetworkTimeView* view = fNetworkTimeView;

		page->AddSection();
		AddMirrorSwitch(page, view->fSynchronizeAtBootCheckBox);
		AddMirrorSwitch(page, view->fTryAllServersCheckBox);
		page->AddRow("", [view]() { view->fSynchronizeButton->Invoke(); },
			[view](FormRow* row) {
				row->SetTitle(view->fSynchronizeButton->Label());
			});

		page->AddSection(B_TRANSLATE("Servers"));
		const ::Settings& settings = view->fSettings;
		const char* server;
		for (int32 i = 0; (server = settings.GetServer(i)) != NULL; i++) {
			page->AddCheck(server,
				[view, i]() {
					return view->fSettings.GetDefaultServer() == i;
				},
				[view, i]() { view->fServerListView->Select(i); });
		}

		page->AddSection();
		page->AddTextField(B_TRANSLATE("New server"),
			[this]() { return fMobileServer; },
			[this](const char* text) { fMobileServer = text; });
		page->AddButton(B_TRANSLATE("Add server"), [this, view, page]() {
			view->fServerTextControl->SetText(fMobileServer.String());
			BMessenger(view).SendMessage(kMsgAddServer);
			fMobileServer = "";
			// the list is filled again once the server is in it
			BMessenger(page).SendMessage(kMsgSearch);
		}, [this]() { return !fMobileServer.IsEmpty(); });
		page->AddButton(B_TRANSLATE("Remove chosen server"),
			[view, page]() {
				view->fRemoveButton->Invoke();
				BMessenger(page).SendMessage(kMsgSearch);
			},
			[view]() { return view->fServerListView->CountItems() > 1; },
			true);
		page->AddButton(view->fResetButton->Label(), [view, page]() {
			view->fResetButton->Invoke();
			BMessenger(page).SendMessage(kMsgSearch);
		});
		page->AddSpace();
	});
}


FormPage*
TTimeWindow::_MobileClockPage()
{
	return new FormPage(B_TRANSLATE("Clock"), [this](FormPage* page) {
		ClockView* view = fClockView;
		page->AddSection();
		AddMirrorSwitch(page, view->fShowClock);
		page->AddSection(B_TRANSLATE("Deskbar clock"));
		AddMirrorSwitch(page, view->fShowSeconds);
		AddMirrorSwitch(page, view->fShowDayOfWeek);
		AddMirrorSwitch(page, view->fShowTimeZone);
		page->AddSpace();
	});
}
