/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 *
 * The touch presentation of Printers under air/OS Mobile. Phone: the list
 * of printers (+ adds one); a tap pushes the printer's page: driver,
 * connection, default printer, test page, its print jobs and Remove. Tablet:
 * the list beside the chosen printer. The rows select the printer in the
 * desktop list and send the desktop buttons' messages, so the window's own
 * handlers do the work.
 */


#include "PrintersWindow.h"

#include <Button.h>
#include <Catalog.h>
#include <MessageRunner.h>

#include "JobListView.h"
#include "Messages.h"
#include "PrinterListView.h"
#include "SpoolFolder.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "PrintersWindow"


using namespace BMobileKit;
using namespace BMobileKit::Settings;


static const uint32 kMsgMobileBack = 'mBak';
static const uint32 kMsgMobilePrinter = 'mPrn';
static const uint32 kMsgMobileRefresh = 'mRfs';
static const uint32 kMsgMobileRebuild = 'mRbd';
static const uint32 kMsgMobileRemove = 'mRem';
static const uint32 kMsgMobileJob = 'mJob';
static const uint32 kMsgMobileForward = 'mFwd';


void
PrintersWindow::_SetMobileView(bool mobile)
{
	if (mobile == fPresentation.IsMobile())
		return;

	if (mobile) {
		// open with the printer chosen on the desktop
		PrinterItem* item = fPrinterListView->SelectedItem();
		fMobilePrinter = item != NULL ? item->Name() : "";
		_RebuildMobile();

		// The printer list changes by itself (the print server adds and
		// removes printers): look at it now and then.
		BMessage refresh(kMsgMobileRefresh);
		fMobileRunner = new BMessageRunner(BMessenger(this), &refresh,
			2000000);
	} else {
		delete fMobileRunner;
		fMobileRunner = NULL;
		fMobileNavigation = NULL;
		fMobileList = NULL;
		fMobileDetail = NULL;
		fPresentation.Leave();
		_SelectPrinter(fMobilePrinter);
	}
}


void
PrintersWindow::FrameResized(float width, float height)
{
	Inherited::FrameResized(width, height);
	if (fPresentation.NeedsRebuild(this))
		PostMessage(kMsgMobileRebuild);
}


// Builds the touch view for the window's size: a phone shows the list (and
// the printer fMobilePrinter pushed over it), a tablet the list beside it.
void
PrintersWindow::_RebuildMobile()
{
	float top = fMobileList != NULL ? fMobileList->Bounds().top : 0;
	fMobileNavigation = NULL;
	fMobileList = NULL;
	fMobileDetail = NULL;
	fMobileListState = "";

	bool phone = IsPhone(this);
	BString shown = fMobilePrinter;
	if (!phone && shown.IsEmpty()) {
		PrinterItem* item
			= dynamic_cast<PrinterItem*>(fPrinterListView->ItemAt(0));
		if (item != NULL)
			shown = item->Name();
	}
	_SelectPrinter(shown);
	fMobilePrinter = phone ? "" : shown;
	fPresentation.EnterOwned(this, _BuildMobileView());
	if (phone && !shown.IsEmpty())
		_ShowMobilePrinter(shown);
	_UpdateMobile();
	if (fMobileList != NULL && top > 0) {
		UpdateIfNeeded();
		fMobileList->ScrollTo(0, top);
	}
}


BView*
PrintersWindow::_BuildMobileView()
{
	bool phone = IsPhone(this);
	SettingsPage* listPage = new SettingsPage("printers",
		B_TRANSLATE_SYSTEM_NAME("Printers"));
	BMessage* add = new BMessage(kMsgMobileForward);
	add->AddInt32("forward", kMsgAddPrinter);
	listPage->AddTrailing(new MetalButton("add", NULL, add, B_ROUNDED_BUTTON,
		B_GLYPH_ADD));
	fMobileList = listPage->SetTable();
	fMobileList->SetEmptyText(B_TRANSLATE("No printers"));

	if (phone) {
		fMobileNavigation = new NavigationView("mobile");
		fMobileNavigation->Push(listPage);
		return fMobileNavigation;
	}

	return new SplitView("split", listPage, _BuildMobilePrinter(false));
}


