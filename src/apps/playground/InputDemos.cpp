/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


#include "Playground.h"

#include <Alert.h>
#include <StringView.h>


// #pragma mark - Text fields


class TextPage : public DemoPage {
public:
	TextPage()
		:
		DemoPage("Text")
	{
		AddNote("Each field asks the shell's keyboard for what it needs: "
			"tap one and look at the keys and the word on the return key. "
			"The clear button shows while a field has text and the focus.");
		AddSection("TextInput");
		TextInput* name = new TextInput("name", "Name", Log("Name entered"),
			Log("Name changed"));
		name->SetGlyph(B_GLYPH_PERSON);
		KeyboardTraits words;
		words.capitalize = B_CAPITALIZE_WORDS;
		words.returnKey = B_RETURN_NEXT;
		name->SetKeyboardTraits(words);
		AddView(name);

		TextInput* password = new TextInput("password", "Password",
			Log("Password entered"));
		password->SetGlyph(B_GLYPH_LOCK);
		password->SetSecure(true);
		AddView(password);

		AddView(_Field("email", "Email (@ beside the space bar)",
			B_KEYBOARD_EMAIL, B_RETURN_NEXT, B_GLYPH_MAIL));
		AddView(_Field("url", "Web address (Go)", B_KEYBOARD_URL,
			B_RETURN_GO, B_GLYPH_GLOBE));
		AddView(_Field("pin", "PIN (number pad)", B_KEYBOARD_NUMBER_PAD,
			B_RETURN_DONE, B_GLYPH_LOCK));
		AddView(_Field("amount", "Amount (decimal pad)",
			B_KEYBOARD_DECIMAL_PAD, B_RETURN_DONE, B_GLYPH_NONE));
		AddView(_Field("phone", "Phone (phone pad)", B_KEYBOARD_PHONE_PAD,
			B_RETURN_DONE, B_GLYPH_NONE));
		AddView(_Field("numbers", "Numbers first", B_KEYBOARD_NUMBERS,
			B_RETURN_SEND, B_GLYPH_NONE));

		TextInput* line = new TextInput("line", "Line border, no clear button",
			Log("Line entered"));
		line->SetBorder(B_TEXT_BORDER_LINE);
		line->SetShowsClearButton(false);
		AddView(line);
		TextInput* disabled = new TextInput("disabled", "Disabled", NULL);
		disabled->SetText("Can't touch this");
		disabled->SetEnabled(false);
		AddView(disabled);

		AddSection("Keyboard accessories");
		AddNote("The keyboard shows Previous, Next and Done in its strip "
			"while one of these has the focus.");
		fFirst = new TextInput("first", "First of two", NULL);
		fSecond = new TextInput("second", "Second of two", NULL);
		for (TextInput* field : { fFirst, fSecond }) {
			AddKeyboardAccessory(field->TextView(), "Previous",
				new BMessage('txPv'));
			AddKeyboardAccessory(field->TextView(), "Next",
				new BMessage('txNx'));
			AddKeyboardAccessory(field->TextView(), "Done",
				new BMessage('txDn'));
		}
		AddView(fFirst);
		AddView(fSecond);
		BGroupView* buttons = new BGroupView(B_HORIZONTAL);
		buttons->GroupLayout()->AddView(new MetalButton("show",
			"Show keyboard", new BMessage('txSh')));
		buttons->GroupLayout()->AddView(new MetalButton("hide",
			"Hide keyboard", new BMessage('txHd')));
		buttons->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		AddView(buttons);

		AddSection("TextArea");
		AddNote("Grows with its text from 3 to 8 lines, then scrolls. A long "
			"press on a word shows the edit menu with this page's own "
			"\"Shout\" after Select all.");
		TextArea* area = new TextArea("area", "Write a note…",
			Log("Note changed"));
		area->SetLines(3, 8);
		AddEditMenuItem(area->TextView(), "Shout", new BMessage('txSo'));
		AddView(area);
		fArea = area;
	}

