/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


//! The touch layout of Locale under air/OS Mobile (see MobileKit.h).


#include "LocaleWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <FormattingConventions.h>
#include <Language.h>
#include <MobileKit.h>
#include <RadioButton.h>
#include <StringView.h>

#include "FormatSettingsView.h"
#include "LanguageListView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Locale mobile"


using namespace BMobileKit::Settings;


enum {
	kMoveUp = 1,
	kMoveDown,
	kMoveToTop,
	kRemove
};


void
LocaleWindow::_SetMobileView(bool mobile)
{
	if (mobile) {
		if (fNavigator == NULL) {
			fNavigator = new FormNavigator(B_TRANSLATE_SYSTEM_NAME("Locale"),
				[this]() { return _MobileRoot(); });
		}
		fMobileMode.Enter(this, fNavigator);
		fNavigator->Refresh();
	} else
		fMobileMode.Leave();
}


FormPage*
LocaleWindow::_MobileRoot()
{
	return new FormPage(B_TRANSLATE_SYSTEM_NAME("Locale"),
		[this](FormPage* page) {
		page->AddSection(B_TRANSLATE("Language"));
		page->AddLink(B_TRANSLATE("Preferred languages"),
			[this]() { return _MobileLanguagesPage(); },
			[this]() {
				BStringItem* item = dynamic_cast<BStringItem*>(
					fPreferredListView->ItemAt(0));
				BString detail(item != NULL ? item->Text() : "");
				int32 more = fPreferredListView->CountItems() - 1;
				if (more > 0) {
					BString text(B_TRANSLATE("%first% and %count% more"));
					BString count;
					count << more;
					text.ReplaceFirst("%first%", detail);
					text.ReplaceFirst("%count%", count);
					detail = text;
				}
				return detail;
			});

		page->AddSection(B_TRANSLATE("Formatting"));
		page->AddLink(B_TRANSLATE("Region"),
			[this]() { return _MobileRegionPage(); },
			[this]() {
				BStringItem* item = dynamic_cast<BStringItem*>(
					fConventionsListView->ItemAt(
						fConventionsListView->CurrentSelection()));
				return BString(item != NULL ? item->Text() : "");
			});
		page->AddLink(B_TRANSLATE("Formats"),
			[this]() { return _MobileFormatsPage(); },
			[this]() {
				return BString(fFormatView->f24HourRadioButton->Value()
					== B_CONTROL_ON ? B_TRANSLATE("24 hour")
						: B_TRANSLATE("12 hour"));
			});
		page->AddText(B_TRANSLATE("Which key the keyboard shortcuts use is "
			"set in Keymap."));

		page->AddSection();
		AddMirrorButton(page, fDefaultsButton);
		AddMirrorButton(page, fRevertButton, NULL, true);
		page->AddSpace();
	});
}


/*!	The preferred languages in their order. A tap on one offers to move or
	remove it; the last section adds another.
*/
FormPage*
LocaleWindow::_MobileLanguagesPage()
{
	return new FormPage(B_TRANSLATE("Preferred languages"),
		[this](FormPage* page) {
		page->AddSection(B_TRANSLATE("In order of preference"));
		int32 count = fPreferredListView->CountItems();
		for (int32 i = 0; i < count; i++) {
			LanguageListItem* item = static_cast<LanguageListItem*>(
				fPreferredListView->ItemAt(i));
			BString id(item->ID());
			BString name(item->Text());
			FormRow* row = page->AddRow(name.String(),
				[this, id, name, i, count]() {
					ActionSheet* sheet = new ActionSheet(this, name.String());
					BMessage action(kMsgMobileLanguage);
					action.AddString("id", id);
					if (i > 1) {
						action.SetInt32("move", kMoveToTop);
						sheet->AddAction(B_TRANSLATE("Move to top"), action);
					}
					if (i > 0) {
						action.SetInt32("move", kMoveUp);
						sheet->AddAction(B_TRANSLATE("Move up"), action);
					}
					if (i < count - 1) {
						action.SetInt32("move", kMoveDown);
						sheet->AddAction(B_TRANSLATE("Move down"), action);
					}
					if (count > 1) {
						action.SetInt32("move", kRemove);
						sheet->AddAction(B_TRANSLATE("Remove"), action,
							B_ACTION_DESTRUCTIVE);
					}
					sheet->Open();
				});
			if (i == 0)
				row->SetDetail(B_TRANSLATE("Used first"));
		}

		page->AddSection();
		page->AddLink(B_TRANSLATE("Add a language"),
			[this]() { return _MobileAddLanguagePage(); });
		page->AddText(B_TRANSLATE("Applications use the first language they "
			"are translated to."));
		page->AddSpace();
	});
}


