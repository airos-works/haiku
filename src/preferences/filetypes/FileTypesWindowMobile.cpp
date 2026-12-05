/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 *
 * The touch presentation of FileTypes under air/OS Mobile. Phone: the
 * groups of file types (supertypes), a tap pushes the group's types, and a
 * tap on a type pushes its page: name, description, preferred application,
 * extensions, recognition rule, extra attributes and Remove. Text is edited
 * on a page of its own. Tablet: the groups and types beside the chosen
 * type. The rows work the desktop controls or the type itself, and the
 * window follows the MIME database as on the desktop.
 */


#include "FileTypesWindow.h"

#include <Application.h>
#include <Bitmap.h>
#include <Button.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <TextControl.h>

#include "AttributeListView.h"
#include "FileTypes.h"
#include "MimeTypeListView.h"
#include "StringView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "FileTypes Window"


using namespace BMobileKit;
using namespace BMobileKit::Settings;


static const uint32 kMsgMobileShow = 'mShw';
static const uint32 kMsgMobileRebuild = 'mRbd';
static const uint32 kMsgMobileRefresh = 'mRfs';
static const uint32 kMsgMobileEditDone = 'mEdD';
static const uint32 kMsgMobilePreferred = 'mPrf';
static const uint32 kMsgMobilePreferredChosen = 'mPrc';
static const uint32 kMsgMobileForward = 'mFwd';
static const uint32 kMsgMobileExtension = 'mExt';
static const uint32 kMsgMobileRemoveExtension = 'mRxt';
static const uint32 kMsgMobileAttribute = 'mAtt';
static const uint32 kMsgMobileRemoveType = 'mRty';
static const uint32 kMsgMobileRemoveTypeConfirmed = 'mRtc';


static BMessage*
ShowMessage(const char* supertype, const char* type, int32 edit = 0)
{
	BMessage* message = new BMessage(kMsgMobileShow);
	message->AddString("supertype", supertype != NULL ? supertype : "");
	message->AddString("type", type != NULL ? type : "");
	message->AddInt32("edit", edit);
	return message;
}


static BMessage*
Forward(BMessage* desktopMessage)
{
	BMessage* message = new BMessage(kMsgMobileForward);
	if (desktopMessage != NULL)
		message->AddMessage("message", desktopMessage);
	return message;
}


void
FileTypesWindow::_SetMobileView(bool mobile)
{
	if (mobile == fPresentation.IsMobile())
		return;

	if (mobile) {
		// open with the type chosen on the desktop
		fMobileTypeName = fCurrentType.Type() != NULL
			? fCurrentType.Type() : "";
		fMobileSupertype = "";
		if (!fMobileTypeName.IsEmpty()) {
			BMimeType super;
			if (fCurrentType.GetSupertype(&super) == B_OK)
				fMobileSupertype = super.Type();
			else
				fMobileSupertype = fMobileTypeName;
		}
		fMobileEdit = kMobileEditNone;
		_RebuildMobile();
	} else {
		fMobileNavigation = NULL;
		fMobileSupertypes = NULL;
		fMobileTypes = NULL;
		fMobileType = NULL;
		fMobileEditControl = NULL;
		fPresentation.Leave();
		if (!fMobileTypeName.IsEmpty())
			fTypeListView->SelectType(fMobileTypeName);
	}
}


void
FileTypesWindow::FrameResized(float width, float height)
{
	BWindow::FrameResized(width, height);
	if (fPresentation.NeedsRebuild(this))
		PostMessage(kMsgMobileRebuild);
}


void
FileTypesWindow::_SelectMobileType()
{
	if (!fMobileTypeName.IsEmpty()
		&& (fCurrentType.Type() == NULL
			|| fMobileTypeName.ICompare(fCurrentType.Type()) != 0)) {
		// show the type in the desktop list and controls
		fTypeListView->SelectType(fMobileTypeName);
		BMimeType type(fMobileTypeName);
		_SetType(&type);
	}
}