	virtual bool Handle(BMessage* message)
	{
		switch (message->what) {
			case 'txPv':
				fFirst->MakeFocus(true);
				Status("Accessory: Previous");
				return true;
			case 'txNx':
				fSecond->MakeFocus(true);
				Status("Accessory: Next");
				return true;
			case 'txDn':
				HideKeyboard();
				Status("Accessory: Done");
				return true;
			case 'txSh':
				fFirst->MakeFocus(true);
				ShowKeyboard();
				return true;
			case 'txHd':
				HideKeyboard();
				return true;
			case 'txSo':
			{
				BTextView* text = fArea->TextView();
				int32 from, to;
				text->GetSelection(&from, &to);
				if (to > from) {
					BString word(text->Text() + from, to - from);
					word.ToUpper();
					text->Delete(from, to);
					text->Insert(from, word.String(), word.Length());
				}
				Status("Edit menu: Shout");
				return true;
			}
		}
		return false;
	}

private:
	TextInput* _Field(const char* name, const char* placeholder,
		KeyboardType type, ReturnKeyType returnKey, Glyph glyph)
	{
		BString log;
		log << placeholder << " entered";
		TextInput* field = new TextInput(name, placeholder, Log(log.String()));
		KeyboardTraits traits;
		traits.type = type;
		traits.returnKey = returnKey;
		traits.capitalize = B_CAPITALIZE_NONE;
		traits.autocorrect = false;
		field->SetKeyboardTraits(traits);
		if (glyph != B_GLYPH_NONE)
			field->SetGlyph(glyph);
		return field;
	}

	TextInput* fFirst;
	TextInput* fSecond;
	TextArea* fArea;
};


// #pragma mark - Search


class SearchPage : public NavigationPage {
public:
	SearchPage()
		:
		NavigationPage("Search", "Search")
	{
		fBar = new SearchBar("search", "Search fruit",
			new BMessage('srMd'), new BMessage('srGo'),
			new BMessage('srCn'));
		const char* scopes[] = { "All", "Red", "Yellow", NULL };
		fBar->SetScopes(scopes);
		GroupLayout()->AddView(fBar);
		fTable = new TableView("results");
		fTable->SetEmptyText("No fruit");
		GroupLayout()->AddView(Scroll("results scroll", fTable), 1);
		_Fill();
	}

	virtual void AttachedToWindow()
	{
		NavigationPage::AttachedToWindow();
		fBar->SetTarget(BMessenger(this));
		fTable->SetTarget(this);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case 'srMd':
				_Fill();
				return;
			case 'srGo':
			{
				BString text;
				text.SetToFormat("Search for \"%s\" in scope %d",
					fBar->Text(), (int)fBar->Scope());
				_Status(text.String());
				return;
			}
			case 'srCn':
				_Status("Search cancelled");
				return;
			case kLog:
				Window()->PostMessage(message);
				return;
		}
		NavigationPage::MessageReceived(message);
	}

private:
	void _Status(const char* text)
	{
		BMessage status(kStatus);
		status.AddString("text", text);
		Window()->PostMessage(&status);
	}

	void _Fill()
	{
		static const struct { const char* name; int colour; } kFruit[] = {
			{ "Apple", 1 }, { "Banana", 2 }, { "Cherry", 1 }, { "Lemon", 2 },
			{ "Mango", 2 }, { "Raspberry", 1 }, { "Strawberry", 1 },
			{ "Pineapple", 2 }, { "Kiwi", 0 }, { "Lime", 0 }, { "Plum", 0 },
			{ "Watermelon", 1 }
		};
		fTable->RemoveRows();
		BString query(fBar->Text());
		int32 scope = fBar->Scope();
		for (const auto& fruit : kFruit) {
			if (!query.IsEmpty()
				&& BString(fruit.name).IFindFirst(query) < 0)
				continue;
			if (scope > 0 && fruit.colour != scope)
				continue;
			fTable->AddItem(new TableRow(fruit.name, NULL, Log(fruit.name)));
		}
	}

	SearchBar* fBar;
	TableView* fTable;
};


