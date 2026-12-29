/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


//! The touch layout of Keymap under air/OS Mobile (see MobileKit.h).


#include "KeymapWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <Menu.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <TextControl.h>

#include "KeyboardLayoutView.h"
#include "KeymapApplication.h"
#include "KeymapListItem.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Keymap mobile"


using namespace BMobileKit::Settings;


void
KeymapWindow::_SetMobileView(bool mobile)
{
	if (mobile) {
		if (fNavigator == NULL) {
			fNavigator = new FormNavigator(B_TRANSLATE_SYSTEM_NAME("Keymap"),
				[this]() { return _MobileRoot(); });
		}
		fMobileMode.Enter(this, fNavigator);
		fNavigator->Refresh();
	} else
		fMobileMode.Leave();
}


//! The name of the keymap in use, as the lists show it.
BString
KeymapWindow::_MobileKeymapName()
{
	KeymapListItem* item = dynamic_cast<KeymapListItem*>(
		fSystemListView->ItemAt(fSystemListView->CurrentSelection()));
	if (item == NULL) {
		int32 index = fUserListView->CurrentSelection();
		if (index > 0) {
			item = dynamic_cast<KeymapListItem*>(
				fUserListView->ItemAt(index));
		}
	}
	if (item == NULL)
		return BString(B_TRANSLATE("Custom"));
	return BString(item->Text());
}


FormPage*
KeymapWindow::_MobileRoot()
{
	return new FormPage(B_TRANSLATE_SYSTEM_NAME("Keymap"),
		[this](FormPage* page) {
		page->AddSection(B_TRANSLATE("Keyboard"));
		page->AddLink(B_TRANSLATE("Keymap"),
			[this]() { return _MobileKeymapPage(); },
			[this]() { return _MobileKeymapName(); });
		page->AddLink(B_TRANSLATE("Keyboard layout"),
			[this]() {
				return MakeMenuPage(B_TRANSLATE("Keyboard layout"),
					fLayoutMenu);
			},
			[this]() {
				BString name;
				BMenuItem* item = fLayoutMenu->FindMarked();
				for (int32 i = 0; item == NULL
						&& i < fLayoutMenu->CountItems(); i++) {
					BMenu* submenu = fLayoutMenu->SubmenuAt(i);
					if (submenu != NULL)
						item = submenu->FindMarked();
				}
				if (item != NULL)
					name = item->Label();
				return name;
			});
		page->AddLink(B_TRANSLATE("Dead keys"),
			[this]() { return _MobileDeadKeysPage(); });

		// Locale's "keyboard shortcuts" setting: which key the shortcuts use
		page->AddSection(B_TRANSLATE("Shortcut keys"));
		page->AddSwitch(B_TRANSLATE("Windows/Linux shortcut keys"),
			[this]() {
				return fCurrentMap.KeyForModifier(B_LEFT_COMMAND_KEY) == 0x5c
					&& fCurrentMap.KeyForModifier(B_LEFT_CONTROL_KEY) == 0x5d;
			},
			[this](bool) { fSwitchShortcutsButton->Invoke(); });
		page->AddText(B_TRANSLATE("Haiku mode uses the key beside the space "
			"bar (Alt) for shortcuts, Windows/Linux mode uses Ctrl."));

		page->AddSection();
		page->AddLink(B_TRANSLATE("Modifier keys"),
			[this]() { return _MobileModifiersPage(); });
		page->AddRow(B_TRANSLATE("Open keymap" B_UTF8_ELLIPSIS),
			[this]() { PostMessage(kMsgMenuFileOpen); },
			NULL, B_ROW_CHEVRON);
		page->AddRow(B_TRANSLATE("Save keymap as" B_UTF8_ELLIPSIS),
			[this]() { PostMessage(kMsgMenuFileSaveAs); },
			NULL, B_ROW_CHEVRON);

		page->AddSection();
		AddMirrorButton(page, fDefaultsButton);
		AddMirrorButton(page, fRevertButton, NULL, true);
		page->AddSpace();
	});
}


FormPage*
KeymapWindow::_MobileKeymapPage()
{
	FormPage* page = new FormPage(B_TRANSLATE("Keymap"),
		[this](FormPage* page) {
		if (!fNavigator->IsPhone() && page->SearchText()[0] == '\0') {
			// a tablet has room for the keyboard, to try the keymap on
			page->AddSection(B_TRANSLATE("Preview"));
			KeyboardLayoutView* preview
				= new KeyboardLayoutView("mobile layout");
			preview->SetEditable(false);
			preview->SetKeymap(&fCurrentMap);
			preview->SetKeyboardLayout(
				fKeyboardLayoutView->GetKeyboardLayout());
			float target = BMobileKit::TargetSize();
			preview->SetExplicitMinSize(BSize(target * 10, target * 4));
			preview->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, target * 5));
			page->AddView(preview, true);
			BTextControl* sample = page->AddTextField(
				B_TRANSLATE("Sample and clipboard"),
				[this]() { return fMobileSample; },
				[this](const char* text) { fMobileSample = text; });
			preview->SetTarget(BMessenger(sample->TextView()));
			page->AddUpdate([this, preview]() {
				preview->SetKeyboardLayout(
					fKeyboardLayoutView->GetKeyboardLayout());
			});
		}

		BListView* lists[] = { fSystemListView, fUserListView };
		const char* headings[] = { B_TRANSLATE("System keymaps"),
			B_TRANSLATE("Saved keymaps") };
		for (int32 list = 0; list < 2; list++) {
			BListView* view = lists[list];
			bool first = true;
			// the user list starts with "(Current)", the map in use
			for (int32 i = list == 1 ? 1 : 0; i < view->CountItems(); i++) {
				BStringItem* item
					= dynamic_cast<BStringItem*>(view->ItemAt(i));
				if (item == NULL || !page->Matches(item->Text()))
					continue;
				if (first)
					page->AddSection(headings[list]);
				first = false;
				page->AddCheck(item->Text(),
					[view, i]() { return view->CurrentSelection() == i; },
					[view, i]() {
						view->Select(i);
						view->ScrollToSelection();
					});
			}
		}
		page->AddSpace();
	});
	page->SetSearchable(B_TRANSLATE("Search keymaps"), 150000);
	return page;
}


