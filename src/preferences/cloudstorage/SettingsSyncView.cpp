/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "SettingsSyncView.h"

#include <math.h>
#include <string.h>

#include <Alert.h>
#include <Bitmap.h>
#include <Button.h>
#include <CardLayout.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <ControlLook.h>
#include <IconUtils.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <Mime.h>
#include <NodeInfo.h>
#include <PopUpMenu.h>
#include <RadioButton.h>
#include <Roster.h>
#include <ScrollBar.h>
#include <ScrollView.h>
#include <SeparatorView.h>
#include <StringList.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>
#include <Window.h>

#include <CloudStorage.h>

#include "Utilities.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SettingsSyncView"


static const uint32 kMsgAccountChosen = 'svac';
static const uint32 kMsgPassphrase = 'svpp';
static const uint32 kMsgTurnOn = 'svon';
static const uint32 kMsgTurnOff = 'svof';
static const uint32 kMsgTurnOffConfirmed = 'svoc';
static const uint32 kMsgSyncNow = 'svnw';
static const uint32 kMsgItemToggled = 'svit';
static const uint32 kMsgApplyNow = 'svap';
static const uint32 kMsgDeviceName = 'svdn';

// A passphrase shorter than this gets a warning.
static const int32 kShortPassphrase = 8;


// #pragma mark - texts


BString
SettingsSyncStatusText(const BMessage& sync)
{
	BString text;
	switch (sync.GetInt32("state", kCloudSettingsOff)) {
		case kCloudSettingsOff:
			return B_TRANSLATE("Off");
		case kCloudSettingsStarting:
			return B_TRANSLATE("Waiting for Cloud Storage to start"
				B_UTF8_ELLIPSIS);
		case kCloudSettingsWorking:
			return B_TRANSLATE("Syncing settings" B_UTF8_ELLIPSIS);
		case kCloudSettingsError:
			text = sync.GetString("error", "");
			if (text.IsEmpty())
				text = B_TRANSLATE("Settings cannot be synced");
			return text;
		default:
			break;
	}

	int32 waiting = 0;
	int32 problems = 0;
	BMessage item;
	for (int32 i = 0; sync.FindMessage("item", i, &item) == B_OK; i++) {
		int32 state = item.GetInt32("state", kCloudItemIdle);
		if (state == kCloudItemWaiting)
			waiting++;
		else if (state == kCloudItemError)
			problems++;
	}
	if (problems > 0) {
		return problems == 1
			? BString(B_TRANSLATE("An application's settings cannot be "
				"synced"))
			: BString(B_TRANSLATE("Some applications' settings cannot be "
				"synced"));
	}
	if (waiting > 0) {
		return B_TRANSLATE("New settings wait for an application to quit");
	}
	if (sync.GetInt64("last_sync", 0) == 0)
		return B_TRANSLATE("On");
	text.SetToFormat(B_TRANSLATE("Up to date. Last checked: %s"),
		LastSyncText(sync).String());
	return text;
}


BString
SettingsItemStatusText(const BMessage& item)
{
	BString text;
	switch (item.GetInt32("state", kCloudItemIdle)) {
		case kCloudItemOff:
			return B_TRANSLATE("Not synced on this computer");
		case kCloudItemNotInstalled:
			text.SetToFormat(B_TRANSLATE("Install %s to get its settings"),
				item.GetString("name", ""));
			return text;
		case kCloudItemSyncing:
			return B_TRANSLATE("Syncing" B_UTF8_ELLIPSIS);
		case kCloudItemError:
			text = item.GetString("error", "");
			if (text.IsEmpty())
				text = B_TRANSLATE("Cannot be synced");
			return text;
		case kCloudItemWaiting:
			text.SetToFormat(B_TRANSLATE("Settings from %s are put in place "
				"when %s quits"), item.GetString("source", ""),
				item.GetString("waiting_for", ""));
			return text;
		default:
			break;
	}

	const char* signature = item.GetString("signature", "");
	entry_ref ref;
	if (signature[0] != '\0'
		&& be_roster->FindApp(signature, &ref) != B_OK) {
		return B_TRANSLATE("Not installed here: its settings are ready for "
			"when it is");
	}

	if (item.GetInt64("last_sync", 0) == 0) {
		return item.GetBool("seed", false)
			? BString(B_TRANSLATE("Given to computers that have none yet"))
			: BString(B_TRANSLATE("Up to date"));
	}
	BString when = LastSyncText(item);
	if (item.GetInt32("direction", 0) == 2) {
		text.SetToFormat(B_TRANSLATE("Came from %s: %s"),
			item.GetString("source", ""), when.String());
	} else
		text.SetToFormat(B_TRANSLATE("Sent from this computer: %s"),
			when.String());
	return text;
}