// #pragma mark - Gestures


class GesturePad : public BView {
public:
	GesturePad()
		:
		BView("gesture pad", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE)
	{
		SetExplicitMinSize(BSize(B_SIZE_UNSET, TargetSize() * 5));
		SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, TargetSize() * 5));
		AddFilter(new GestureFilter(B_GESTURE_ALL));
		fText = "Tap, double tap, hold, swipe or drag here";
	}

	virtual void Draw(BRect update)
	{
		BRect bounds = Bounds();
		SetHighColor(MixColors(ui_color(B_PANEL_BACKGROUND_COLOR),
			make_color(70, 110, 190), 0.25f));
		FillRoundRect(bounds, 12, 12);
		if (fMark.x >= 0) {
			SetHighColor(40, 92, 190);
			FillEllipse(fMark, 14, 14);
		}
		SetHighColor(ui_color(B_PANEL_TEXT_COLOR));
		DrawCentered(this, fText.String(), bounds,
			ui_color(B_PANEL_TEXT_COLOR), make_color(0, 0, 0, 0));
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what != B_MOBILE_GESTURE) {
			BView::MessageReceived(message);
			return;
		}
		static const char* kNames[] = { "", "Tap", "Double tap", "",
			"Long press", "", "", "", "Swipe", "", "", "", "", "", "", "",
			"Pan" };
		static const char* kStates[] = { "", "began", "changed", "ended",
			"" };
		static const char* kDirections[] = { "", "left", "right", "up",
			"down" };
		int32 gesture = message->GetInt32("gesture", 0);
		int32 state = message->GetInt32("state", 0);
		fMark = message->GetPoint("where", BPoint(-1, -1));
		BString text = gesture < 17 ? kNames[gesture]
			: gesture == B_GESTURE_PINCH ? "Pinch" : "Rotate";
		if (state > 0 && state < 4)
			text << " " << kStates[state];
		if (gesture == B_GESTURE_SWIPE) {
			int32 direction = message->GetInt32("direction", 0);
			text << " " << kDirections[direction > 4 ? 0 : direction];
		}
		BPoint translation;
		if (message->FindPoint("translation", &translation) == B_OK) {
			BString moved;
			moved.SetToFormat(" (%.0f, %.0f)", translation.x, translation.y);
			text << moved;
		}
		float scale;
		if (message->FindFloat("scale", &scale) == B_OK) {
			BString scaled;
			scaled.SetToFormat(" ×%.2f", scale);
			text << scaled;
		}
		fText = text;
		Invalidate();
		if (state != B_GESTURE_CHANGED) {
			BMessage log(kStatus);
			log.AddString("text", text.String());
			Window()->PostMessage(&log);
		}
	}

private:
	BString fText;
	BPoint fMark = BPoint(-1, -1);
};


class GesturePage : public DemoPage {
public:
	GesturePage()
		:
		DemoPage("Gestures")
	{
		AddNote("A GestureFilter turns presses, the touch filter's scrolling "
			"and (where the screen reports them) two fingers into gestures. "
			"A long press under the shell arrives as the secondary click and "
			"counts too.");
		AddView(new GesturePad);
	}
};


// #pragma mark - Alerts and menus


