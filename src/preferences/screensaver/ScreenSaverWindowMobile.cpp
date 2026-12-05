/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 *
 * The touch presentation of ScreenSaver under air/OS Mobile. Phone: one
 * table of settings; a tap pushes the start, screen off or lock time, the
 * list of screensavers or the chosen screensaver's own options. Tablet: the
 * table beside the chosen page. The rows work the desktop controls, so the
 * General and Screensavers views apply and save every change; the options
 * page shows the screensaver's own settings box.
 */


#include "ScreenSaverWindow.h"

#include <Catalog.h>
#include <DurationFormat.h>
#include <GroupLayout.h>
#include <LayoutBuilder.h>
#include <Screen.h>
#include <StringView.h>
#include <TextControl.h>

#include <unistd.h>

#include "PreviewView.h"
#include "ScreenSaverItem.h"
#include "ScreenSaverShared.h"
#include "ScreenSaverViews.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "ScreenSaver"


using namespace BMobileKit;
using namespace BPrivate::MobilePrefs;


static const uint32 kMsgMobileBack = 'mBak';
static const uint32 kMsgMobilePage = 'mPag';
static const uint32 kMsgMobileRefresh = 'mRfs';
static const uint32 kMsgMobileRebuild = 'mRbd';
static const uint32 kMsgMobileEnable = 'mEna';
static const uint32 kMsgMobileTurnOff = 'mOff';
static const uint32 kMsgMobileLock = 'mLck';
static const uint32 kMsgMobileTime = 'mTim';
static const uint32 kMsgMobileSaver = 'mSav';
static const uint32 kMsgMobileTest = 'mTst';
static const uint32 kMsgMobileCorner = 'mCor';
static const uint32 kMsgMobileCornerChosen = 'mCoc';
static const uint32 kMsgMobileReopenSaver = 'mRos';
static const uint32 kMsgMobileLockMethod = 'mLkm';
static const uint32 kMsgMobileSystemPassword = 'mSyp';
static const uint32 kMsgMobilePasswordDone = 'mPwD';


static BString
TimeLabel(bigtime_t time)
{
	BString label;
	BDurationFormat().Format(label, 0, time);
	return label;
}


static const char*
CornerLabel(screen_corner corner)
{
	switch (corner) {
		case UP_LEFT_CORNER:
			return B_TRANSLATE("Top left");
		case UP_RIGHT_CORNER:
			return B_TRANSLATE("Top right");
		case DOWN_RIGHT_CORNER:
			return B_TRANSLATE("Bottom right");
		case DOWN_LEFT_CORNER:
			return B_TRANSLATE("Bottom left");
		default:
			return B_TRANSLATE("None");
	}
}


void
ScreenSaverWindow::_SetMobileView(bool mobile)
{
	if (mobile == fPresentation.IsMobile())
		return;

	if (mobile) {
		fMobilePage = kMobileNoPage;
		_RebuildMobile();
	} else {
		_RestoreSettingsBox();
		fMobileNavigation = NULL;
		fMobileTable = NULL;
		fMobilePageTable = NULL;
		fMobilePassword = fMobileConfirm = NULL;
		fPresentation.Leave(this);
	}
}


void
ScreenSaverWindow::FrameResized(float width, float height)
{
	BWindow::FrameResized(width, height);
	if (fPresentation.NeedsRebuild(this))
		PostMessage(kMsgMobileRebuild);
}


// Builds the touch view for the window's size: a phone shows the table (and
// page fMobilePage pushed over it), a tablet the table beside the page.
void
ScreenSaverWindow::_RebuildMobile()
{
	float top = fMobileTable != NULL ? fMobileTable->Bounds().top : 0;
	_RestoreSettingsBox();
	fMobileNavigation = NULL;
	fMobileTable = NULL;
	fMobilePageTable = NULL;
	fMobilePassword = fMobileConfirm = NULL;

	bool phone = IsPhone(this);
	MobilePage page = fMobilePage;
	if (!phone && page == kMobileNoPage)
		page = kMobileModules;
	fMobilePage = phone ? kMobileNoPage : page;
	fPresentation.Enter(this, _BuildMobileView());
	if (phone && page != kMobileNoPage)
		_ShowMobilePage(page);
	_UpdateMobile();
	if (fMobileTable != NULL && top > 0) {
		UpdateIfNeeded();
		fMobileTable->ScrollTo(0, top);
	}
}