void
FileTypesWindow::_RebuildMobile()
{
	float supertypesTop = fMobileSupertypes != NULL
		? fMobileSupertypes->Bounds().top : 0;
	float typesTop = fMobileTypes != NULL ? fMobileTypes->Bounds().top : 0;
	fMobileNavigation = NULL;
	fMobileSupertypes = NULL;
	fMobileTypes = NULL;
	fMobileType = NULL;
	fMobileEditControl = NULL;

	_SelectMobileType();

	bool phone = IsPhone(this);
	BView* root;
	if (phone) {
		fMobileNavigation = new NavigationView("mobile");
		fMobileNavigation->Push(_BuildMobileSupertypes(true));
		if (!fMobileSupertype.IsEmpty())
			fMobileNavigation->Push(_BuildMobileTypes(true));
		if (!fMobileTypeName.IsEmpty())
			fMobileNavigation->Push(_BuildMobileType(true));
		if (fMobileEdit != kMobileEditNone)
			fMobileNavigation->Push(_BuildMobileEdit(true));
		root = fMobileNavigation;
	} else {
		NavigationView* master = new NavigationView("master");
		master->Push(_BuildMobileSupertypes(false));
		if (!fMobileSupertype.IsEmpty())
			master->Push(_BuildMobileTypes(false));
		root = new SplitView("split", master, fMobileEdit != kMobileEditNone
			? _BuildMobileEdit(false) : _BuildMobileType(false));
	}

	fPresentation.EnterOwned(this, root);
	_UpdateMobile();

	UpdateIfNeeded();
	if (fMobileSupertypes != NULL && supertypesTop > 0)
		fMobileSupertypes->ScrollTo(0, supertypesTop);
	if (fMobileTypes != NULL && typesTop > 0)
		fMobileTypes->ScrollTo(0, typesTop);
	if (fMobileEditControl != NULL)
		fMobileEditControl->MakeFocus(true);
}


BView*
FileTypesWindow::_BuildMobileSupertypes(bool phone)
{
	SettingsPage* page = new SettingsPage("supertypes",
		B_TRANSLATE_SYSTEM_NAME("FileTypes"));
	page->AddTrailing(new MetalButton("add", NULL,
		Forward(fAddTypeButton->Message()), B_ROUNDED_BUTTON, B_GLYPH_ADD));
	fMobileSupertypes = page->SetTable();
	return page;
}


BView*
FileTypesWindow::_BuildMobileTypes(bool phone)
{
	MimeTypeItem* item = fTypeListView->FindItem(fMobileSupertype);
	SettingsPage* page = new SettingsPage("types",
		item != NULL ? item->Text() : fMobileSupertype.String(),
		B_TRANSLATE("File types"), ShowMessage(NULL, NULL));
	fMobileTypes = page->SetTable();
	return page;
}


BView*
FileTypesWindow::_BuildMobileType(bool phone)
{
	MimeTypeItem* item = fMobileTypeName.IsEmpty()
		? NULL : fTypeListView->FindItem(fMobileTypeName);
	MimeTypeItem* super = fTypeListView->FindItem(fMobileSupertype);
	SettingsPage* page = new SettingsPage("type",
		item != NULL ? item->Text() : B_TRANSLATE("File type"),
		phone ? (super != NULL ? super->Text() : fMobileSupertype.String())
			: NULL,
		phone ? ShowMessage(fMobileSupertype, NULL) : NULL);
	fMobileType = page->SetTable();
	fMobileType->SetEmptyText(B_TRANSLATE("No file type selected"));
	return page;
}


BView*
FileTypesWindow::_BuildMobileEdit(bool phone)
{
	const char* title = "";
	const char* label = "";
	BString text;
	switch (fMobileEdit) {
		case kMobileEditName:
			title = label = B_TRANSLATE("Type name:");
			text = fTypeNameControl->Text();
			break;
		case kMobileEditDescription:
			title = label = B_TRANSLATE("Description:");
			text = fDescriptionControl->Text();
			break;
		case kMobileEditExtension:
			title = B_TRANSLATE("Add extension");
			label = B_TRANSLATE("Extensions:");
			break;
		case kMobileEditRule:
			title = label = B_TRANSLATE("Rule:");
			text = fRuleControl->Text();
			break;
		case kMobileEditNone:
			break;
	}

	MimeTypeItem* item = fTypeListView->FindItem(fMobileTypeName);
	SettingsPage* page = new SettingsPage("edit", RowTitle(title),
		item != NULL ? item->Text() : B_TRANSLATE("Back"),
		ShowMessage(fMobileSupertype, fMobileTypeName));
	page->AddTrailing(new MetalButton("done", B_TRANSLATE("Done"),
		new BMessage(kMsgMobileEditDone)));

	fMobileEditControl = new BTextControl("text", label, text,
		new BMessage(kMsgMobileEditDone));
	BGroupView* content = new BGroupView(B_VERTICAL);
	content->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutBuilder::Group<>(content)
		.SetInsets(B_USE_WINDOW_SPACING)
		.Add(fMobileEditControl)
		.AddGlue();
	page->SetContent(content);
	return page;
}


