/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */

#include "Keyboard.h"
#include "Theme.h"

#include <Application.h>
#include <MobileKit.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


using namespace BMobileKit;


#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAILED: %s (line %d)\n", #condition, __LINE__); \
			exit(1); \
		} \
	} while (false)


// Exercise the actual key layout and pointer handlers without typing into
// another application or reading or saving the user's keyboard preferences.
class TestKeyboard : public KeyboardView {
public:
	TestKeyboard(float width)
		:
		KeyboardView(BRect(0, 0, width - 1, Theme::KeyboardHeight() - 1), BMessage())
	{
	}

	void Run()
	{
		// Empty mappings use the built-in QWERTY rows.
		for (BString& entry : fNormal)
			entry = "";
		for (BString& entry : fShifted)
			entry = "";
		fDictionary = 1;
		_Field();
		BPoint symbols = _Point(kSymbols);
		MouseDown(symbols);
		MouseMoved(_Point(kCharacter, "w"), B_INSIDE_VIEW, NULL);
		MouseUp(_Point(kCharacter, "2"));
		CHECK(fText == "2" && !fSymbols);
		_Tap(kSymbols);
		_Tap(kMore);
		_Tap(kCharacter, "[");
		_Tap(kCharacter, "€");
		_Tap(kSpace);
		CHECK(fText == "2[€ " && !fSymbols);

		_Field(B_KEYBOARD_ASCII);
		CHECK(!_Has(kDictate));
		MouseDown(_Point(kShift));
		MouseMoved(_Point(kCharacter, "a"), B_INSIDE_VIEW, NULL);
		MouseUp(_Point(kCharacter, "a"));
		_Tap(kCharacter, "b");
		CHECK(fText == "Ab");
		_Tap(kShift);
		_Tap(kShift);
		_Letter('a');
		_Letter('b');
		CHECK(fText == "AbAB");
		_Tap(kSymbols);
		BPoint erase = _Point(kBackspace);
		_Tap(kMore);
		CHECK(_Point(kBackspace) == erase);
		for (const Key& key : fKeys) {
			if (key.special == kCharacter)
				CHECK((uint8)key.label[0] < 128);
		}

		_Field(B_KEYBOARD_URL);
		_Tap(kCharacter, "/");
		_Tap(kCharacter, ".com");
		CHECK(fText == "/.com");
		_Field(B_KEYBOARD_EMAIL);
		_Tap(kCharacter, "@");
		CHECK(fText == "@");
		_Field(B_KEYBOARD_PHONE_PAD);
		_Tap(kCharacter, "+");
		_Tap(kCharacter, "1");
		_Tap(kCharacter, ",");
		CHECK(fText == "+1,");
		_Field(B_KEYBOARD_NUMBER_PAD);
		CHECK(!_Has(kCharacter, ",") && !_Has(kCharacter, "."));

		_Field();
		_Letter('t');
		_Letter('e');
		_Letter('h');
		CHECK(fSuggestions.size() >= 2 && fSuggestions[0] == "the"
			&& fSuggestions[1] == "teh");
		_Tap(kSpace);
		CHECK(fText == "the ");
		_Tap(kBackspace);
		CHECK(fText == "teh");
		_Tap(kSpace);
		CHECK(fText == "teh ");
		_Tap(kSpace);
		CHECK(fText == "teh. ");

		erase = _Point(kBackspace);
		BPoint left = erase - BPoint(erase.x / 2, 0);
		MouseDown(erase);
		MouseMoved(left, B_INSIDE_VIEW, NULL);
		MouseUp(erase);
		CHECK(fText == "teh. ");
		MouseDown(erase);
		MouseMoved(left, B_INSIDE_VIEW, NULL);
		MouseUp(left);
		CHECK(fLast == B_BACKSPACE && (fModifiers & B_OPTION_KEY) != 0);

		_Field();
		_Letter('t');
		_Letter('e');
		_Letter('h');
		BPoint keep = _Center(_SuggestionFrame(0));
		MouseDown(keep);
		MouseUp(keep);
		_Letter('a');
		CHECK(fText == "teh a");

		_Field(B_KEYBOARD_DEFAULT, true);
		CHECK(!_Has(kDictate) && !_ToolsVisible());
		_Letter('t');
		_Letter('e');
		_Letter('h');
		CHECK(fSuggestions.empty());
		_Tap(kSpace);
		_Tap(kSpace);
		CHECK(fText == "teh  ");

		_Field();
		MouseDown(_Point(kCharacter, "t"));
		_Field(B_KEYBOARD_NUMBER_PAD);
		MouseUp(_Point(kCharacter, "1"));
		CHECK(fText.IsEmpty());

		_Field();
		MouseDown(_Point(kCharacter, "h"));
		MouseMoved(_Point(kCharacter, "e"), B_INSIDE_VIEW, NULL);
		MouseMoved(_Point(kCharacter, "l"), B_INSIDE_VIEW, NULL);
		MouseUp(_Point(kCharacter, "o"));
		CHECK(fText == "hello");
		_Tap(kBackspace);
		CHECK(fText.IsEmpty());

		_Field();
		BMessage phrase('kVoc');
		phrase.AddInt64("session", fVoiceSession);
		phrase.AddString("text", "hello");
		MessageReceived(&phrase);
		phrase.ReplaceString("text", "world");
		MessageReceived(&phrase);
		phrase.ReplaceString("text", "!");
		MessageReceived(&phrase);
		CHECK(fText == "hello world!");
		_Field();
		MessageReceived(&phrase);
		CHECK(fText.IsEmpty());

		BPoint edit = _Center(_SuggestionFrame(1));
		MouseDown(edit);
		MouseUp(edit);
		_Tap(kEdit, "Select");
		_Tap(kEdit, "←");
		CHECK(fLast == B_LEFT_ARROW && (fModifiers & B_SHIFT_KEY) != 0);
		_Tap(kEdit, "Copy");
		CHECK(fLast == 'c' && (fModifiers & B_COMMAND_KEY) != 0
			&& (fModifiers & B_SHIFT_KEY) == 0);
	}

private:
	void _Field(int32 type = B_KEYBOARD_DEFAULT, bool secure = false)
	{
		BMessage traits;
		traits.AddInt32("type", type);
		traits.AddBool("secure", secure);
		SetTraits(&traits, BMessenger());
		fText = "";
	}