BView*
ScreenSaverWindow::_BuildMobileView()
{
	bool phone = IsPhone(this);
	SettingsPage* root = new SettingsPage("settings",
		B_TRANSLATE_SYSTEM_NAME("ScreenSaver"));
	fMobileTable = root->SetTable();

	if (phone) {
		fMobileNavigation = new NavigationView("mobile");
		fMobileNavigation->Push(root);
		return fMobileNavigation;
	}

	return new SplitView("split", root, _BuildMobilePage(fMobilePage, false));
}


BView*
ScreenSaverWindow::_BuildMobilePage(MobilePage which, bool phone)
{
	const char* title = "";
	switch (which) {
		case kMobileRunTime:
			title = B_TRANSLATE("Start screensaver");
			break;
		case kMobileOffTime:
			title = B_TRANSLATE("Turn off screen");
			break;
		case kMobileLockTime:
			title = B_TRANSLATE("Password lock");
			break;
		case kMobileModules:
			title = B_TRANSLATE("Screensavers");
			break;
		case kMobileOptions:
			title = B_TRANSLATE("Screensaver settings");
			break;
		case kMobilePassword:
			title = B_TRANSLATE("Use custom password");
			break;
		case kMobileNoPage:
			break;
	}

	SettingsPage* page = new SettingsPage("page", title,
		phone ? B_TRANSLATE_SYSTEM_NAME("ScreenSaver") : NULL,
		phone ? new BMessage(kMsgMobileBack) : NULL);

	if (which == kMobilePassword) {
		page->AddTrailing(new MetalButton("done", B_TRANSLATE("Done"),
			new BMessage(kMsgMobilePasswordDone)));
		fMobilePassword = new BTextControl("password",
			B_TRANSLATE("Password:"), "", NULL);
		fMobilePassword->TextView()->HideTyping(true);
		fMobileConfirm = new BTextControl("confirm",
			B_TRANSLATE("Confirm password:"), "", NULL);
		fMobileConfirm->TextView()->HideTyping(true);

		BGroupView* content = new BGroupView(B_VERTICAL);
		content->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		BLayoutBuilder::Group<>(content)
			.SetInsets(B_USE_WINDOW_SPACING)
			.AddGrid()
				.AddTextControl(fMobilePassword, 0, 0)
				.AddTextControl(fMobileConfirm, 0, 1)
			.End()
			.AddGlue();
		page->SetContent(content);
		return page;
	}

	if (which != kMobileOptions) {
		fMobilePageTable = page->SetTable();
		return page;
	}

	// The preview and the screensaver's own settings, in the desktop
	// settings box: the screensaver puts its controls there whenever it is
	// chosen. They go back to the Screensavers view with the page.
	PreviewView* preview = fModulesView->fPreviewView;
	preview->RemoveSelf();
	BBox* box = fModulesView->fSettingsBox;
	box->RemoveSelf();
	box->SetLabel((const char*)NULL);
	box->SetBorder(B_NO_BORDER);
	box->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));

	fMobileOptions = new BGroupView(B_VERTICAL);
	fMobileOptions->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	fMobileOptions->GroupLayout()->SetInsets(B_USE_WINDOW_SPACING);
	BLayoutBuilder::Group<>(fMobileOptions->GroupLayout())
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(preview)
			.AddGlue()
		.End()
		.Add(box, 1);
	page->SetContent(fMobileOptions);
	PostMessage(kMsgMobileReopenSaver);
	return page;
}


// Puts the preview and the settings box back into the Screensavers view
// before the page holding them goes.
void
ScreenSaverWindow::_RestoreSettingsBox()
{
	if (fMobileOptions == NULL)
		return;

	PreviewView* preview = fModulesView->fPreviewView;
	preview->RemoveSelf();
	BBox* box = fModulesView->fSettingsBox;
	box->RemoveSelf();
	box->SetBorder(B_FANCY_BORDER);
	box->SetLabel(B_TRANSLATE("Screensaver settings"));
	box->SetExplicitMaxSize(BSize(B_SIZE_UNSET, B_SIZE_UNSET));

	// ModulesView: [preview, list, Test] beside the settings box
	BGroupLayout* layout
		= dynamic_cast<BGroupLayout*>(fModulesView->GetLayout());
	BGroupLayout* column = layout != NULL
		? dynamic_cast<BGroupLayout*>(layout->ItemAt(0)) : NULL;
	if (column != NULL)
		column->AddView(0, preview);
	if (layout != NULL)
		layout->AddView(box);
	fMobileOptions = NULL;
	PostMessage(kMsgMobileReopenSaver);
}