namespace {

//! A modifier role and the key map fields that hold its keys.
struct ModifierRole {
	const char*	name;
	uint32		left;
	uint32		right;		// 0: one key only (Caps Lock)
	const char*	leftField;
	const char*	rightField;
};

//! A key that can take a role, as the Modifier keys window offers them.
struct ModifierKey {
	const char*	name;
	uint32		left;
	uint32		right;
};

static const ModifierRole kRoles[] = {
	{ B_TRANSLATE_MARK("Caps Lock"), B_CAPS_LOCK, 0, "caps_key", NULL },
	{ B_TRANSLATE_MARK("Shift"), B_LEFT_SHIFT_KEY, B_RIGHT_SHIFT_KEY,
		"left_shift_key", "right_shift_key" },
	{ B_TRANSLATE_MARK("Control"), B_LEFT_CONTROL_KEY, B_RIGHT_CONTROL_KEY,
		"left_control_key", "right_control_key" },
	{ B_TRANSLATE_MARK("Option"), B_LEFT_OPTION_KEY, B_RIGHT_OPTION_KEY,
		"left_option_key", "right_option_key" },
	{ B_TRANSLATE_MARK("Command"), B_LEFT_COMMAND_KEY, B_RIGHT_COMMAND_KEY,
		"left_command_key", "right_command_key" },
};

static const ModifierKey kKeys[] = {
	{ B_TRANSLATE_MARK("Caps Lock key"), 0x3b, 0x3b },
	{ B_TRANSLATE_MARK("Shift key"), 0x4b, 0x56 },
	{ B_TRANSLATE_MARK("Ctrl key"), 0x5c, 0x60 },
	{ B_TRANSLATE_MARK("Win/Cmd key"), 0x66, 0x67 },
	{ B_TRANSLATE_MARK("Alt/Opt key"), 0x5d, 0x5f },
	{ B_TRANSLATE_MARK("Disabled"), 0, 0 },
};

}	// namespace


//! The key a modifier role uses now.
static int32
modifier_key(Keymap& keymap, const ModifierRole& role)
{
	uint32 code = keymap.KeyForModifier(role.left);
	for (int32 i = 0; i < (int32)B_COUNT_OF(kKeys); i++) {
		if (kKeys[i].left == code)
			return i;
	}
	return -1;
}


/*!	The modifier roles and the keys that take them. A choice is applied as
	the Modifier keys window applies it (without its OK button).
*/
FormPage*
KeymapWindow::_MobileModifiersPage()
{
	return new FormPage(B_TRANSLATE("Modifier keys"), [this](FormPage* page) {
		page->AddSection(B_TRANSLATE("Role"));
		for (int32 r = 0; r < (int32)B_COUNT_OF(kRoles); r++) {
			page->AddLink(B_TRANSLATE_NOCOLLECT(kRoles[r].name), [this, r]() {
				const ModifierRole& role = kRoles[r];
				return new FormPage(B_TRANSLATE_NOCOLLECT(role.name),
					[this, r](FormPage* page) {
					page->AddSection(B_TRANSLATE("Key"));
					for (int32 k = 0; k < (int32)B_COUNT_OF(kKeys); k++) {
						page->AddCheck(B_TRANSLATE_NOCOLLECT(kKeys[k].name),
							[this, r, k]() {
								return modifier_key(fCurrentMap, kRoles[r])
									== k;
							},
							[this, r, k]() {
								const ModifierRole& role = kRoles[r];
								const ModifierKey& key = kKeys[k];
								BMessage message(kMsgUpdateModifierKeys);
								if (key.left == 0)
									message.AddBool("unset", true);
								message.AddUInt32(role.leftField, key.left);
								if (role.rightField != NULL) {
									message.AddUInt32(role.rightField,
										key.right);
								}
								PostMessage(&message);
							});
					}
					page->AddSpace();
				});
			}, [this, r]() {
				int32 key = modifier_key(fCurrentMap, kRoles[r]);
				return BString(key >= 0
					? B_TRANSLATE_NOCOLLECT(kKeys[key].name) : "");
			});
		}
		page->AddText(B_TRANSLATE("Give each role its own key. Revert on "
			"the Keymap page undoes the change."));
		page->AddSpace();
	});
}


FormPage*
KeymapWindow::_MobileDeadKeysPage()
{
	return new FormPage(B_TRANSLATE("Dead keys"), [this](FormPage* page) {
		BMenu* menus[] = { fAcuteMenu, fCircumflexMenu, fDiaeresisMenu,
			fGraveMenu, fTildeMenu };
		for (BMenu* menu : menus) {
			page->AddSection(menu->Name());
			for (int32 i = 0; i < menu->CountItems(); i++) {
				BMenuItem* item = menu->ItemAt(i);
				page->AddCheck(item->Label(),
					[item]() { return item->IsMarked(); },
					[item]() { InvokeItem(item); });
			}
		}
		page->AddText(B_TRANSLATE("A dead key adds its accent to the next "
			"letter typed."));
		page->AddSpace();
	});
}