class AlertPage : public DemoPage {
public:
	AlertPage()
		:
		DemoPage("Alerts")
	{
		AddSection("Alert");
		_Button("One button", 'alOn');
		_Button("Two buttons (Cancel, Delete)", 'alTw');
		_Button("Three buttons", 'alTh');
		_Button("Text field", 'alTx');
		_Button("Password", 'alPw');
		_Button("Login", 'alLg');
		AddSection("BAlert (Interface Kit)");
		AddNote("Under the shell a BAlert's buttons are fingertip sized.");
		_Button("BAlert", 'alBe');

		AddSection("Action sheets and menus");
		_Button("Action sheet", 'alAs');
		_Button("Checked action sheet", 'alCk');
		MenuButton* actions = new MenuButton("actions", "Actions");
		actions->AddItem("Reply", Log("Menu Reply"));
		actions->AddItem("Forward", Log("Menu Forward"));
		actions->AddItem("Delete", Log("Menu Delete"), B_ACTION_DESTRUCTIVE);
		AddRow("MenuButton", actions);
		MenuButton* sort = new MenuButton("sort", "", Log("Sort changed"));
		sort->AddItem("By name");
		sort->AddItem("By date");
		sort->AddItem("By size");
		sort->SetShowsSelection(true);
		AddRow("Pop-up", sort);
		fPopoverButton = new MetalButton("popover", "Popover",
			new BMessage('alPo'));
		AddRow("Popover", fPopoverButton);
		fShareButton = new MetalButton("share", "Share", new BMessage('alSh'),
			B_ROUNDED_BUTTON, B_GLYPH_ACTION);
		AddRow("ShareSheet", fShareButton);
	}