void
FileTypesWindow::_ShowMobile(const char* supertype, const char* type,
	MobileEdit edit)
{
	bool groupChanged = fMobileSupertype != supertype;
	fMobileSupertype = supertype;
	fMobileTypeName = type;
	fMobileEdit = fMobileTypeName.IsEmpty() ? kMobileEditNone : edit;
	SplitView* split = fPresentation.TabletSplit();
	if (split == NULL) {
		if (fPresentation.IsMobile())
			_RebuildMobile();
		return;
	}

	_SelectMobileType();
	if (groupChanged) {
		NavigationView* master = static_cast<NavigationView*>(split->MasterView());
		fMobileTypes = NULL;
		master->Back();
		if (!fMobileSupertype.IsEmpty())
			master->Push(_BuildMobileTypes(false));
	}
	fMobileType = NULL;
	fMobileEditControl = NULL;
	split->SetDetail(fMobileEdit != kMobileEditNone
		? _BuildMobileEdit(false) : _BuildMobileType(false));
	_UpdateMobile();
	if (fMobileEditControl != NULL)
		fMobileEditControl->MakeFocus(true);
}


void
FileTypesWindow::_UpdateMobile()
{
	if (!fPresentation.IsMobile())
		return;

	bool phone = fMobileNavigation != NULL;
	RowAccessory chevron = phone ? B_ROW_CHEVRON : B_ROW_NO_ACCESSORY;

	if (fMobileSupertypes != NULL) {
		TableRefill refill(fMobileSupertypes);
		AddHeader(fMobileSupertypes, B_TRANSLATE("File types"));
		for (int32 i = 0; i < fTypeListView->FullListCountItems(); i++) {
			MimeTypeItem* item = dynamic_cast<MimeTypeItem*>(
				fTypeListView->FullListItemAt(i));
			if (item == NULL || !item->IsSupertypeOnly())
				continue;
			BString count;
			count << fTypeListView->CountItemsUnder(item, true);
			AddRow(fMobileSupertypes, item->Text(), count,
				ShowMessage(item->Type(), NULL), B_ROW_CHEVRON);
			if (!phone && fMobileSupertype == item->Type()) {
				HighlightRow(fMobileSupertypes,
					fMobileSupertypes->CountItems() - 1);
			}
		}
		AddHeader(fMobileSupertypes, "");
		AddRow(fMobileSupertypes,
			RowTitle(B_TRANSLATE("Application types" B_UTF8_ELLIPSIS)), NULL,
			new BMessage(kMsgOpenApplicationTypesWindow), B_ROW_CHEVRON);
	}

	if (fMobileTypes != NULL) {
		TableRefill refill(fMobileTypes);
		MimeTypeItem* super = fTypeListView->FindItem(fMobileSupertype);
		if (super != NULL) {
			AddHeader(fMobileTypes, B_TRANSLATE("Group"));
			AddRow(fMobileTypes, super->Text(), super->Type(),
				ShowMessage(fMobileSupertype, super->Type()), chevron);
			if (!phone && fMobileTypeName == super->Type())
				HighlightRow(fMobileTypes, fMobileTypes->CountItems() - 1);

			AddHeader(fMobileTypes, B_TRANSLATE("File types"));
			for (int32 i = 0;
					i < fTypeListView->CountItemsUnder(super, true); i++) {
				MimeTypeItem* item = dynamic_cast<MimeTypeItem*>(
					fTypeListView->ItemUnderAt(super, true, i));
				if (item == NULL)
					continue;
				AddRow(fMobileTypes, item->Text(), item->Type(),
					ShowMessage(fMobileSupertype, item->Type()), chevron);
				if (!phone && fMobileTypeName.ICompare(item->Type()) == 0)
					HighlightRow(fMobileTypes, fMobileTypes->CountItems() - 1);
			}
		}
	}

	if (fMobileType == NULL)
		return;

	TableRefill refill(fMobileType);
	if (fMobileTypeName.IsEmpty() || fCurrentType.Type() == NULL
		|| fMobileTypeName.ICompare(fCurrentType.Type()) != 0)
		return;
	TableView* table = fMobileType;

	AddHeader(table, B_TRANSLATE("Description"));
	TableRow* row = AddRow(table, RowTitle(B_TRANSLATE("Internal name:")),
		fCurrentType.Type(), NULL);
	BBitmap icon(BRect(0, 0, 31, 31), B_RGBA32);
	if (fCurrentType.GetIcon(&icon, B_LARGE_ICON) == B_OK)
		row->SetIcon(&icon);
	AddRow(table, RowTitle(B_TRANSLATE("Type name:")),
		fTypeNameControl->Text(),
		ShowMessage(fMobileSupertype, fMobileTypeName, kMobileEditName),
		B_ROW_CHEVRON);
	AddRow(table, RowTitle(B_TRANSLATE("Description:")),
		fDescriptionControl->Text(),
		ShowMessage(fMobileSupertype, fMobileTypeName,
			kMobileEditDescription), B_ROW_CHEVRON);

	AddHeader(table, B_TRANSLATE("Preferred application"));
	BMenuItem* marked = fPreferredField->Menu()->FindMarked();
	AddRow(table, B_TRANSLATE("Open with"),
		marked != NULL ? marked->Label() : B_TRANSLATE("None"),
		new BMessage(kMsgMobilePreferred), B_ROW_CHEVRON);

	AddHeader(table, RowTitle(B_TRANSLATE("Extensions:")));
	BMessage extensions;
	if (fCurrentType.GetFileExtensions(&extensions) != B_OK)
		extensions.MakeEmpty();
	const char* extension;
	for (int32 i = 0; extensions.FindString("extensions", i, &extension)
			== B_OK; i++) {
		BString label(".");
		label << extension;
		BMessage* message = new BMessage(kMsgMobileExtension);
		message->AddInt32("extension", i);
		message->AddString("label", label);
		AddRow(table, label, NULL, message);
	}
	AddRow(table, B_TRANSLATE("Add extension"), NULL,
		ShowMessage(fMobileSupertype, fMobileTypeName,
			kMobileEditExtension), B_ROW_CHEVRON);

	AddHeader(table, B_TRANSLATE("File recognition"));
	AddRow(table, RowTitle(B_TRANSLATE("Rule:")),
		fRuleControl->Text()[0] != '\0' ? fRuleControl->Text()
			: B_TRANSLATE("None"),
		ShowMessage(fMobileSupertype, fMobileTypeName, kMobileEditRule),
		B_ROW_CHEVRON);

	AddHeader(table, B_TRANSLATE("Extra attributes"));
	for (int32 i = 0; i < fAttributeListView->CountItems(); i++) {
		AttributeItem* item
			= dynamic_cast<AttributeItem*>(fAttributeListView->ItemAt(i));
		if (item == NULL)
			continue;
		BMessage* message = new BMessage(kMsgMobileAttribute);
		message->AddInt32("attribute", i);
		AddRow(table, item->PublicName(), item->Name(), message,
			B_ROW_CHEVRON);
	}
	AddRow(table, B_TRANSLATE("Add attribute"), NULL,
		Forward(fAddAttributeButton->Message()), B_ROW_CHEVRON);

	if (!fCurrentType.IsSupertypeOnly()) {
		AddHeader(table, "");
		row = AddRow(table, B_TRANSLATE("Remove file type"), NULL,
			new BMessage(kMsgMobileRemoveType));
		row->SetDestructive(true);
	}
}


