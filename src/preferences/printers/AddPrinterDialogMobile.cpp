/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 *
 * The touch presentation of the Add printer dialog under air/OS Mobile: a
 * page with Cancel and Add in its bar, the printer's name, and the printer
 * type and connection as rows that open action sheets over the dialog's
 * own menus (a connection with ports opens a second sheet of its ports).
 * The menus' messages do the work, as on the desktop.
 */


#include "AddPrinterDialog.h"

#include <Catalog.h>
#include <LayoutBuilder.h>
#include <MenuItem.h>

#include "TransportMenu.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "AddPrinterDialog"


using namespace BMobileKit;
using namespace BPrivate::MobilePrefs;


static const uint32 kMsgMobileName = 'mNam';
static const uint32 kMsgMobileType = 'mTyp';
static const uint32 kMsgMobileConnection = 'mCon';
static const uint32 kMsgMobileChoice = 'mCho';


void
AddPrinterDialog::_SetMobileView(bool mobile)
{
	if (mobile == fPresentation.IsMobile())
		return;

	if (!mobile) {
		fMobileTable = NULL;
		fMobileName = NULL;
		fMobileAdd = NULL;
		fPresentation.Leave(this);
		return;
	}

	SettingsPage* page = new SettingsPage("add", Title());
	page->AddLeading(new MetalButton("cancel", B_TRANSLATE("Cancel"),
		new BMessage(B_CANCEL)));
	fMobileAdd = new MetalButton("add", fOk->Label(),
		new BMessage((uint32)B_OK));
	page->AddTrailing(fMobileAdd);

	fMobileName = new BTextControl("name", fName->Label(), fName->Text(),
		NULL);
	fMobileName->SetModificationMessage(new BMessage(kMsgMobileName));
	fMobileTable = new TableView("table");

	BGroupView* content = new BGroupView(B_VERTICAL, 0);
	BLayoutBuilder::Group<>(content)
		.AddGroup(B_HORIZONTAL)
			.SetInsets(B_USE_WINDOW_SPACING)
			.Add(fMobileName)
		.End()
		.Add(Scroll("scroll", fMobileTable), 1);
	content->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	page->SetContent(content);

	fPresentation.Enter(this, page);
	_UpdateMobile();
	fMobileName->MakeFocus(true);
}


void
AddPrinterDialog::_UpdateMobile()
{
	if (fMobileTable == NULL)
		return;

	if (strcmp(fMobileName->Text(), fName->Text()) != 0)
		fMobileName->SetText(fName->Text());
	fMobileAdd->SetEnabled(fOk->IsEnabled());

	TableRefill refill(fMobileTable);
	AddHeader(fMobileTable, B_TRANSLATE("Printer"));

	BMenuItem* marked = fPrinter->FindMarked();
	AddRow(fMobileTable, RowTitle(B_TRANSLATE("Printer type:")),
		marked != NULL ? marked->Label() : B_TRANSLATE("Choose one"),
		new BMessage(kMsgMobileType), B_ROW_CHEVRON);

	if (fTransport->IsEnabled()) {
		BString connection;
		marked = fTransport->FindMarked();
		if (marked != NULL) {
			connection = marked->Label();
			BMenu* ports = marked->Submenu();
			BMenuItem* port = ports != NULL ? ports->FindMarked() : NULL;
			if (port != NULL)
				connection << ": " << port->Label();
		} else
			connection = B_TRANSLATE("Choose one");
		AddRow(fMobileTable, RowTitle(B_TRANSLATE("Connected to:")),
			connection, new BMessage(kMsgMobileConnection), B_ROW_CHEVRON);
	}
}


// An action sheet of the items of `menu`; choosing one marks it and sends
// its message, as a click on it does.
void
AddPrinterDialog::_ChooseFrom(BMenu* menu, const char* title)
{
	ActionSheet* sheet = new ActionSheet(this, title);
	for (int32 i = 0; BMenuItem* item = menu->ItemAt(i); i++) {
		if (item->Label() == NULL || item->Label()[0] == '\0'
			|| !item->IsEnabled())
			continue;
		BMessage choice(kMsgMobileChoice);
		choice.AddPointer("menu", menu);
		choice.AddInt32("item", i);
		sheet->AddAction(item->Label(), choice);
	}
	sheet->Open();
}


bool
AddPrinterDialog::_HandleMobileMessage(BMessage* message)
{
	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMobileName:
			if (fMobileName != NULL) {
				fName->SetText(fMobileName->Text());
				fNameText = fName->Text();
				_Update();
			}
			return true;

		case kMsgMobileType:
			_ChooseFrom(fPrinter, RowTitle(B_TRANSLATE("Printer type:")));
			return true;

		case kMsgMobileConnection:
			_ChooseFrom(fTransport, RowTitle(B_TRANSLATE("Connected to:")));
			return true;

		case kMsgMobileChoice:
		{
			BMenu* menu = NULL;
			if (message->FindPointer("menu", (void**)&menu) != B_OK
				|| (menu != fPrinter && menu != fTransport
					&& menu->Supermenu() != fTransport))
				return true;
			BMenuItem* item = menu->ItemAt(message->GetInt32("item", -1));
			if (item == NULL)
				return true;

			if (TransportMenu* ports
					= dynamic_cast<TransportMenu*>(item->Submenu())) {
				// a connection with ports: choose one of them
				ports->AddDynamicItem(BMenu::B_INITIAL_ADD);
				_ChooseFrom(ports, item->Label());
				return true;
			}

			item->SetMarked(true);
			InvokeMenuItem(item, this);
			return true;
		}
	}
	return false;
}