	virtual bool Handle(BMessage* message)
	{
		BWindow* window = Window();
		switch (message->what) {
			case 'alOn':
				ShowAlert(window, "Saved", "Your note was saved.");
				return true;
			case 'alTw':
			{
				Alert* alert = new Alert(window, "Delete the photo?",
					"It goes from all your devices.");
				alert->AddButton("Cancel", NULL, B_ACTION_CANCEL);
				alert->AddButton("Delete", NULL, B_ACTION_DESTRUCTIVE, true);
				alert->SetTarget(BMessenger(this));
				alert->Go();
				return true;
			}
			case 'alTh':
			{
				Alert* alert = new Alert(window, "Save changes?",
					"The document has changes that were not saved.");
				alert->AddButton("Save", NULL, B_ACTION_DEFAULT, true);
				alert->AddButton("Don't save", NULL, B_ACTION_DESTRUCTIVE);
				alert->AddButton("Cancel", NULL, B_ACTION_CANCEL);
				alert->SetTarget(BMessenger(this));
				alert->Go();
				return true;
			}
			case 'alTx':
			case 'alPw':
			case 'alLg':
			{
				AlertStyle style = message->what == 'alTx' ? B_ALERT_TEXT_INPUT
					: message->what == 'alPw' ? B_ALERT_SECURE_INPUT
					: B_ALERT_LOGIN;
				Alert* alert = new Alert(window, message->what == 'alTx'
					? "New folder" : "Sign in", message->what == 'alTx'
					? "Name the folder." : "to the playground server",
					style);
				alert->AddButton("Cancel", NULL, B_ACTION_CANCEL);
				alert->AddButton("OK", NULL, B_ACTION_DEFAULT, true);
				alert->SetTarget(BMessenger(this));
				alert->Go();
				return true;
			}
			case 'alBe':
			{
				BAlert* alert = new BAlert("BAlert", "A desktop alert from "
					"the Interface Kit.", "Cancel", "OK");
				alert->Go(new BInvoker(new BMessage('alBr'), this));
				return true;
			}
			case 'alBr':
				Status("BAlert: button %" B_PRId32,
					message->GetInt32("which", -1));
				return true;
			case B_MOBILE_ALERT_DONE:
			{
				BString text;
				text.SetToFormat("Alert: button %d",
					(int)message->GetInt32("which", -1));
				const char* field;
				for (int32 i = 0; message->FindString("text", i, &field)
						== B_OK; i++)
					text << ", text " << i << " \"" << field << "\"";
				Status("%s", text.String());
				return true;
			}
			case 'alAs':
			case 'alCk':
			{
				ActionSheet* sheet = new ActionSheet(window,
					message->what == 'alAs' ? "Photo" : "Sort by");
				auto log = [](const char* name) {
					BMessage message(kLog);
					message.AddString("name", name);
					return message;
				};
				if (message->what == 'alAs') {
					sheet->AddActivity("Mail", B_GLYPH_MAIL, log("Mail"));
					sheet->AddActivity("Print", B_GLYPH_PRINT, log("Print"));
					sheet->AddAction("Use as wallpaper", log("Wallpaper"));
					sheet->AddAction("Delete", log("Delete photo"),
						B_ACTION_DESTRUCTIVE);
				} else {
					const char* orders[] = { "Name", "Date", "Size" };
					for (int i = 0; i < 3; i++)
						sheet->AddCheckedAction(orders[i], log(orders[i]),
							i == fOrder);
				}
				sheet->SetTarget(BMessenger(this));
				sheet->Open();
				return true;
			}
			case 'alPo':
			{
				FormView* form = new FormView("popover form");
				form->AddSection("Text");
				form->AddSwitch("Bold", Log("Popover Bold"), true);
				form->AddSlider("Size", Log("Popover Size"), 8, 72, 14);
				form->SetTarget(BMessenger(this));
				Popover* popover = new Popover(window, form);
				popover->SetContentSize(BSize(TargetSize() * 7,
					TargetSize() * 4));
				popover->OpenFrom(fPopoverButton);
				return true;
			}
			case 'alSh':
			{
				ShareSheet* sheet = new ShareSheet(window, "Share");
				sheet->SetText("Hello from the Mobile Playground");
				sheet->SetURL("https://airos.works");
				entry_ref ref;
				if (get_ref_for_path("/boot/system/apps/MobilePlayground",
						&ref) == B_OK
					|| get_ref_for_path(
						"/boot/home/config/non-packaged/apps/MobilePlayground",
						&ref) == B_OK)
					sheet->AddFile(ref);
				sheet->SetResultTarget(BMessenger(this));
				sheet->OpenFrom(fShareButton);
				return true;
			}
			case B_MOBILE_SHARED:
				Status("Shared: %s", message->GetString("label", "?"));
				return true;
			case kLog:
			{
				const char* name = message->GetString("name", "");
				if (strcmp(name, "Name") == 0)
					fOrder = 0;
				else if (strcmp(name, "Date") == 0)
					fOrder = 1;
				else if (strcmp(name, "Size") == 0)
					fOrder = 2;
				return false;
			}
		}
		return false;
	}

private:
	void _Button(const char* label, uint32 what)
	{
		BGroupView* row = new BGroupView(B_HORIZONTAL);
		row->GroupLayout()->AddView(new MetalButton(label, label,
			new BMessage(what)));
		row->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
		AddView(row);
	}

	MetalButton* fPopoverButton;
	MetalButton* fShareButton;
	int fOrder = 0;
};


static NavigationPage* MakeText() { return new TextPage; }
static NavigationPage* MakeSearch() { return new SearchPage; }
static NavigationPage* MakeGestures() { return new GesturePage; }
static NavigationPage* MakeAlerts() { return new AlertPage; }


void
AddInputDemos(std::vector<Demo>& demos)
{
	demos.push_back({ "Text fields", "TextInput, TextArea, keyboard traits "
		"(#305, #306, #307)", B_GLYPH_KEYBOARD, MakeText });
	demos.push_back({ "Search", "SearchBar with scopes and Cancel (#310)",
		B_GLYPH_SEARCH, MakeSearch });
	demos.push_back({ "Gestures", "GestureFilter (#322)", B_GLYPH_PERSON,
		MakeGestures });
	demos.push_back({ "Alerts and menus", "Alert, ActionSheet, MenuButton, "
		"Popover, ShareSheet (#316, #317, #326)", B_GLYPH_WARNING,
		MakeAlerts });
}