	static BPoint _Center(BRect r)
	{
		return BPoint((r.left + r.right) / 2, (r.top + r.bottom) / 2);
	}

	bool _Has(Special special, const char* label = NULL)
	{
		for (const Key& key : fKeys) {
			if (key.special == special && (label == NULL || !strcmp(key.label, label)))
				return true;
		}
		return false;
	}

	BPoint _Point(Special special, const char* label = NULL)
	{
		for (const Key& key : fKeys) {
			if (key.special == special && (label == NULL || !strcmp(key.label, label)))
				return _Center(key.frame);
		}
		CHECK(false);
		return BPoint();
	}

	void _Tap(Special special, const char* label = NULL)
	{
		BPoint point = _Point(special, label);
		MouseDown(point);
		MouseUp(point);
	}

	void _Letter(char letter)
	{
		char label[] = { letter, 0 };
		_Tap(kCharacter, label);
	}

	void _Send(const char* bytes, int32, char, uint32 modifiers) override
	{
		fLast = bytes[0];
		fModifiers = modifiers;
		if (fLast == B_BACKSPACE) {
			CHECK(!fText.IsEmpty());
			fText.TruncateChars(fText.CountChars() - 1);
		} else
			fText << bytes;
	}

	BString fText;
	char fLast = 0;
	uint32 fModifiers = 0;
};


int
main()
{
	BApplication app("application/x-vnd.airOS-MobileKeyboardTest");
	TestKeyboard(360).Run();
	TestKeyboard(720).Run();
	TestKeyboard(1280).Run();
	puts("mobile_keyboard_test: passed");
	return 0;
}