// The page of printer fMobilePrinter (selected in the desktop list).
BView*
PrintersWindow::_BuildMobilePrinter(bool phone)
{
	SettingsPage* page = new SettingsPage("printer",
		fMobilePrinter.IsEmpty() ? B_TRANSLATE("Printer")
			: fMobilePrinter.String(),
		phone ? B_TRANSLATE_SYSTEM_NAME("Printers") : NULL,
		phone ? new BMessage(kMsgMobileBack) : NULL);
	fMobileDetail = page->SetTable();
	fMobileDetail->SetEmptyText(fPrinterListView->IsEmpty()
		? B_TRANSLATE("Add a printer with +.")
		: B_TRANSLATE("No printer selected"));
	return page;
}


void
PrintersWindow::_SelectPrinter(const char* name)
{
	for (int32 i = 0; i < fPrinterListView->CountItems(); i++) {
		PrinterItem* item
			= dynamic_cast<PrinterItem*>(fPrinterListView->ItemAt(i));
		if (item != NULL && name != NULL && strcmp(item->Name(), name) == 0) {
			if (!item->IsSelected()) {
				fPrinterListView->Select(i);
				fPrinterListView->ScrollToSelection();
			}
			return;
		}
	}
}


void
PrintersWindow::_ShowMobilePrinter(const char* name)
{
	if (fMobileNavigation != NULL) {
		while (fMobileNavigation->Back())
			;
		fMobileDetail = NULL;
		fMobilePrinter = name;
		if (!fMobilePrinter.IsEmpty()) {
			_SelectPrinter(name);
			fMobileNavigation->Push(_BuildMobilePrinter(true));
		}
		PostMessage(kMsgMobileRefresh);
		return;
	}

	SplitView* split = fPresentation.TabletSplit();
	if (split == NULL)
		return;
	fMobilePrinter = name;
	if (fMobilePrinter.IsEmpty()) {
		PrinterItem* first = dynamic_cast<PrinterItem*>(fPrinterListView->ItemAt(0));
		if (first != NULL)
			fMobilePrinter = first->Name();
	}
	_SelectPrinter(fMobilePrinter);
	fMobileListState = "";
	split->SetDetail(_BuildMobilePrinter(false));
	_UpdateMobile();
}


void
PrintersWindow::_UpdateMobile()
{
	if (!fPresentation.IsMobile())
		return;

	bool phone = fMobileNavigation != NULL;
	PrinterItem* shown = NULL;

	BString state;
	for (int32 i = 0; i < fPrinterListView->CountItems(); i++) {
		PrinterItem* item
			= dynamic_cast<PrinterItem*>(fPrinterListView->ItemAt(i));
		if (item == NULL)
			continue;
		state << item->Name() << '\t' << item->IsActivePrinter() << '\t'
			<< item->PendingJobs() << '\n';
		if (fMobilePrinter == item->Name())
			shown = item;
	}
	if (!fMobilePrinter.IsEmpty() && shown == NULL) {
		// the printer on show was removed
		BMessage message(kMsgMobilePrinter);
		message.AddString("printer", "");
		PostMessage(&message);
	}

	if (fMobileList != NULL && state != fMobileListState) {
		fMobileListState = state;
		TableRefill refill(fMobileList);
		if (!fPrinterListView->IsEmpty())
			AddHeader(fMobileList, B_TRANSLATE("Printers"));
		for (int32 i = 0; i < fPrinterListView->CountItems(); i++) {
			PrinterItem* item
				= dynamic_cast<PrinterItem*>(fPrinterListView->ItemAt(i));
			if (item == NULL)
				continue;
			BString detail;
			if (item->IsActivePrinter())
				detail = B_TRANSLATE("Default printer");
			else
				detail = item->Driver();
			if (item->HasPendingJobs())
				detail << " · " << item->PendingJobs();
			BMessage* message = new BMessage(kMsgMobilePrinter);
			message->AddString("printer", item->Name());
			AddRow(fMobileList, item->Name(), detail, message,
				phone ? B_ROW_CHEVRON : B_ROW_NO_ACCESSORY);
			if (!phone && item == shown)
				HighlightRow(fMobileList, fMobileList->CountItems() - 1);
		}
	}

	if (fMobileDetail == NULL)
		return;

	TableRefill refill(fMobileDetail);
	if (shown == NULL || fSelectedPrinter != shown)
		return;
	TableView* table = fMobileDetail;

	AddHeader(table, B_TRANSLATE("Printer"));
	AddRow(table, B_TRANSLATE("Driver"), shown->Driver(), NULL);
	if (shown->Transport()[0] != '\0') {
		BString connection(shown->Transport());
		if (shown->TransportAddress()[0] != '\0')
			connection << " " << shown->TransportAddress();
		AddRow(table, B_TRANSLATE("Connection"), connection, NULL);
	}
	if (shown->Comments()[0] != '\0')
		AddRow(table, B_TRANSLATE("Comments"), shown->Comments(), NULL);

	AddHeader(table, "");
	if (shown->IsActivePrinter()) {
		AddRow(table, B_TRANSLATE("Default printer"), NULL, NULL,
			B_ROW_CHECK);
	} else {
		BMessage* message = new BMessage(kMsgMobileForward);
		message->AddInt32("forward", kMsgMakeDefaultPrinter);
		AddRow(table, fMakeDefault->Label(), NULL, message);
	}
	BMessage* message = new BMessage(kMsgMobileForward);
	message->AddInt32("forward", kMsgPrintTestPage);
	AddRow(table, fPrintTestPage->Label(), NULL, message);

	AddHeader(table, B_TRANSLATE("Print jobs"));
	if (fJobListView->IsEmpty())
		AddRow(table, B_TRANSLATE("No print jobs"), NULL, NULL);
	for (int32 i = 0; i < fJobListView->CountItems(); i++) {
		JobItem* job = dynamic_cast<JobItem*>(fJobListView->ItemAt(i));
		if (job == NULL)
			continue;
		BString detail;
		detail << job->Status() << " · " << job->Pages() << " · "
			<< job->Size();
		message = new BMessage(kMsgMobileJob);
		message->AddInt32("job", i);
		TableRow* row = AddRow(table, job->Name()[0] != '\0' ? job->Name()
			: B_TRANSLATE("Untitled"), detail, message);
		if (job->Icon() != NULL)
			row->SetIcon(job->Icon());
	}

	if (!shown->HasPendingJobs()) {
		AddHeader(table, "");
		TableRow* row = AddRow(table, B_TRANSLATE("Remove printer"), NULL,
			new BMessage(kMsgMobileRemove));
		row->SetDestructive(true);
	}
}


