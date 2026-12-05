/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	Fingerprint preferences: the prints the reader knows, adding one (eight
	touches), removing one, and trying them out, through fingerprint_server
	(docs/airos/FINGERPRINT.md).
*/


#include <Alert.h>
#include <Application.h>
#include <Bitmap.h>
#include <Box.h>
#include <Button.h>
#include <Catalog.h>
#include <ControlLook.h>
#include <DateFormat.h>
#include <Fingerprint.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <ScrollView.h>
#include <StringView.h>
#include <Window.h>

#include <stdio.h>

#include "FingerprintWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Fingerprint"


static const char* kSignature = "application/x-vnd.Haiku-Fingerprint";

static const uint32 kMsgAdd = 'add ';
static const uint32 kMsgAddFinger = 'addf';
static const uint32 kMsgRemove = 'rmov';
static const uint32 kMsgTest = 'test';
static const uint32 kMsgCancel = 'cncl';
static const uint32 kMsgSelected = 'slct';
static const uint32 kMsgRemoved = 'rmvd';


using namespace BMobileKit::Settings;


const char*
finger_label(int32 finger)
{
	switch (finger) {
		case B_FINGER_LEFT_THUMB:
			return B_TRANSLATE("Left thumb");
		case B_FINGER_LEFT_INDEX:
			return B_TRANSLATE("Left index finger");
		case B_FINGER_LEFT_MIDDLE:
			return B_TRANSLATE("Left middle finger");
		case B_FINGER_LEFT_RING:
			return B_TRANSLATE("Left ring finger");
		case B_FINGER_LEFT_LITTLE:
			return B_TRANSLATE("Left little finger");
		case B_FINGER_RIGHT_THUMB:
			return B_TRANSLATE("Right thumb");
		case B_FINGER_RIGHT_INDEX:
			return B_TRANSLATE("Right index finger");
		case B_FINGER_RIGHT_MIDDLE:
			return B_TRANSLATE("Right middle finger");
		case B_FINGER_RIGHT_RING:
			return B_TRANSLATE("Right ring finger");
		case B_FINGER_RIGHT_LITTLE:
			return B_TRANSLATE("Right little finger");
		default:
			return B_TRANSLATE("Unknown finger");
	}
}


const char*
result_text(status_t status)
{
	switch (status) {
		case B_FINGERPRINT_NO_READER:
			return B_TRANSLATE("There is no fingerprint reader.");
		case B_FINGERPRINT_NO_PRINTS:
			return B_TRANSLATE("No fingerprint is added yet.");
		case B_FINGERPRINT_NO_MATCH:
			return B_TRANSLATE("Not recognized.");
		case B_FINGERPRINT_READER_FULL:
			return B_TRANSLATE("The reader has no room for another "
				"fingerprint.");
		case B_FINGERPRINT_ALREADY_ENROLLED:
			return B_TRANSLATE("That finger is added already.");
		case B_FINGERPRINT_READER_ERROR:
			return B_TRANSLATE("The fingerprint reader failed.");
		case B_TIMED_OUT:
			return B_TRANSLATE("The reader stopped waiting.");
		case B_CANCELED:
			return B_TRANSLATE("Cancelled.");
		default:
			return strerror(status);
	}
}


class PrintItem : public BStringItem {
public:
	PrintItem(const PrintInfo& print)
		:
		BStringItem(""),
		fID(print.id),
		fFinger(print.finger)
	{
		BString text(finger_label(fFinger));
		BString date;
		BDateFormat().Format(date, print.created, B_MEDIUM_DATE_FORMAT);
		text << "  (" << B_TRANSLATE("added") << " " << date << ")";
		SetText(text.String());
	}

	const BString&	ID() const { return fID; }
	int32			Finger() const { return fFinger; }

private:
	BString			fID;
	int32			fFinger;
};