//! Moves or removes a preferred language, as an action sheet asked.
void
LocaleWindow::_MobileLanguageAction(BMessage* message)
{
	const char* id = message->GetString("id", NULL);
	int32 index = -1;
	if (id == NULL
		|| fPreferredListView->ItemForLanguageID(id, &index) == NULL
		|| index < 0) {
		return;
	}

	int32 count = fPreferredListView->CountItems();
	int32 target = index;
	switch (message->GetInt32("move", 0)) {
		case kMoveUp:
			target = index - 1;
			break;
		case kMoveDown:
			target = index + 1;
			break;
		case kMoveToTop:
			target = 0;
			break;
		case kRemove:
			if (count > 1) {
				delete fPreferredListView->RemoveItem(index);
				_PreferredLanguagesChanged();
				_SettingsChanged();
			}
			target = -1;
			break;
	}
	if (target >= 0 && target < count && target != index) {
		BListItem* item = fPreferredListView->RemoveItem(index);
		fPreferredListView->AddItem(item, target);
		_PreferredLanguagesChanged();
		_SettingsChanged();
	}
	if (fNavigator != NULL)
		fNavigator->Rebuild();
}


//! The languages that can be added, with their regional variants.
FormPage*
LocaleWindow::_MobileAddLanguagePage()
{
	FormPage* page = new FormPage(B_TRANSLATE("Add a language"),
		[this](FormPage* page) {
		page->AddSection();
		for (int32 i = 0; i < fLanguageListView->FullListCountItems(); i++) {
			LanguageListItem* item = static_cast<LanguageListItem*>(
				fLanguageListView->FullListItemAt(i));
			// native names; the name in the system language matches too
			BString name;
			BLanguage(item->ID().String()).GetName(name);
			if (!page->Matches(item->Text()) && !page->Matches(name)
				&& !page->Matches(item->ID().String())) {
				continue;
			}
			bool variant = fLanguageListView->Superitem(item) != NULL;
			FormRow* row = page->AddRow(item->Text(), [this, item]() {
					if (!item->IsEnabled())
						return;
					_InsertPreferredLanguage(item);
					_SettingsChanged();
					if (fNavigator != NULL) {
						fNavigator->Back();
						fNavigator->Rebuild();
					}
				},
				[item](FormRow* row) {
					row->SetEnabled(item->IsEnabled());
				});
			if (variant)
				row->SetDetail(item->ID().String());
		}
		page->AddSpace();
	});
	page->SetSearchable(B_TRANSLATE("Search languages"), 150000);
	return page;
}


//! The formatting conventions of a region, as a check list.
FormPage*
LocaleWindow::_MobileRegionPage()
{
	FormPage* page = new FormPage(B_TRANSLATE("Region"),
		[this](FormPage* page) {
		page->AddSection();
		for (int32 i = 0; i < fConventionsListView->FullListCountItems();
				i++) {
			LanguageListItem* item = static_cast<LanguageListItem*>(
				fConventionsListView->FullListItemAt(i));
			if (!page->Matches(item->Text())
				&& !page->Matches(item->ID().String())) {
				continue;
			}
			page->AddCheck(item->Text(),
				[this, item]() {
					return fConventionsListView->ItemAt(
						fConventionsListView->CurrentSelection()) == item;
				},
				[this, item]() {
					BListItem* superitem
						= fConventionsListView->Superitem(item);
					if (superitem != NULL && !superitem->IsExpanded())
						fConventionsListView->Expand(superitem);
					fConventionsListView->Select(
						fConventionsListView->IndexOf(item));
					fConventionsListView->ScrollToSelection();
				});
		}
		page->AddSpace();
	});
	page->SetSearchable(B_TRANSLATE("Search regions"), 150000);
	return page;
}


//! The clock, the names and examples of the region's formats.
FormPage*
LocaleWindow::_MobileFormatsPage()
{
	return new FormPage(B_TRANSLATE("Formats"), [this](FormPage* page) {
		FormatSettingsView* view = fFormatView;

		page->AddSection(B_TRANSLATE("Clock"));
		AddMirrorRadios(page,
			{ view->f24HourRadioButton, view->f12HourRadioButton });

		page->AddSection(B_TRANSLATE("Names"));
		AddMirrorSwitch(page, view->fUseLanguageStringsCheckBox,
			B_TRANSLATE("Month and day names from language"));
		AddMirrorSwitch(page, view->fFilesystemTranslationCheckbox,
			B_TRANSLATE("Translate application and folder names"));

		page->AddSection(B_TRANSLATE("Examples"));
		struct Example {
			const char* title;
			BStringView* view;
		};
		const Example examples[] = {
			{ B_TRANSLATE("Date"), view->fLongDateExampleView },
			{ B_TRANSLATE("Short date"), view->fShortDateExampleView },
			{ B_TRANSLATE("Time"), view->fMediumTimeExampleView },
			{ B_TRANSLATE("Number"), view->fPositiveNumberExampleView },
			{ B_TRANSLATE("Currency"), view->fPositiveMonetaryExampleView },
		};
		for (const Example& example : examples) {
			BStringView* source = example.view;
			page->AddRow(example.title, NULL, [source](FormRow* row) {
				row->SetDetail(source->Text());
			});
		}
		page->AddSpace();
	});
}