bool
PrintersWindow::_HandleMobileMessage(BMessage* message)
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

		case kMsgMobileBack:
			if (fMobileNavigation != NULL && fMobileNavigation->Back()) {
				fMobileDetail = NULL;
				fMobilePrinter = "";
			}
			return true;

		case kMsgMobilePrinter:
			_ShowMobilePrinter(message->GetString("printer", ""));
			return true;

		case kMsgMobileForward:
			// a desktop button's message, for the printer on show
			_SelectPrinter(fMobilePrinter);
			PostMessage(message->GetInt32("forward", 0));
			PostMessage(kMsgMobileRefresh);
			return true;

		case kMsgMobileRemove:
		{
			BString title(B_TRANSLATE("Remove %printer%?"));
			title.ReplaceFirst("%printer%", fMobilePrinter);
			ActionSheet* sheet = new ActionSheet(this, title);
			BMessage remove(kMsgMobileForward);
			remove.AddInt32("forward", kMsgRemovePrinter);
			sheet->AddAction(B_TRANSLATE("Remove printer"), remove,
				B_ACTION_DESTRUCTIVE);
			sheet->Open();
			return true;
		}

		case kMsgMobileJob:
		{
			int32 index = message->GetInt32("job", -1);
			JobItem* job = dynamic_cast<JobItem*>(
				fJobListView->ItemAt(index));
			if (job == NULL)
				return true;
			fJobListView->Select(index);
			_UpdateJobButtons();
			if (!fCancel->IsEnabled() && !fRestart->IsEnabled())
				return true;
			ActionSheet* sheet = new ActionSheet(this, job->Name());
			if (fRestart->IsEnabled()) {
				BMessage restart(kMsgMobileForward);
				restart.AddInt32("forward", kMsgRestartJob);
				sheet->AddAction(fRestart->Label(), restart);
			}
			if (fCancel->IsEnabled()) {
				BMessage cancel(kMsgMobileForward);
				cancel.AddInt32("forward", kMsgCancelJob);
				sheet->AddAction(fCancel->Label(), cancel, B_ACTION_DESTRUCTIVE);
			}
			sheet->Open();
			return true;
		}
	}
	return false;
}