// Applies the text of the edit page, as the desktop controls do.
void
FileTypesWindow::_ApplyMobileEdit()
{
	if (fMobileEditControl == NULL || fCurrentType.Type() == NULL)
		return;

	BString text(fMobileEditControl->Text());
	switch (fMobileEdit) {
		case kMobileEditName:
			fTypeNameControl->SetText(text);
			fCurrentType.SetShortDescription(text);
			break;

		case kMobileEditDescription:
			fDescriptionControl->SetText(text);
			fCurrentType.SetLongDescription(text);
			break;

		case kMobileEditExtension:
		{
			text.Trim();
			while (text.StartsWith("."))
				text.Remove(0, 1);
			if (text.IsEmpty() || text.FindFirst('/') >= 0)
				return;
			BMessage extensions;
			if (fCurrentType.GetFileExtensions(&extensions) != B_OK)
				extensions.MakeEmpty();
			const char* extension;
			for (int32 i = 0; extensions.FindString("extensions", i,
					&extension) == B_OK; i++) {
				if (text.ICompare(extension) == 0)
					return;
			}
			extensions.AddString("extensions", text);
			fCurrentType.SetFileExtensions(&extensions);
			break;
		}

		case kMobileEditRule:
		{
			BString parseError;
			if (!text.IsEmpty() && BMimeType::CheckSnifferRule(text,
					&parseError) != B_OK) {
				(new Toast(this,
					B_TRANSLATE("Recognition rule is not valid:\n\n"),
					B_GLYPH_NONE))->Go();
				return;
			}
			fRuleControl->SetText(text);
			fCurrentType.SetSnifferRule(text);
			break;
		}

		case kMobileEditNone:
			break;
	}

	PostMessage(ShowMessage(fMobileSupertype, fMobileTypeName));
}