static BBitmap*
icon_for_type(const char* type, float size)
{
	BMimeType mime(type);
	uint8* data = NULL;
	size_t length = 0;
	if (mime.GetIcon(&data, &length) != B_OK)
		return NULL;
	BBitmap* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
	status_t status = BIconUtils::GetVectorIcon(data, length, bitmap);
	delete[] data;
	if (status != B_OK) {
		delete bitmap;
		return NULL;
	}
	return bitmap;
}


BBitmap*
SettingsItemIcon(const BMessage& item, float size)
{
	const char* signature = item.GetString("signature", "");
	entry_ref ref;
	if (signature[0] != '\0'
		&& be_roster->FindApp(signature, &ref) == B_OK) {
		BBitmap* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1),
			B_RGBA32);
		if (BNodeInfo::GetTrackerIcon(&ref, bitmap, (icon_size)(int)size)
				== B_OK) {
			return bitmap;
		}
		delete bitmap;
	}
	// no application of its own (network shares), or not installed
	const char* type = signature[0] == '\0'
		? "application/x-vnd.Be-volume" : B_APP_MIME_TYPE;
	BBitmap* bitmap = icon_for_type(type, size);
	if (bitmap == NULL)
		bitmap = icon_for_type(B_APP_MIME_TYPE, size);
	return bitmap;
}


void
SettingsSyncAccounts(const BMessage& state, BMessage& _accounts)
{
	_accounts.MakeEmpty();
	BMessage account;
	for (int32 i = 0; state.FindMessage("account", i, &account) == B_OK;
			i++) {
		int32 accountState = account.GetInt32("state", 0);
		if (accountState == kCloudStateSigningIn
			|| accountState == kCloudStateNeedsSignIn) {
			continue;
		}
		BMessage shown;
		shown.AddString("id", account.GetString("id", ""));
		shown.AddString("name", account.GetString("name", ""));
		_accounts.AddMessage("account", &shown);
	}
}


BString
SettingsSyncAccountName(const BMessage& state, const char* id)
{
	BMessage account;
	for (int32 i = 0; state.FindMessage("account", i, &account) == B_OK;
			i++) {
		if (strcmp(account.GetString("id", ""), id) == 0)
			return account.GetString("name", id);
	}
	return id;
}


BString
SettingsSyncDevicesText(const BMessage& sync)
{
	BStringList names;
	BMessage device;
	for (int32 i = 0; sync.FindMessage("device", i, &device) == B_OK; i++) {
		BString name(device.GetString("name", ""));
		if (device.GetBool("this", false)) {
			BString self;
			self.SetToFormat(B_TRANSLATE("%s (this one)"), name.String());
			name = self;
		}
		names.Add(name);
	}
	if (names.IsEmpty())
		return B_TRANSLATE("Only this one");
	return names.Join(", ");
}


static BTextView*
make_text(const char* name)
{
	BTextView* view = new BTextView(name);
	view->MakeEditable(false);
	view->MakeSelectable(false);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	view->SetLowUIColor(B_PANEL_BACKGROUND_COLOR);
	rgb_color color = ui_color(B_PANEL_TEXT_COLOR);
	view->SetFontAndColor(be_plain_font, B_FONT_ALL, &color);
	view->SetWordWrap(true);
	view->SetExplicitMinSize(BSize(be_plain_font->Size() * 20,
		B_SIZE_UNSET));
	return view;
}


static BStringView*
make_note(const char* name, const char* text)
{
	BStringView* view = new BStringView(name, text);
	view->SetHighUIColor(B_PANEL_TEXT_COLOR, B_LIGHTEN_1_TINT);
	view->SetExplicitMinSize(BSize(0, B_SIZE_UNSET));
	view->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	view->SetTruncation(B_TRUNCATE_END);
	return view;
}


static BStringView*
make_label(const char* text)
{
	BStringView* view = new BStringView(NULL, text);
	view->SetAlignment(B_ALIGN_RIGHT);
	return view;
}


// #pragma mark - SyncHeaderView


