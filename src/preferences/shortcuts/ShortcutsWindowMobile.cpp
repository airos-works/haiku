/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


//! The touch layout of Shortcuts under air/OS Mobile (see
//! MobileKit.h).


#include "ShortcutsWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <ColumnListView.h>
#include <TextControl.h>

#include "KeyInfos.h"
#include "MetaKeyStateMap.h"
#include "ShortcutsSpec.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Shortcuts mobile"


using namespace BMobileKit::Settings;


//! "Left Shift+Control+F1": the modifiers and the key of a shortcut.
static BString
shortcut_keys(const ShortcutsSpec* spec)
{
	BString keys;
	for (int32 i = 0; i < ShortcutsSpec::NUM_META_COLUMNS; i++) {
		MetaKeyStateMap& map = GetNthKeyMap(i);
		// GetCellText() leaves out "(None)"
		const char* state = spec->GetCellText(i);
		if (state == NULL || state[0] == '\0')
			continue;
		if (keys.Length() > 0)
			keys << "+";
		// "Either" adds nothing to the modifier's name
		if (strcmp(state, map.GetNthStateDesc(1)) != 0)
			keys << state << " ";
		keys << ShortcutsSpec::GetColumnName(i);
	}
	const char* key = spec->GetCellText(ShortcutsSpec::KEY_COLUMN_INDEX);
	if (keys.Length() > 0)
		keys << "+";
	if (key != NULL && key[0] != '\0')
		keys << key;
	else
		keys << B_TRANSLATE("(no key)");
	return keys;
}


void
ShortcutsWindow::_SetMobileView(bool mobile)
{
	if (mobile) {
		if (fNavigator == NULL) {
			fNavigator = new FormNavigator(B_TRANSLATE_SYSTEM_NAME("Shortcuts"),
				[this]() { return _MobileRoot(); });
		}
		fMobileMode.Enter(this, fNavigator);
		fNavigator->Refresh();
	} else
		fMobileMode.Leave();
}


bool
ShortcutsWindow::_MobileHasSpec(ShortcutsSpec* spec)
{
	return spec != NULL && fColumnListView->IndexOf(spec) >= 0;
}


//! A modifier's state, "(None)" included.
BString
ShortcutsWindow::_MobileModifierState(ShortcutsSpec* spec, int32 column)
{
	const char* state = spec->GetCellText(column);
	if (state == NULL || state[0] == '\0')
		return BString(GetNthKeyMap(column).GetNthStateDesc(0));
	return BString(state);
}


//! A change made on a shortcut's page, shown in the list and saved later.
void
ShortcutsWindow::_MobileSpecChanged(ShortcutsSpec* spec)
{
	fColumnListView->UpdateRow(spec);
	_MarkKeySetModified();
}


FormPage*
ShortcutsWindow::_MobileRoot()
{
	return new FormPage(B_TRANSLATE_SYSTEM_NAME("Shortcuts"),
		[this](FormPage* page) {
		page->AddSection(B_TRANSLATE("Shortcuts"));
		for (int32 i = 0; i < fColumnListView->CountRows(); i++) {
			ShortcutsSpec* spec
				= dynamic_cast<ShortcutsSpec*>(fColumnListView->RowAt(i));
			if (spec == NULL)
				continue;
			FormRow* row = page->AddLink(shortcut_keys(spec).String(),
				[this, spec]() { return _MobileSpecPage(spec); },
				[this, spec]() {
					if (!_MobileHasSpec(spec))
						return BString();
					const char* command = spec->GetCellText(
						ShortcutsSpec::STRING_COLUMN_INDEX);
					return BString(command != NULL && command[0] != '\0'
						? command : B_TRANSLATE("(no command)"));
				});
			page->TickRow(row, [this, spec](FormRow* row) {
				if (_MobileHasSpec(spec))
					row->SetTitle(shortcut_keys(spec).String());
			});
		}

		page->AddSection();
		page->AddRow(B_TRANSLATE("Add new shortcut"), [this, page]() {
			// a blank one, not a copy of the selected one
			fColumnListView->DeselectAll();
			_AddNewSpec(NULL);
			ShortcutsSpec* spec = dynamic_cast<ShortcutsSpec*>(
				fColumnListView->CurrentSelection());
			fNavigator->Rebuild();
			if (spec != NULL) {
				fNavigator->Open(page,
					[this, spec]() { return _MobileSpecPage(spec); });
			}
		}, NULL, B_ROW_CHEVRON);
		AddMirrorButton(page, fSaveButton);
		page->AddRow(B_TRANSLATE("Revert to saved"),
			[this]() { PostMessage(REVERT_KEYSET); });
		page->AddText(B_TRANSLATE("Shortcuts work once they are saved."));
		page->AddSpace();
	});
}