bool
FileTypesWindow::_HandleMobileMessage(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMobileRebuild:
			if (fPresentation.NeedsRebuild(this))
				_RebuildMobile();
			return true;

		case kMsgMobileRefresh:
			_UpdateMobile();
			return true;

		case kMsgMobileShow:
			_ShowMobile(message->GetString("supertype", ""),
				message->GetString("type", ""),
				(MobileEdit)message->GetInt32("edit", kMobileEditNone));
			return true;

		case kMsgMobileEditDone:
			_ApplyMobileEdit();
			return true;

		case kMsgMobileForward:
		{
			BMessage forward;
			if (message->FindMessage("message", &forward) == B_OK)
				PostMessage(&forward);
			return true;
		}

		case kMsgOpenApplicationTypesWindow:
			be_app->PostMessage(message);
			return true;

		case kMsgMobilePreferred:
		{
			ActionSheet* sheet = new ActionSheet(this,
				B_TRANSLATE("Preferred application"));
			BMenu* menu = fPreferredField->Menu();
			for (int32 i = 0; BMenuItem* item = menu->ItemAt(i); i++) {
				if (item->Label() == NULL || item->Label()[0] == '\0'
					|| !item->IsEnabled())
					continue;
				BMessage choice(kMsgMobilePreferredChosen);
				choice.AddInt32("item", i);
				sheet->AddAction(item->Label(), choice);
			}
			BMessage select(kMsgMobileForward);
			select.AddMessage("message", fSelectButton->Message());
			sheet->AddAction(fSelectButton->Label(), select);
			BMessage sameAs(kMsgMobileForward);
			sameAs.AddMessage("message", fSameAsButton->Message());
			sheet->AddAction(fSameAsButton->Label(), sameAs);
			sheet->Open();
			return true;
		}

		case kMsgMobilePreferredChosen:
		{
			BMenuItem* item = fPreferredField->Menu()->ItemAt(
				message->GetInt32("item", -1));
			if (item != NULL) {
				item->SetMarked(true);
				InvokeMenuItem(item, this);
			}
			return true;
		}

		case kMsgMobileExtension:
		{
			int32 index = message->GetInt32("extension", -1);
			ActionSheet* sheet = new ActionSheet(this,
				message->GetString("label", ""));
			BMessage remove(kMsgMobileRemoveExtension);
			remove.AddInt32("extension", index);
			sheet->AddAction(B_TRANSLATE("Remove"), remove,
				B_ACTION_DESTRUCTIVE);
			sheet->Open();
			return true;
		}

		case kMsgMobileRemoveExtension:
		{
			// as the desktop Remove button does
			int32 index = message->GetInt32("extension", -1);
			BMessage extensions;
			if (index < 0 || fCurrentType.Type() == NULL
				|| fCurrentType.GetFileExtensions(&extensions) != B_OK)
				return true;
			extensions.RemoveData("extensions", index);
			fCurrentType.SetFileExtensions(&extensions);
			return true;
		}

		case kMsgMobileAttribute:
		{
			// the desktop attribute editor
			BMessage invoke(*fAttributeListView->InvocationMessage());
			invoke.AddInt32("index", message->GetInt32("attribute", -1));
			PostMessage(&invoke);
			return true;
		}

		case kMsgMobileRemoveType:
		{
			ActionSheet* sheet = new ActionSheet(this,
				B_TRANSLATE("Removing a file type cannot be reverted.\n"
					"Are you sure you want to remove it?"));
			sheet->AddAction(B_TRANSLATE("Remove file type"),
				BMessage(kMsgMobileRemoveTypeConfirmed), B_ACTION_DESTRUCTIVE);
			sheet->Open();
			return true;
		}

		case kMsgMobileRemoveTypeConfirmed:
			if (fCurrentType.Type() != NULL
				&& !fCurrentType.IsSupertypeOnly()
				&& fCurrentType.Delete() == B_OK) {
				_ShowMobile(fMobileSupertype, "", kMobileEditNone);
			}
			return true;
	}
	return false;
}