/*!	The two arrows of syncing, a title, and a line on how it is doing. */
class SyncHeaderView : public BView {
public:
	SyncHeaderView()
		:
		BView("header", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE)
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		SetLowUIColor(B_PANEL_BACKGROUND_COLOR);
		font_height height;
		be_plain_font->GetHeight(&height);
		fLine = ceilf(height.ascent + height.descent + height.leading);
		SetExplicitMinSize(BSize(fLine * 12, fLine * 2.6f));
		SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, fLine * 2.6f));
	}

	void SetSync(const BMessage& sync)
	{
		fSync = sync;
		Invalidate();
	}

	virtual void Draw(BRect updateRect)
	{
		BRect bounds = Bounds();
		BRect badge(0, 0, bounds.Height(), bounds.Height());
		_DrawBadge(badge);

		float left = badge.right + be_control_look->DefaultItemSpacing();
		float width = bounds.right - left;

		BFont title(be_bold_font);
		title.SetSize(be_plain_font->Size() * 1.25f);
		SetFont(&title);
		font_height height;
		title.GetHeight(&height);
		SetHighUIColor(B_PANEL_TEXT_COLOR);
		DrawString(B_TRANSLATE("Settings Sync"),
			BPoint(left, ceilf(height.ascent) + 1));

		SetFont(be_plain_font);
		be_plain_font->GetHeight(&height);
		float baseline = bounds.bottom - ceilf(height.descent) - 2;
		float dot = floorf(fLine * 0.5f);
		BRect circle(left, baseline - dot, left + dot, baseline);
		SetHighColor(_StatusColor());
		FillEllipse(circle);
		SetHighUIColor(B_PANEL_TEXT_COLOR);
		BString status = SettingsSyncStatusText(fSync);
		TruncateString(&status, B_TRUNCATE_END,
			width - dot - be_control_look->DefaultLabelSpacing());
		DrawString(status, BPoint(circle.right
			+ be_control_look->DefaultLabelSpacing(), baseline));
	}

private:
	rgb_color _StatusColor() const
	{
		switch (fSync.GetInt32("state", kCloudSettingsOff)) {
			case kCloudSettingsIdle:
			{
				BMessage item;
				for (int32 i = 0; fSync.FindMessage("item", i, &item) == B_OK;
						i++) {
					if (item.GetInt32("state", 0) == kCloudItemError)
						return make_color(230, 150, 30);
				}
				return make_color(60, 180, 75);
			}
			case kCloudSettingsWorking:
			case kCloudSettingsStarting:
				return make_color(60, 130, 220);
			case kCloudSettingsError:
				return make_color(220, 60, 50);
			default:
				return tint_color(ui_color(B_PANEL_BACKGROUND_COLOR),
					B_DARKEN_3_TINT);
		}
	}

	void _DrawBadge(BRect frame)
	{
		// a rounded tile with two arrows going round
		float side = floorf(min_c(frame.Width(), frame.Height()));
		BRect tile(0, 0, side, side);
		tile.OffsetTo(frame.LeftTop());
		PushState();
		SetDrawingMode(B_OP_ALPHA);
		SetHighColor(60, 130, 220);
		FillRoundRect(tile, side / 5, side / 5);

		SetHighColor(255, 255, 255);
		SetPenSize(max_c(1.5f, side / 12));
		SetLineMode(B_ROUND_CAP, B_ROUND_JOIN);
		BPoint center(tile.left + side / 2, tile.top + side / 2);
		float radius = side * 0.27f;
		StrokeArc(center, radius, radius, 20, 140);
		StrokeArc(center, radius, radius, 200, 140);

		// the arrow heads, at the ends of the arcs that turn clockwise
		float head = side * 0.12f;
		BPoint a(center.x + radius * cosf(20 * M_PI / 180),
			center.y - radius * sinf(20 * M_PI / 180));
		FillTriangle(a + BPoint(-head, -head * 0.2f),
			a + BPoint(head, -head * 0.2f), a + BPoint(0, head));
		BPoint b(center.x + radius * cosf(200 * M_PI / 180),
			center.y - radius * sinf(200 * M_PI / 180));
		FillTriangle(b + BPoint(-head, head * 0.2f),
			b + BPoint(head, head * 0.2f), b + BPoint(0, -head));
		PopState();
	}

	BMessage	fSync;
	float		fLine;
};


// #pragma mark - SettingsItemRow


/*!	The icon of an item's application. */
class ItemIconView : public BView {
public:
	ItemIconView(float size)
		:
		BView("icon", B_WILL_DRAW),
		fBitmap(NULL),
		fSize(size)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		SetExplicitSize(BSize(size - 1, size - 1));
	}

	~ItemIconView()
	{
		delete fBitmap;
	}

	void SetItem(const BMessage& item)
	{
		BString signature(item.GetString("signature", ""));
		int32 state = item.GetInt32("state", 0);
		bool installed = state != kCloudItemNotInstalled;
		if (fBitmap != NULL && signature == fSignature
			&& installed == fInstalled) {
			return;
		}
		delete fBitmap;
		fBitmap = SettingsItemIcon(item, fSize);
		fSignature = signature;
		fInstalled = installed;
		Invalidate();
	}

	virtual void Draw(BRect updateRect)
	{
		if (fBitmap == NULL)
			return;
		SetDrawingMode(B_OP_ALPHA);
		SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
		DrawBitmap(fBitmap, fBitmap->Bounds(), Bounds(),
			B_FILTER_BITMAP_BILINEAR);
	}

private:
	BBitmap*	fBitmap;
	float		fSize;
	BString		fSignature;
	bool		fInstalled;
};