//! A shortcut: its modifiers, its key and the command it runs.
FormPage*
ShortcutsWindow::_MobileSpecPage(ShortcutsSpec* spec)
{
	return new FormPage(B_TRANSLATE("Shortcut"), [this, spec](FormPage* page) {
		if (!_MobileHasSpec(spec)) {
			page->AddText(B_TRANSLATE("This shortcut was removed."));
			return;
		}
		// the desktop list's selection is the shortcut the panel's own
		// commands (remove, choose an application) work on
		page->AddUpdate([this, spec]() {
			if (_MobileHasSpec(spec)
				&& fColumnListView->CurrentSelection() != spec) {
				fColumnListView->DeselectAll();
				fColumnListView->AddToSelection(spec);
				fColumnListView->ScrollTo(spec);
				PostMessage(HOTKEY_ITEM_SELECTED);
			}
		});

		page->AddSection(B_TRANSLATE("Keys"));
		for (int32 column = 0; column < ShortcutsSpec::NUM_META_COLUMNS;
				column++) {
			page->AddLink(ShortcutsSpec::GetColumnName(column),
				[this, spec, column]() {
					return _MobileModifierPage(spec, column);
				},
				[this, spec, column]() {
					return _MobileHasSpec(spec)
						? _MobileModifierState(spec, column) : BString();
				});
		}
		page->AddLink(B_TRANSLATE("Key"),
			[this, spec]() { return _MobileKeyPage(spec); },
			[this, spec]() {
				return BString(_MobileHasSpec(spec) ? spec->GetCellText(
					ShortcutsSpec::KEY_COLUMN_INDEX) : "");
			});

		page->AddSection(B_TRANSLATE("Command"));
		page->AddTextField(NULL,
			[this, spec]() {
				return BString(_MobileHasSpec(spec) ? spec->GetCellText(
					ShortcutsSpec::STRING_COLUMN_INDEX) : "");
			},
			[this, spec](const char* text) {
				if (_MobileHasSpec(spec)
					&& spec->ProcessColumnTextString(
						ShortcutsSpec::STRING_COLUMN_INDEX, text)) {
					_MobileSpecChanged(spec);
				}
			});
		page->AddRow(B_TRANSLATE("Choose an application" B_UTF8_ELLIPSIS),
			[this, spec]() {
				if (!_MobileHasSpec(spec))
					return;
				// as the command column's "(Choose application with file
				// requester)" item
				BMessage message(HOTKEY_ITEM_MODIFIED);
				message.AddInt32("row", fColumnListView->IndexOf(spec));
				message.AddInt32("column",
					ShortcutsSpec::STRING_COLUMN_INDEX);
				message.AddString("text", "(C");
				PostMessage(&message);
			}, NULL, B_ROW_CHEVRON);
		page->AddText(B_TRANSLATE("A command is a program with its arguments, "
			"or one of the shortcut filter's own commands such as "
			"*InsertString \"text\" or *Beep."));

		page->AddSection();
		page->AddButton(B_TRANSLATE("Remove shortcut"), [this, spec]() {
			if (!_MobileHasSpec(spec))
				return;
			fColumnListView->DeselectAll();
			fColumnListView->AddToSelection(spec);
			PostMessage(REMOVE_HOTKEY_ITEM);
			fNavigator->Back();
		}, NULL, true);
		page->AddSpace();
	});
}


//! The states of one modifier: none, either, left, right or both.
FormPage*
ShortcutsWindow::_MobileModifierPage(ShortcutsSpec* spec, int32 column)
{
	return new FormPage(ShortcutsSpec::GetColumnName(column),
		[this, spec, column](FormPage* page) {
		if (!_MobileHasSpec(spec))
			return;
		MetaKeyStateMap& map = GetNthKeyMap(column);
		page->AddSection();
		for (int32 i = 0; i < map.GetNumStates(); i++) {
			BString state(map.GetNthStateDesc(i));
			page->AddCheck(state.String(),
				[this, spec, column, state]() {
					return _MobileHasSpec(spec)
						&& state == _MobileModifierState(spec, column);
				},
				[this, spec, column, state]() {
					if (!_MobileHasSpec(spec))
						return;
					// a click steps through the states
					MetaKeyStateMap& map = GetNthKeyMap(column);
					for (int32 i = 0; i < map.GetNumStates()
							&& state != _MobileModifierState(spec, column);
							i++) {
						spec->ProcessColumnMouseClick(column);
					}
					_MobileSpecChanged(spec);
				});
		}
		page->AddSpace();
	});
}


//! The keys a shortcut can use, as the key column's menu lists them.
FormPage*
ShortcutsWindow::_MobileKeyPage(ShortcutsSpec* spec)
{
	FormPage* page = new FormPage(B_TRANSLATE("Key"),
		[this, spec](FormPage* page) {
		if (!_MobileHasSpec(spec))
			return;
		page->AddSection();
		for (int32 i = 0; i < GetNumKeyIndices(); i++) {
			const char* name = GetKeyName(i);
			if (name == NULL || !page->Matches(name))
				continue;
			BString key(name);
			page->AddCheck(name,
				[this, spec, key]() {
					return _MobileHasSpec(spec) && key == spec->GetCellText(
						ShortcutsSpec::KEY_COLUMN_INDEX);
				},
				[this, spec, key]() {
					if (_MobileHasSpec(spec)
						&& spec->ProcessColumnTextString(
							ShortcutsSpec::KEY_COLUMN_INDEX, key.String())) {
						_MobileSpecChanged(spec);
					}
				});
		}
		page->AddSpace();
	});
	page->SetSearchable(B_TRANSLATE("Search keys"), 150000);
	return page;
}