void
ScreenSaverWindow::_ShowMobilePage(MobilePage page)
{
	if (fMobileNavigation != NULL) {
		_RestoreSettingsBox();
		while (fMobileNavigation->Back())
			;
		fMobilePageTable = NULL;
		fMobilePassword = fMobileConfirm = NULL;
		fMobilePage = page;
		if (page != kMobileNoPage)
			fMobileNavigation->Push(_BuildMobilePage(page, true));
		_UpdateMobile();
		return;
	}

	SplitView* split = fPresentation.TabletSplit();
	if (split == NULL)
		return;
	_RestoreSettingsBox();
	fMobilePageTable = NULL;
	fMobilePassword = fMobileConfirm = NULL;
	fMobilePage = page == kMobileNoPage ? kMobileModules : page;
	split->SetDetail(_BuildMobilePage(fMobilePage, false));
	_UpdateMobile();
}


void
ScreenSaverWindow::_UpdateMobile()
{
	if (!fPresentation.IsMobile())
		return;

	FadeView* fade = fFadeView;
	bool phone = fMobileNavigation != NULL;
	RowAccessory chevron = phone ? B_ROW_CHEVRON : B_ROW_NO_ACCESSORY;
	bool enabled = fade->fEnableCheckBox->Value() == B_CONTROL_ON;

	if (fMobileTable != NULL) {
		TableRefill refill(fMobileTable);
		TableView* table = fMobileTable;
		int32 selected = -1;

		AddHeader(table, B_TRANSLATE("General"));
		AddSwitch(table, fade->fEnableCheckBox->Label(), enabled,
			new BMessage(kMsgMobileEnable));
		if (enabled) {
			BMessage* message = new BMessage(kMsgMobilePage);
			message->AddInt32("page", kMobileRunTime);
			AddRow(table, B_TRANSLATE("Start screensaver"),
				TimeLabel(fade->fRunSlider->Time()), message, chevron);
			if (fMobilePage == kMobileRunTime)
				selected = table->CountItems() - 1;

			if (fade->fTurnOffCheckBox->IsEnabled()) {
				bool off = fade->fTurnOffCheckBox->Value() == B_CONTROL_ON;
				AddSwitch(table, fade->fTurnOffCheckBox->Label(), off,
					new BMessage(kMsgMobileTurnOff));
				if (off) {
					message = new BMessage(kMsgMobilePage);
					message->AddInt32("page", kMobileOffTime);
					AddRow(table, B_TRANSLATE("Turn off screen after"),
						TimeLabel(fade->fTurnOffSlider->Time()), message,
						chevron);
					if (fMobilePage == kMobileOffTime)
						selected = table->CountItems() - 1;
				}
			}

			AddHeader(table, B_TRANSLATE("Password"));
			bool lock = fade->fPasswordCheckBox->Value() == B_CONTROL_ON;
			AddSwitch(table, fade->fPasswordCheckBox->Label(), lock,
				new BMessage(kMsgMobileLock));
			if (lock) {
				message = new BMessage(kMsgMobilePage);
				message->AddInt32("page", kMobileLockTime);
				AddRow(table, B_TRANSLATE("Lock after"),
					TimeLabel(fade->fPasswordSlider->Time()), message,
					chevron);
				if (fMobilePage == kMobileLockTime)
					selected = table->CountItems() - 1;
				AddRow(table, RowTitle(fade->fPasswordButton->Label()),
					fSettings.UseSystemPassword()
						? B_TRANSLATE("Use system password")
						: B_TRANSLATE("Use custom password"),
					new BMessage(kMsgMobileLockMethod), B_ROW_CHEVRON);
				if (fMobilePage == kMobilePassword)
					selected = table->CountItems() - 1;
			}
		}

		AddHeader(table, B_TRANSLATE("Screensaver"));
		BMessage* message = new BMessage(kMsgMobilePage);
		message->AddInt32("page", kMobileModules);
		const char* name = fSettings.ModuleName();
		AddRow(table, B_TRANSLATE("Screensaver"),
			name[0] != '\0' ? name : B_TRANSLATE("Blackness"), message,
			chevron);
		if (fMobilePage == kMobileModules)
			selected = table->CountItems() - 1;
		message = new BMessage(kMsgMobilePage);
		message->AddInt32("page", kMobileOptions);
		AddRow(table, B_TRANSLATE("Screensaver settings"), NULL, message,
			chevron);
		if (fMobilePage == kMobileOptions)
			selected = table->CountItems() - 1;
		AddRow(table, fModulesView->fTestButton->Label(), NULL,
			new BMessage(kMsgMobileTest));

		if (enabled) {
			AddHeader(table, B_TRANSLATE("Screen corners"));
			message = new BMessage(kMsgMobileCorner);
			message->AddBool("never", false);
			AddRow(table, RowTitle(fade->fFadeNowText->Text()),
				CornerLabel(fade->fFadeNow->Corner()), message, B_ROW_CHEVRON);
			message = new BMessage(kMsgMobileCorner);
			message->AddBool("never", true);
			AddRow(table, RowTitle(fade->fFadeNeverText->Text()),
				CornerLabel(fade->fFadeNever->Corner()), message,
				B_ROW_CHEVRON);
		}

		if (!phone && selected >= 0)
			HighlightRow(table, selected);
	}

	if (fMobilePageTable == NULL)
		return;

	TableRefill refill(fMobilePageTable);
	TableView* table = fMobilePageTable;
	if (fMobilePage == kMobileModules) {
		BListView* list = fModulesView->fScreenSaversListView;
		AddHeader(table, B_TRANSLATE("Screensavers"));
		for (int32 i = 0; i < list->CountItems(); i++) {
			BStringItem* item = dynamic_cast<BStringItem*>(list->ItemAt(i));
			if (item == NULL)
				continue;
			BMessage* message = new BMessage(kMsgMobileSaver);
			message->AddInt32("item", i);
			AddRow(table, item->Text(), NULL, message,
				item->IsSelected() ? B_ROW_CHECK : B_ROW_NO_ACCESSORY);
		}
		return;
	}

	TimeSlider* slider = NULL;
	if (fMobilePage == kMobileRunTime)
		slider = fade->fRunSlider;
	else if (fMobilePage == kMobileOffTime)
		slider = fade->fTurnOffSlider;
	else if (fMobilePage == kMobileLockTime)
		slider = fade->fPasswordSlider;
	if (slider == NULL)
		return;

	if (!slider->IsEnabled()) {
		table->SetEmptyText(B_TRANSLATE("Not available"));
		return;
	}
	int32 minimum, maximum;
	slider->GetLimits(&minimum, &maximum);
	AddHeader(table, B_TRANSLATE("After"));
	for (int32 value = minimum; value <= maximum; value++) {
		BMessage* message = new BMessage(kMsgMobileTime);
		message->AddInt32("value", value);
		AddRow(table, TimeLabel(TimeSlider::TimeAt(value)), NULL, message,
			slider->Value() == value ? B_ROW_CHECK : B_ROW_NO_ACCESSORY);
	}
}