/*!	An application whose settings can be synced: whether they are, and how
	that is going; "Apply now" when settings from another computer wait for
	the application to quit.
*/
class SettingsItemRow : public BView {
public:
	SettingsItemRow(const BMessage& item, BHandler* target)
		:
		BView("item", 0),
		fID(item.GetString("id", ""))
	{
		// a list: white like the others, apart from the panel around it
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		SetLowUIColor(B_LIST_BACKGROUND_COLOR);
		float size = be_control_look->ComposeIconSize(32).Width() + 1;
		fIcon = new ItemIconView(size);

		BMessage* message = new BMessage(kMsgItemToggled);
		message->AddString("item", fID);
		fCheck = new BCheckBox("check", item.GetString("name", ""), message);
		fStatus = make_note("status", "");
		fStatus->SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		fStatus->SetLowUIColor(B_LIST_BACKGROUND_COLOR);
		fCheck->SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		fCheck->SetLowUIColor(B_LIST_BACKGROUND_COLOR);

		message = new BMessage(kMsgApplyNow);
		message->AddString("item", fID);
		fApply = new BButton("apply", B_TRANSLATE("Apply now"), message);

		fStatus->SetExplicitAlignment(BAlignment(B_ALIGN_LEFT,
			B_ALIGN_MIDDLE));
		fCheck->SetExplicitAlignment(BAlignment(B_ALIGN_LEFT,
			B_ALIGN_MIDDLE));
		fCheck->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		BLayoutBuilder::Group<>(this, B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.Add(fIcon)
			.AddGroup(B_VERTICAL, 0, 1.0f)
				.Add(fCheck)
				.Add(fStatus)
			.End()
			.Add(fApply);
		SetItem(item);
		fTarget = target;
	}

	void AttachedToWindow()
	{
		BView::AttachedToWindow();
		fCheck->SetTarget(fTarget);
		fApply->SetTarget(fTarget);
	}

	const BString& ID() const { return fID; }

	void SetItem(const BMessage& item)
	{
		fIcon->SetItem(item);
		fCheck->SetLabel(item.GetString("name", ""));
		fCheck->SetValue(item.GetBool("enabled", true)
			? B_CONTROL_ON : B_CONTROL_OFF);
		BString tip(item.GetString("description", ""));
		fCheck->SetToolTip(tip.IsEmpty() ? NULL : tip.String());
		fIcon->SetToolTip(tip.IsEmpty() ? NULL : tip.String());

		int32 state = item.GetInt32("state", kCloudItemIdle);
		BString status = SettingsItemStatusText(item);
		if (status != fStatus->Text())
			fStatus->SetText(status);
		if (state == kCloudItemError)
			fStatus->SetHighColor(ui_color(B_FAILURE_COLOR));
		else
			fStatus->SetHighUIColor(B_LIST_ITEM_TEXT_COLOR, B_LIGHTEN_1_TINT);
		fStatus->SetToolTip(status);
		bool waiting = state == kCloudItemWaiting;
		if (fApply->IsHidden(fApply) == waiting) {
			if (waiting)
				fApply->Show();
			else
				fApply->Hide();
		}
	}

private:
	BString			fID;
	ItemIconView*	fIcon;
	BCheckBox*		fCheck;
	BStringView*	fStatus;
	BButton*		fApply;
	BHandler*		fTarget;
};


// #pragma mark - ItemsView


/*!	The rows, in a scroll view: as many as fit show, the others are
	scrolled to.
*/
class ItemsView : public BGroupView {
public:
	ItemsView()
		:
		BGroupView("items", B_VERTICAL, B_USE_SMALL_SPACING)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		SetLowUIColor(B_LIST_BACKGROUND_COLOR);
		GroupLayout()->SetInsets(B_USE_SMALL_SPACING);
	}

	virtual BSize MinSize()
	{
		// about three rows; the scroll bar shows the rest
		BSize size = BGroupView::MinSize();
		float row = be_control_look->ComposeIconSize(32).Height()
			+ be_control_look->DefaultItemSpacing();
		return BSize(size.width, min_c(size.height, row * 3));
	}

	virtual void DoLayout()
	{
		BGroupView::DoLayout();
		BScrollBar* bar = ScrollBar(B_VERTICAL);
		if (bar == NULL)
			return;
		float height = 0;
		int32 count = GroupLayout()->CountItems();
		for (int32 i = 0; i < count; i++) {
			BLayoutItem* item = GroupLayout()->ItemAt(i);
			if (item->IsVisible())
				height = max_c(height, item->Frame().bottom);
		}
		height += be_control_look->DefaultItemSpacing() / 2;
		float visible = Bounds().Height();
		float range = max_c(0, height - visible);
		bar->SetRange(0, range);
		bar->SetProportion(height > 0 ? min_c(1, visible / height) : 1);
		bar->SetSteps(be_plain_font->Size() * 2, visible);
	}
};