FingerprintWindow::FingerprintWindow()
	:
	BWindow(BRect(100, 100, 500, 400), B_TRANSLATE_SYSTEM_NAME("Fingerprint"),
		B_TITLED_WINDOW, B_NOT_ZOOMABLE | B_ASYNCHRONOUS_CONTROLS
			| B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
	fAvailable(false),
	fRequest(-1),
	fRequestWhat(0),
	fRequestFinger(0),
	fStages(8),
	fActivityState(FingerprintView::kIdle),
	fProgressDone(0),
	fProgressTotal(0),
	fMobile(NULL),
	fPrintIcon(NULL)
{
	fReader = new BStringView("reader", "");
	fReader->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

	fList = new BListView("prints");
	fList->SetSelectionMessage(new BMessage(kMsgSelected));
	BScrollView* scroller = new BScrollView("scroll", fList, 0, false, true);
	float lineHeight = be_plain_font->Size() * 1.6f;
	scroller->SetExplicitMinSize(BSize(be_plain_font->StringWidth("M") * 28,
		lineHeight * 5));

	fAddButton = new BButton(B_TRANSLATE("Add fingerprint" B_UTF8_ELLIPSIS),
		new BMessage(kMsgAdd));
	fRemoveButton = new BButton(B_TRANSLATE("Remove"),
		new BMessage(kMsgRemove));
	fTestButton = new BButton(B_TRANSLATE("Test"), new BMessage(kMsgTest));
	fCancelButton = new BButton(B_TRANSLATE("Cancel"),
		new BMessage(kMsgCancel));

	float glyphSize = be_control_look->ComposeIconSize(48).Width() + 1;
	fGlyph = new FingerprintView(glyphSize);
	fStatus = new BStringView("status", "");
	fStatus->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

	BStringView* note = new BStringView("note",
		B_TRANSLATE("Applications such as Summit ask for a fingerprint to "
			"make sure that it is you."));
	BFont small(be_plain_font);
	small.SetSize(small.Size() * 0.9f);
	note->SetFont(&small);
	note->SetHighUIColor(B_PANEL_TEXT_COLOR, B_LIGHTEN_1_TINT);

	fDesktop = new BGroupView("desktop", B_VERTICAL, B_USE_DEFAULT_SPACING);
	BLayoutBuilder::Group<>(fDesktop)
		.SetInsets(B_USE_WINDOW_SPACING)
		.Add(fReader)
		.Add(scroller)
		.AddGroup(B_HORIZONTAL)
			.Add(fAddButton)
			.Add(fRemoveButton)
			.AddGlue()
			.Add(fTestButton)
		.End()
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.Add(fGlyph)
			.Add(fStatus)
			.Add(fCancelButton)
		.End()
		.Add(note);

	_BuildMobile();

	BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
		.Add(fDesktop)
		.Add(fMobile);

	BMessage watch(B_FINGERPRINT_START_WATCHING);
	watch.AddMessenger("target", BMessenger(this));
	BMessenger(B_FINGERPRINT_SERVER_SIGNATURE).SendMessage(&watch);

	_Refresh();
	_Activity("", FingerprintView::kIdle, false);
	CenterOnScreen();

	BMobileKit::PrepareWindow(this, [this](bool mobile) {
		_SetMobileView(mobile);
	});
}


FingerprintWindow::~FingerprintWindow()
{
	delete fPrintIcon;
}


bool
FingerprintWindow::QuitRequested()
{
	_Cancel();
	BMessage stop(B_FINGERPRINT_STOP_WATCHING);
	stop.AddMessenger("target", BMessenger(this));
	BMessenger(B_FINGERPRINT_SERVER_SIGNATURE).SendMessage(&stop);
	return true;
}


status_t
FingerprintWindow::_Send(BMessage& request, BMessage& reply)
{
	BMessenger server(B_FINGERPRINT_SERVER_SIGNATURE);
	if (!server.IsValid())
		return B_FINGERPRINT_NO_READER;
	status_t status = server.SendMessage(&request, &reply, 1000000, 5000000);
	if (status != B_OK)
		return status;
	return reply.GetInt32("status", B_ERROR);
}


void
FingerprintWindow::_Refresh()
{
	BMessage request(B_FINGERPRINT_GET_STATUS);
	BMessage reply;
	fAvailable = _Send(request, reply) == B_OK
		&& reply.GetBool("available", false);
	fStages = reply.GetInt32("enroll_stages", 8);
	fReaderName = fAvailable ? reply.GetString("reader", "") : "";
	if (fAvailable)
		fReader->SetText(fReaderName);
	else
		fReader->SetText(B_TRANSLATE("No fingerprint reader was found."));

	for (int32 i = 0; i <= B_FINGER_RIGHT_LITTLE; i++)
		fEnrolled[i] = 0;

	fPrints.clear();
	while (BListItem* item = fList->RemoveItem((int32)0))
		delete item;
	BMessage listRequest(B_FINGERPRINT_LIST_PRINTS);
	BMessage list;
	if (fAvailable && _Send(listRequest, list) == B_OK) {
		BMessage print;
		for (int32 i = 0; list.FindMessage("print", i, &print) == B_OK; i++) {
			PrintInfo info;
			info.id = print.GetString("id", "");
			info.finger = print.GetInt32("finger", 0);
			info.name = print.GetString("name", "");
			info.created = (time_t)print.GetInt64("created", 0);
			fPrints.push_back(info);
			fList->AddItem(new PrintItem(info));
			if (info.finger > 0 && info.finger <= B_FINGER_RIGHT_LITTLE)
				fEnrolled[info.finger]++;
		}
	}
	_UpdateButtons();
	_RefreshMobile();
}


void
FingerprintWindow::_UpdateButtons()
{
	bool busy = fRequest >= 0;
	fAddButton->SetEnabled(fAvailable && !busy);
	fRemoveButton->SetEnabled(!busy && fList->CurrentSelection() >= 0);
	fTestButton->SetEnabled(fAvailable && !busy && fList->CountItems() > 0);
}


const PrintInfo*
FingerprintWindow::_FindPrint(const char* id) const
{
	for (size_t i = 0; i < fPrints.size(); i++) {
		if (fPrints[i].id == id)
			return &fPrints[i];
	}
	return NULL;
}


void
FingerprintWindow::_Activity(const char* text, FingerprintView::state state,
	bool active)
{
	_SetStatus(text);
	_SetGlyph(state);
	if (active == fCancelButton->IsHidden(fCancelButton))
		active ? fCancelButton->Show() : fCancelButton->Hide();
}


void
FingerprintWindow::_SetStatus(const char* text)
{
	fStatus->SetText(text);
	fActivityText = text;
	_UpdateActivityPage(_ActivityPage());
}


void
FingerprintWindow::_SetGlyph(FingerprintView::state state)
{
	fGlyph->SetState(state);
	fActivityState = state;
	_UpdateActivityPage(_ActivityPage());
}


void
FingerprintWindow::_SetProgress(int32 done, int32 total)
{
	fGlyph->SetProgress(done, total);
	fProgressDone = done;
	fProgressTotal = total;
	_UpdateActivityPage(_ActivityPage());
}


void
FingerprintWindow::_Start(BMessage& request, const char* text)
{
	request.AddMessenger("target", BMessenger(this));
	BMessage reply;
	status_t status = _Send(request, reply);
	if (status != B_OK) {
		_Activity(result_text(status), FingerprintView::kFailed, false);
		return;
	}
	fRequest = reply.GetInt32("request", -1);
	fRequestWhat = request.what;
	fRequestFinger = request.GetInt32("finger", 0);
	_SetProgress(0, request.what == B_FINGERPRINT_ENROLL ? fStages : 0);
	_Activity(text, FingerprintView::kWaiting, true);
	_UpdateButtons();
	_RefreshMobile();
}


void
FingerprintWindow::_Enroll(int32 finger)
{
	BMessage request(B_FINGERPRINT_ENROLL);
	request.AddInt32("finger", finger);
	request.AddString("name", finger_label(finger));
	_Start(request, B_TRANSLATE("Touch the fingerprint reader."));
}


void
FingerprintWindow::_Test()
{
	BMessage request(B_FINGERPRINT_VERIFY);
	request.AddInt32("flags", B_FINGERPRINT_NO_PROMPT);
	request.AddInt32("attempts", 1);
	_Start(request, B_TRANSLATE("Touch the fingerprint reader."));
}


void
FingerprintWindow::_Cancel()
{
	if (fRequest < 0)
		return;
	BMessage cancel(B_FINGERPRINT_CANCEL);
	cancel.AddInt32("request", fRequest);
	BMessenger(B_FINGERPRINT_SERVER_SIGNATURE).SendMessage(&cancel);
}


void
FingerprintWindow::_Event(BMessage* message)
{
	if (message->GetInt32("request", -1) != fRequest || fRequest < 0)
		return;

	switch (message->GetInt32("event", 0)) {
		case B_FINGERPRINT_FINGER_DOWN:
			_SetGlyph(FingerprintView::kFingerDown);
			break;
		case B_FINGERPRINT_FINGER_UP:
			_SetGlyph(FingerprintView::kWaiting);
			break;
		case B_FINGERPRINT_ENROLL_PROGRESS:
		{
			int32 stage = message->GetInt32("stage", 0);
			int32 stages = message->GetInt32("stages", fStages);
			_SetProgress(stage, stages);
			BString text;
			text.SetToFormat(B_TRANSLATE("Lift your finger and touch the "
				"reader again (%d of %d)."), (int)stage, (int)stages);
			_SetStatus(text);
			break;
		}
		case B_FINGERPRINT_RETRY:
			_SetStatus(message->GetInt32("retry", 0)
					== B_FINGERPRINT_RETRY_SAME_PLACE
				? B_TRANSLATE("Move your finger a little, then touch again.")
				: message->GetInt32("retry", 0)
						== B_FINGERPRINT_RETRY_REMOVE_FINGER
					? B_TRANSLATE("Lift your finger, then touch again.")
					: B_TRANSLATE("That did not read well. Touch again."));
			break;
		case B_FINGERPRINT_NOT_RECOGNIZED:
			_SetGlyph(FingerprintView::kFailed);
			_SetStatus(B_TRANSLATE("Not recognized. Try again."));
			break;
		case B_FINGERPRINT_DONE:
		{
			status_t status = message->GetInt32("status", B_ERROR);
			bool enroll = fRequestWhat == B_FINGERPRINT_ENROLL;
			fRequest = -1;
			_SetProgress(0, 0);
			if (status == B_OK) {
				BString text;
				if (enroll) {
					text = B_TRANSLATE("The fingerprint was added.");
				} else {
					text.SetToFormat(B_TRANSLATE("Recognized: %s."),
						finger_label(message->GetInt32("finger", 0)));
				}
				_Activity(text, FingerprintView::kMatched, false);
			} else {
				_Activity(result_text(status), status == B_CANCELED
					? FingerprintView::kIdle : FingerprintView::kFailed,
					false);
			}
			_Refresh();
			break;
		}
	}
}


void
FingerprintWindow::_Remove(const char* id)
{
	// the reader takes a moment: not in the window's thread
	_Activity(B_TRANSLATE("Removing" B_UTF8_ELLIPSIS),
		FingerprintView::kIdle, false);
	BMessage* request = new BMessage(B_FINGERPRINT_DELETE_PRINT);
	request->AddString("id", id);
	request->AddMessenger("window", BMessenger(this));
	thread_id thread = spawn_thread(&_RemoveThread,
		"remove fingerprint", B_NORMAL_PRIORITY, request);
	if (thread < 0 || resume_thread(thread) != B_OK) {
		delete request;
		_Activity(strerror(thread < 0 ? thread : B_ERROR),
			FingerprintView::kFailed, false);
	}
}


/*static*/ status_t
FingerprintWindow::_RemoveThread(void* data)
{
	BMessage* request = (BMessage*)data;
	BMessenger window;
	request->FindMessenger("window", &window);
	request->RemoveName("window");

	BMessage reply;
	status_t status = BMessenger(B_FINGERPRINT_SERVER_SIGNATURE).SendMessage(
		request, &reply, 1000000, 60000000);
	if (status == B_OK)
		status = reply.GetInt32("status", B_ERROR);
	delete request;

	BMessage done(kMsgRemoved);
	done.AddInt32("status", status);
	window.SendMessage(&done);
	return B_OK;
}


void
FingerprintWindow::MessageReceived(BMessage* message)
{
	if (_MobileMessage(message))
		return;

	switch (message->what) {
		case kMsgAdd:
		{
			BPopUpMenu* menu = new BPopUpMenu("fingers", false, false);
			for (int32 finger = B_FINGER_RIGHT_INDEX;; ) {
				BMessage* choice = new BMessage(kMsgAddFinger);
				choice->AddInt32("finger", finger);
				BMenuItem* item = new BMenuItem(finger_label(finger), choice);
				item->SetEnabled(fEnrolled[finger] == 0);
				menu->AddItem(item);
				// the right index finger first, the most used
				finger = finger == B_FINGER_RIGHT_INDEX ? B_FINGER_LEFT_THUMB
					: finger + 1;
				if (finger == B_FINGER_RIGHT_INDEX)
					finger++;
				if (finger > B_FINGER_RIGHT_LITTLE)
					break;
			}
			menu->SetTargetForItems(this);
			menu->SetAsyncAutoDestruct(true);
			BPoint where = fAddButton->ConvertToScreen(
				fAddButton->Bounds().LeftBottom() + BPoint(0, 1));
			menu->Go(where, true, false, true);
			break;
		}
		case kMsgAddFinger:
			_Enroll(message->GetInt32("finger", 0));
			break;
		case kMsgTest:
			_Test();
			break;
		case kMsgCancel:
			_Cancel();
			break;
		case kMsgRemove:
		{
			PrintItem* item = dynamic_cast<PrintItem*>(
				fList->ItemAt(fList->CurrentSelection()));
			if (item == NULL)
				break;
			BString text;
			text.SetToFormat(B_TRANSLATE("Remove the fingerprint of the %s? "
				"It can no longer be used to make sure that it is you."),
				finger_label(item->Finger()));
			BAlert* alert = new BAlert(B_TRANSLATE("Remove fingerprint"),
				text, B_TRANSLATE("Cancel"), B_TRANSLATE("Remove"), NULL,
				B_WIDTH_AS_USUAL, B_WARNING_ALERT);
			alert->SetShortcut(0, B_ESCAPE);
			if (alert->Go() != 1)
				break;
			_Remove(item->ID());
			break;
		}
		case kMsgRemoved:
		{
			status_t status = message->GetInt32("status", B_ERROR);
			if (status == B_OK) {
				_Activity(B_TRANSLATE("The fingerprint was removed."),
					FingerprintView::kIdle, false);
				if (fPresentation.IsMobile()) {
					BMobileKit::ShowToast(this,
						B_TRANSLATE("Fingerprint deleted"));
				}
			} else {
				_Activity(result_text(status), FingerprintView::kFailed, false);
				if (fPresentation.IsMobile()) {
					BMobileKit::ShowToast(this, result_text(status),
						B_GLYPH_STOP);
				}
			}
			_Refresh();
			break;
		}
		case kMsgSelected:
			_UpdateButtons();
			break;
		case B_FINGERPRINT_EVENT:
			_Event(message);
			break;
		case B_FINGERPRINT_CHANGED:
			if (fRequest < 0)
				_Refresh();
			break;
		default:
			BWindow::MessageReceived(message);
	}
}


int
main()
{
	BApplication app(kSignature);
	(new FingerprintWindow())->Show();
	app.Run();
	return 0;
}