bool
ScreenSaverWindow::_HandleMobileMessage(BMessage* message)
{
	FadeView* fade = fFadeView;

	switch (message->what) {
		case BMobileKit::B_MOBILE_VIEW_CHANGED:
			_SetMobileView(message->GetBool("mobile", false));
			return true;

		case kMsgMobileRebuild:
			if (fPresentation.NeedsRebuild(this))
				_RebuildMobile();
			return true;

		case kMsgMobileBack:
			_RestoreSettingsBox();
			if (fMobileNavigation != NULL && fMobileNavigation->Back()) {
				fMobilePageTable = NULL;
				fMobilePassword = fMobileConfirm = NULL;
				fMobilePage = kMobileNoPage;
			}
			return true;

		case kMsgMobilePage:
			_ShowMobilePage(
				(MobilePage)message->GetInt32("page", kMobileNoPage));
			return true;

		case kMsgMobileRefresh:
			_UpdateMobile();
			return true;

		case kMsgMobileReopenSaver:
			// A screensaver lays its settings out once, for the size of the
			// box it is given: give it the box's new size.
			Layout(true);
			fModulesView->SaveState();
			fModulesView->_CloseSaver();
			fModulesView->_OpenSaver();
			return true;

		case kMsgMobileEnable:
		case kMsgMobileTurnOff:
		case kMsgMobileLock:
		{
			BCheckBox* box = fade->fEnableCheckBox;
			uint32 what = kMsgEnableScreenSaverBox;
			if (message->what == kMsgMobileTurnOff) {
				box = fade->fTurnOffCheckBox;
				what = kMsgTurnOffCheckBox;
			} else if (message->what == kMsgMobileLock) {
				box = fade->fPasswordCheckBox;
				what = kMsgPasswordCheckBox;
			}
			box->SetValue(box->Value() == B_CONTROL_ON
				? B_CONTROL_OFF : B_CONTROL_ON);
			PostMessage(what, fade);
			if (what == kMsgTurnOffCheckBox) {
				// the desktop saves this with the slider, or on closing
				PostMessage(kMsgTurnOffSliderChanged, fade);
			}
			PostMessage(kMsgMobileRefresh);
			return true;
		}

		case kMsgMobileLockMethod:
		{
			ActionSheet* sheet = new ActionSheet(this,
				RowTitle(fade->fPasswordButton->Label()));
			sheet->AddAction(B_TRANSLATE("Use system password"),
				BMessage(kMsgMobileSystemPassword));
			BMessage custom(kMsgMobilePage);
			custom.AddInt32("page", kMobilePassword);
			sheet->AddAction(B_TRANSLATE("Use custom password"), custom);
			sheet->Open();
			return true;
		}

		case kMsgMobileSystemPassword:
			// as PasswordWindow does
			fSettings.SetLockMethod("system");
			fSettings.SetPassword("");
			fSettings.Save();
			if (fMobilePage == kMobilePassword) {
				BMessage back(fMobileNavigation != NULL ? kMsgMobileBack
					: kMsgMobilePage);
				back.AddInt32("page", kMobileModules);
				PostMessage(&back);
			}
			PostMessage(kMsgMobileRefresh);
			return true;

		case kMsgMobilePasswordDone:
		{
			if (fMobilePassword == NULL || fMobileConfirm == NULL)
				return true;
			if (strcmp(fMobilePassword->Text(), fMobileConfirm->Text()) != 0) {
				(new Toast(this,
					B_TRANSLATE("Passwords don't match. Please try again."),
					B_GLYPH_NONE))->Go();
				return true;
			}
			fSettings.SetLockMethod("custom");
			fSettings.SetPassword(crypt(fMobilePassword->Text(), NULL));
			fSettings.Save();
			(new Toast(this, B_TRANSLATE("Password set")))->Go();
			BMessage back(fMobileNavigation != NULL ? kMsgMobileBack
				: kMsgMobilePage);
			back.AddInt32("page", kMobileModules);
			PostMessage(&back);
			PostMessage(kMsgMobileRefresh);
			return true;
		}

		case kMsgMobileTime:
		{
			TimeSlider* slider = NULL;
			uint32 what = 0;
			if (fMobilePage == kMobileRunTime) {
				slider = fade->fRunSlider;
				what = kMsgRunSliderChanged;
			} else if (fMobilePage == kMobileOffTime) {
				slider = fade->fTurnOffSlider;
				what = kMsgTurnOffSliderChanged;
			} else if (fMobilePage == kMobileLockTime) {
				slider = fade->fPasswordSlider;
				what = kMsgPasswordSliderChanged;
			}
			if (slider != NULL && slider->IsEnabled()) {
				slider->SetValue(message->GetInt32("value", slider->Value()));
				PostMessage(what, fade);
				PostMessage(kMsgMobileRefresh);
			}
			return true;
		}

		case kMsgMobileSaver:
			fModulesView->fScreenSaversListView->Select(
				message->GetInt32("item", 0));
			PostMessage(kMsgMobileRefresh);
			return true;

		case kMsgMobileTest:
			PostMessage(kMsgTestSaver, fModulesView);
			return true;

		case kMsgMobileCorner:
		{
			bool never = message->GetBool("never", false);
			BTextView* text = never ? fade->fFadeNeverText : fade->fFadeNowText;
			ActionSheet* sheet = new ActionSheet(this, RowTitle(text->Text()));
			static const screen_corner kCorners[] = {
				NO_CORNER, UP_LEFT_CORNER, UP_RIGHT_CORNER, DOWN_LEFT_CORNER,
				DOWN_RIGHT_CORNER
			};
			for (size_t i = 0; i < sizeof(kCorners) / sizeof(kCorners[0]);
					i++) {
				BMessage choice(kMsgMobileCornerChosen);
				choice.AddBool("never", never);
				choice.AddInt32("corner", kCorners[i]);
				sheet->AddAction(CornerLabel(kCorners[i]), choice);
			}
			sheet->Open();
			return true;
		}

		case kMsgMobileCornerChosen:
		{
			bool never = message->GetBool("never", false);
			ScreenCornerSelector* selector
				= never ? fade->fFadeNever : fade->fFadeNow;
			selector->SetCorner(
				(screen_corner)message->GetInt32("corner", NO_CORNER));
			PostMessage(never ? kMsgNeverFadeCornerChanged
				: kMsgFadeCornerChanged, fade);
			PostMessage(kMsgMobileRefresh);
			return true;
		}
	}
	return false;
}