// #pragma mark - SettingsSyncView


SettingsSyncView::SettingsSyncView()
	:
	BView("settings sync", 0),
	fTurningOn(false),
	fProbedExists(false),
	fRows(10)
{
	SetViewUIColor(B_PANEL_BACKGROUND_COLOR);

	fHeader = new SyncHeaderView;
	BView* cards = new BView("sync cards", 0);
	fCards = new BCardLayout;
	cards->SetLayout(fCards);
	fCards->AddView(_MakeOff());
	fCards->AddView(_MakeOn());
	fCards->SetVisibleItem((int32)0);

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.Add(fHeader)
		.Add(cards, 1);
}


SettingsSyncView::~SettingsSyncView()
{
}


BView*
SettingsSyncView::_MakeOff()
{
	BTextView* intro = make_text("intro");
	intro->SetText(B_TRANSLATE("Keep your accounts and the settings of your "
		"applications the same on all your computers: set up a new computer "
		"by signing in to your cloud storage and turning this on. The "
		"settings are kept encrypted in a hidden folder of the account."));

	fAccountMenu = new BPopUpMenu(B_TRANSLATE("Choose an account"));
	fAccountField = new BMenuField("account",
		B_TRANSLATE("Keep settings in:"), fAccountMenu);

	fFoundText = make_text("found");

	fPassphrase = new BTextControl("passphrase", B_TRANSLATE("Passphrase:"),
		"", NULL);
	fPassphrase->TextView()->HideTyping(true);
	fPassphrase->SetModificationMessage(new BMessage(kMsgPassphrase));
	fRepeat = new BTextControl("repeat", B_TRANSLATE("Repeat:"), "", NULL);
	fRepeat->TextView()->HideTyping(true);
	fRepeat->SetModificationMessage(new BMessage(kMsgPassphrase));

	fPreferLabel = new BStringView("prefer label",
		B_TRANSLATE("Where both have settings of an application:"));
	fPreferCloud = new BRadioButton("prefer cloud",
		B_TRANSLATE("Use the ones in the cloud"), NULL);
	fPreferLocal = new BRadioButton("prefer local",
		B_TRANSLATE("Keep this computer's"), NULL);
	fPreferCloud->SetValue(B_CONTROL_ON);

	fTurnOn = new BButton("turn on", B_TRANSLATE("Turn on"),
		new BMessage(kMsgTurnOn));

	BView* view = new BView("off", 0);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutBuilder::Group<>(view, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.Add(intro)
		.AddGrid(B_USE_SMALL_SPACING, B_USE_SMALL_SPACING)
			.SetColumnWeight(0, 0.0f)
			.SetColumnWeight(1, 1.0f)
			.AddMenuField(fAccountField, 0, 0)
			.Add(fFoundText, 1, 1)
			.AddTextControl(fPassphrase, 0, 2)
			.AddTextControl(fRepeat, 0, 3)
		.End()
		.AddGroup(B_VERTICAL, 0)
			.Add(fPreferLabel)
			.AddGroup(B_VERTICAL, 0)
				.SetInsets(B_USE_DEFAULT_SPACING, 0, 0, 0)
				.Add(fPreferCloud)
				.Add(fPreferLocal)
			.End()
		.End()
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(fTurnOn)
		.End()
		.AddGlue();
	return view;
}


BView*
SettingsSyncView::_MakeOn()
{
	fWhere = new BStringView("where", "");
	fWhere->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	fDeviceName = new BTextControl("device name", NULL, "",
		new BMessage(kMsgDeviceName));
	fDevices = new BStringView("devices", "");
	fDevices->SetTruncation(B_TRUNCATE_END);
	fDevices->SetExplicitMinSize(BSize(0, B_SIZE_UNSET));
	fDevices->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	fProblem = make_text("problem");
	rgb_color red = ui_color(B_FAILURE_COLOR);
	fProblem->SetFontAndColor(be_plain_font, B_FONT_ALL, &red);

	fSyncNow = new BButton("sync now", B_TRANSLATE("Sync now"),
		new BMessage(kMsgSyncNow));
	fTurnOff = new BButton("turn off", B_TRANSLATE("Turn off" B_UTF8_ELLIPSIS),
		new BMessage(kMsgTurnOff));

	BStringView* itemsLabel = new BStringView("items label",
		B_TRANSLATE("Sync these applications:"));
	itemsLabel->SetFont(be_bold_font);

	ItemsView* items = new ItemsView;
	fItemsLayout = items->GroupLayout();
	BScrollView* itemsScroll = new BScrollView("items scroll", items, 0,
		false, true, B_FANCY_BORDER);

	BView* view = new BView("on", 0);
	view->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutBuilder::Group<>(view, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.AddGrid(B_USE_SMALL_SPACING, B_USE_SMALL_SPACING)
			.SetColumnWeight(0, 0.0f)
			.SetColumnWeight(1, 1.0f)
			.Add(make_label(B_TRANSLATE("Kept in:")), 0, 0)
			.Add(fWhere, 1, 0)
			.Add(make_label(B_TRANSLATE("This computer:")), 0, 1)
			.Add(fDeviceName, 1, 1)
			.Add(make_label(B_TRANSLATE("Computers:")), 0, 2)
			.Add(fDevices, 1, 2)
		.End()
		.Add(fProblem)
		.Add(new BSeparatorView(B_HORIZONTAL))
		.Add(itemsLabel)
		.Add(itemsScroll, 1)
		.AddGroup(B_HORIZONTAL)
			.Add(fTurnOff)
			.AddGlue()
			.Add(fSyncNow)
		.End();
	return view;
}


void
SettingsSyncView::AttachedToWindow()
{
	BView::AttachedToWindow();
	fPassphrase->SetTarget(this);
	fRepeat->SetTarget(this);
	fTurnOn->SetTarget(this);
	fDeviceName->SetTarget(this);
	fSyncNow->SetTarget(this);
	fTurnOff->SetTarget(this);
	fAccountMenu->SetTargetForItems(this);
}


void
SettingsSyncView::SetState(const BMessage& state)
{
	fState = state;
	if (state.FindMessage("settings_sync", &fSync) != B_OK)
		fSync.MakeEmpty();
	fHeader->SetSync(fSync);
	bool enabled = fSync.GetBool("enabled", false);
	fCards->SetVisibleItem((int32)(enabled ? 1 : 0));
	if (enabled)
		_UpdateOn();
	else
		_UpdateOff();
}


void
SettingsSyncView::SelectAccount(const char* id)
{
	for (int32 i = 0; i < fAccountMenu->CountItems(); i++) {
		BMenuItem* item = fAccountMenu->ItemAt(i);
		if (strcmp(item->Message()->GetString("id", ""), id) == 0) {
			item->SetMarked(true);
			_Probe();
			return;
		}
	}
}


BString
SettingsSyncView::_SelectedAccount() const
{
	BMenuItem* item = fAccountMenu->FindMarked();
	if (item == NULL || item->Message() == NULL)
		return "";
	return item->Message()->GetString("id", "");
}


void
SettingsSyncView::_UpdateOff()
{
	BMessage accounts;
	SettingsSyncAccounts(fState, accounts);

	// the menu, keeping what is chosen
	BString selected = _SelectedAccount();
	bool same = true;
	int32 count = 0;
	BMessage account;
	for (int32 i = 0; accounts.FindMessage("account", i, &account) == B_OK;
			i++, count++) {
		BMenuItem* item = fAccountMenu->ItemAt(i);
		if (item == NULL || strcmp(item->Message()->GetString("id", ""),
				account.GetString("id", "")) != 0
			|| strcmp(item->Label(), account.GetString("name", "")) != 0) {
			same = false;
		}
	}
	if (!same || count != fAccountMenu->CountItems()) {
		while (BMenuItem* item = fAccountMenu->RemoveItem((int32)0))
			delete item;
		for (int32 i = 0; accounts.FindMessage("account", i, &account)
				== B_OK; i++) {
			BMessage* message = new BMessage(kMsgAccountChosen);
			message->AddString("id", account.GetString("id", ""));
			BMenuItem* item = new BMenuItem(account.GetString("name", ""),
				message);
			item->SetTarget(this);
			fAccountMenu->AddItem(item);
			if (selected == account.GetString("id", ""))
				item->SetMarked(true);
		}
		if (fAccountMenu->FindMarked() == NULL
			&& fAccountMenu->CountItems() > 0) {
			// the account it was turned off for, or the first one
			BString last(fSync.GetString("account", ""));
			BMenuItem* item = fAccountMenu->ItemAt(0);
			for (int32 i = 0; i < fAccountMenu->CountItems(); i++) {
				if (last == fAccountMenu->ItemAt(i)->Message()->GetString(
						"id", "")) {
					item = fAccountMenu->ItemAt(i);
				}
			}
			item->SetMarked(true);
		}
		if (_SelectedAccount() != fProbed && _SelectedAccount() != fProbing)
			_Probe();
	}

	bool haveAccount = !_SelectedAccount().IsEmpty();
	fAccountField->SetEnabled(haveAccount && !fTurningOn);

	bool known = haveAccount && fProbed == _SelectedAccount();
	BString found;
	if (!haveAccount) {
		found = B_TRANSLATE("Add a cloud account first: its storage keeps "
			"the settings.");
	} else if (!fProbing.IsEmpty()) {
		found = B_TRANSLATE("Looking for settings in this account"
			B_UTF8_ELLIPSIS);
	} else if (!known) {
		found = B_TRANSLATE("Cannot tell whether this account has settings "
			"yet.");
	} else if (fProbedExists) {
		found = B_TRANSLATE("This account has settings from another "
			"computer. Enter the passphrase you chose there.");
	} else {
		found = B_TRANSLATE("Choose a passphrase. Every computer that syncs "
			"these settings needs it, and it cannot be recovered: keep it "
			"somewhere safe.");
	}
	if (found != fFoundText->Text())
		fFoundText->SetText(found);

	bool existing = known && fProbedExists;
	if (fRepeat->IsHidden(fRepeat) != existing) {
		if (existing)
			fRepeat->Hide();
		else
			fRepeat->Show();
	}
	if (fPreferLabel->IsHidden(fPreferLabel) == existing) {
		if (existing) {
			fPreferLabel->Show();
			fPreferCloud->Show();
			fPreferLocal->Show();
		} else {
			fPreferLabel->Hide();
			fPreferCloud->Hide();
			fPreferLocal->Hide();
		}
	}

	bool ready = haveAccount && known && !fTurningOn
		&& fPassphrase->Text()[0] != '\0'
		&& (existing || fRepeat->Text()[0] != '\0');
	fTurnOn->SetEnabled(ready);
	fTurnOn->SetLabel(fTurningOn ? B_TRANSLATE("Turning on" B_UTF8_ELLIPSIS)
		: B_TRANSLATE("Turn on"));
	fPassphrase->SetEnabled(haveAccount && !fTurningOn);
	fRepeat->SetEnabled(haveAccount && !fTurningOn);
}


void
SettingsSyncView::_UpdateOn()
{
	fWhere->SetText(SettingsSyncAccountName(fState,
		fSync.GetString("account", "")));
	if (!fDeviceName->TextView()->IsFocus()
		|| Window() == NULL || !Window()->IsActive()) {
		const char* name = fSync.GetString("device_name", "");
		if (strcmp(fDeviceName->Text(), name) != 0)
			fDeviceName->SetText(name);
	}
	fDevices->SetText(SettingsSyncDevicesText(fSync));

	BString problem;
	if (fSync.GetInt32("state", 0) == kCloudSettingsError)
		problem = fSync.GetString("error", "");
	if (problem != fProblem->Text())
		fProblem->SetText(problem);
	if (fProblem->IsHidden(fProblem) != problem.IsEmpty()) {
		if (problem.IsEmpty())
			fProblem->Hide();
		else
			fProblem->Show();
	}
	int32 state = fSync.GetInt32("state", 0);
	fSyncNow->SetEnabled(state == kCloudSettingsIdle
		|| state == kCloudSettingsError);

	// the rows: one per item, in the server's order
	BMessage item;
	int32 index = 0;
	for (; fSync.FindMessage("item", index, &item) == B_OK; index++) {
		SettingsItemRow* row = fRows.ItemAt(index);
		if (row != NULL && row->ID() != item.GetString("id", "")) {
			// the items changed: build them again from here
			while (fRows.CountItems() > index) {
				SettingsItemRow* stale = fRows.RemoveItemAt(index);
				stale->RemoveSelf();
				delete stale;
			}
			row = NULL;
		}
		if (row == NULL) {
			row = new SettingsItemRow(item, this);
			fItemsLayout->AddView(row);
			fRows.AddItem(row);
		} else
			row->SetItem(item);
	}
	while (fRows.CountItems() > index) {
		SettingsItemRow* stale = fRows.RemoveItemAt(index);
		stale->RemoveSelf();
		delete stale;
	}
}


void
SettingsSyncView::_Probe()
{
	BString account = _SelectedAccount();
	fProbed = "";
	fProbing = account;
	if (!account.IsEmpty()) {
		BMessage request(kCloudSettingsSyncProbe);
		request.AddString("account", account);
		_Send(request);
	}
	_UpdateOff();
}


void
SettingsSyncView::_TurnOn()
{
	BString account = _SelectedAccount();
	BString passphrase(fPassphrase->Text());
	bool existing = fProbed == account && fProbedExists;
	if (account.IsEmpty() || passphrase.IsEmpty())
		return;
	if (!existing) {
		if (passphrase != fRepeat->Text()) {
			_Alert(B_TRANSLATE("The two passphrases are not the same."));
			return;
		}
		if (passphrase.CountChars() < kShortPassphrase) {
			BAlert* alert = new BAlert(B_TRANSLATE("Settings Sync"),
				B_TRANSLATE("This passphrase is short. Anyone who gets the "
					"files in your cloud storage could guess it and read "
					"your accounts' sign-ins. Use it anyway?"),
				B_TRANSLATE("Change it"), B_TRANSLATE("Use it"), NULL,
				B_WIDTH_AS_USUAL, B_WARNING_ALERT);
			alert->SetShortcut(0, B_ESCAPE);
			if (alert->Go() != 1)
				return;
		}
	}

	BMessage request(kCloudSetSettingsSync);
	request.AddBool("enabled", true);
	request.AddString("account", account);
	request.AddString("passphrase", passphrase);
	request.AddInt32("prefer", fPreferLocal->Value() == B_CONTROL_ON
		? kCloudPreferLocal : kCloudPreferCloud);
	fTurningOn = true;
	_Send(request);
	_UpdateOff();
}


void
SettingsSyncView::_Send(BMessage& request)
{
	status_t status = CloudServer().SendMessage(&request, this);
	if (status != B_OK) {
		BMessage reply(request.what);
		reply.AddInt32("error", status);
		reply.AddString("message",
			B_TRANSLATE("Cloud Storage's server does not answer."));
		// as if it had answered, to end what waits for it
		BMessenger(this).SendMessage(&reply);
	}
}


void
SettingsSyncView::_Alert(const char* text)
{
	BAlert* alert = new BAlert(B_TRANSLATE("Settings Sync"), text,
		B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go(NULL);
}


void
SettingsSyncView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgAccountChosen:
			_Probe();
			break;

		case kMsgPassphrase:
			_UpdateOff();
			break;

		case kMsgTurnOn:
			_TurnOn();
			break;

		case kMsgTurnOff:
		{
			BAlert* alert = new BAlert(B_TRANSLATE("Turn off Settings Sync"),
				B_TRANSLATE("Stop syncing settings on this computer?\n\n"
					"The settings stay as they are here and in the cloud, and "
					"other computers go on syncing them."),
				B_TRANSLATE("Cancel"), B_TRANSLATE("Turn off"), NULL,
				B_WIDTH_AS_USUAL, B_WARNING_ALERT);
			alert->SetShortcut(0, B_ESCAPE);
			alert->Go(new BInvoker(new BMessage(kMsgTurnOffConfirmed), this));
			break;
		}

		case kMsgTurnOffConfirmed:
		{
			if (message->GetInt32("which", 0) != 1)
				break;
			BMessage request(kCloudSetSettingsSync);
			request.AddBool("enabled", false);
			_Send(request);
			break;
		}

		case kMsgSyncNow:
		{
			BMessage request(kCloudSettingsSyncNow);
			_Send(request);
			break;
		}

		case kMsgItemToggled:
		{
			BCheckBox* source = NULL;
			if (message->FindPointer("source", (void**)&source) != B_OK
				|| source == NULL) {
				break;
			}
			BMessage request(kCloudSetSettingsSync);
			request.AddString("item", message->GetString("item", ""));
			request.AddBool("item_enabled", source->Value() == B_CONTROL_ON);
			_Send(request);
			break;
		}

		case kMsgApplyNow:
		{
			BMessage request(kCloudSettingsSyncApply);
			request.AddString("item", message->GetString("item", ""));
			_Send(request);
			break;
		}

		case kMsgDeviceName:
		{
			BString name(fDeviceName->Text());
			name.Trim();
			if (name.IsEmpty()
				|| name == fSync.GetString("device_name", "")) {
				break;
			}
			BMessage request(kCloudSetSettingsSync);
			request.AddString("device_name", name);
			_Send(request);
			break;
		}

		// the server's replies
		case kCloudSettingsSyncProbe:
		{
			if (fProbing.IsEmpty()
				|| fProbing != message->GetString("account", fProbing)) {
				break;
			}
			if (message->GetInt32("error", B_ERROR) == B_OK) {
				fProbed = fProbing;
				fProbedExists = message->GetBool("exists", false);
			}
			fProbing = "";
			// another account was chosen meanwhile
			if (fProbed != _SelectedAccount() && !fProbed.IsEmpty()) {
				_Probe();
				break;
			}
			_UpdateOff();
			break;
		}

		case kCloudSetSettingsSync:
		{
			status_t error = message->GetInt32("error", B_ERROR);
			if (fTurningOn) {
				fTurningOn = false;
				if (error == B_OK) {
					fPassphrase->SetText("");
					fRepeat->SetText("");
				}
				_UpdateOff();
			}
			if (error != B_OK) {
				BString text(message->GetString("message", ""));
				if (text.IsEmpty())
					text = strerror(error);
				_Alert(text);
			}
			break;
		}

		case kCloudSettingsSyncNow:
		case kCloudSettingsSyncApply:
		{
			status_t error = message->GetInt32("error", B_ERROR);
			if (error != B_OK) {
				BString text(message->GetString("message", ""));
				if (text.IsEmpty())
					text = strerror(error);
				_Alert(text);
			}
			break;
		}

		default:
			BView::MessageReceived(message);
	}
}
