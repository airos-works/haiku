/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef KEYBOARD_H
#define KEYBOARD_H

/*	Keyboard: the on-screen keyboard above the navigation panel. It never
	takes the focus, so what it types goes to the application that has it,
	through the mobile_keyboard input_server add-on.

	The globe key beside the space bar opens a menu of the layouts, with
	Emoji and Settings below them, and the space bar names the layout in
	use. The Terminal layout adds a row above the letters with the keys a
	terminal wants: Escape, Tab, Control, Alt (the Command key, as on a PC
	keyboard), Home, End and the arrows. Control and Alt hold for the next
	key, as Shift does. The window grows by the row, and the shell moves the
	applications up.

	The menu's Emoji puts emoji in place of the letters (see EmojiPanel),
	with a bar of categories under them, a key back to the letters and
	backspace. It stays until that key.

	Swiping across the letters types a word: a trail in the accent colour
	follows the finger, thinning and fading as it ages, and the strip on top
	shows the likeliest words as the finger moves, the best in the middle.
	On lift the best goes in, a space before it when it follows another
	word; tapping one of the others swaps it in, and backspace takes the
	whole word out.

	The Corners layout puts symbols in the corners of the letter keys, typed
	by flicking the key towards one, and has no symbols page; its space bar
	slides the cursor, and its arrow key is flicked in the arrow's
	direction. Swipe typing is off there.

	A Mobile Kit text view can say what keyboard it wants (keyboard
	traits): the shell asks the focused window when a field gets the focus
	and the keyboard answers with a number, decimal or phone pad, the
	symbols first, @ or / beside the space bar, a word on the return key
	(Go, Search, Send, Done, Next, Join) and shift for capitals. Buttons
	the view adds above the keyboard (Previous, Next, Done) sit in the
	suggestion strip while no word is suggested.
*/

#include "EmojiPanel.h"
#include "SwipeDecoder.h"

#include <Messenger.h>
#include <String.h>

#include <View.h>

#include <vector>


class BBitmap;
class BMessageRunner;


class KeyboardView : public BView {
public:
								KeyboardView(BRect frame);
								KeyboardView(BRect frame, const BMessage& settings);
	virtual						~KeyboardView();

	virtual	void				Draw(BRect updateRect);
	virtual	void				FrameResized(float width, float height);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* dragMessage);
	virtual	void				MouseUp(BPoint where);
	virtual	void				MessageReceived(BMessage* message);

			// What the focused view wants (B_MOBILE_KEYBOARD_QUERY's reply),
			// or NULL for the plain keyboard; the accessory buttons tell
			// \a target.
			void				SetTraits(const BMessage* traits,
									BMessenger target);

			// When the keyboard goes, its menu goes with it...
			void				CloseMenu();
			// ...and what it knew of the word it typed last.
			void				Reset();
			void				ReloadKeymap();
			void				EndComposition();

private:
	friend class TestKeyboard;

	enum Special { kCharacter, kShift, kBackspace, kReturn, kSymbols,
		kSpace, kLayout, kControl, kAlt, kNamed, kLetters, kCategory,
		kArrows, kDictate, kMore, kEdit, kOption, kLanguage };

	enum Panel { kTypingPanel, kEditPanel, kOptionsPanel };
	enum Option { kSuggestions, kAutoCorrect, kSwipe, kPeriod, kPreview, kNumberRow,
		kOptionCount };

	struct Key {
		const char*	label;
		Special		special;
		float		width;		// in key widths
		BRect		frame;
		char		byte;		// kNamed: what it types
		int32		code;		// kNamed: its key code; kCategory: its section
		const char* const* corners;	// eight, nw to se, or NULL
		const char*		shortcut;	// digit on a top-row letter
	};

			BString				_Character(const Key& key) const;
			void				_Alternates(const Key& key);
			void				_DrawPreview(BView* view);
			BRect				_AccentFrame(int32 index) const;
			void				_ClearAccents();
			void				_CancelDictation();
			void				_DrawAccents(BView* view);
			void				_Suggest();
			void				_ReplaceWord(const BString& before, BString after);
			void				_Layout();
			void				_LayoutPanel(float top);
			void				_ResizeKeyboard();
			bool				_ToolsVisible() const;
			void				_Edit(const Key& key);
			void				_SaveOptions();
			void				_UpdateLanguage();
			void				_CancelPress();
			bool				_DeleteAt(BPoint where) const;
			void				_SetLayout(int32 layout);
			BRect				_MenuFrame() const;
			BRect				_MenuRowFrame(int32 row) const;
			int32				_MenuRowAt(BPoint where) const;
			void				_Render(BView* view, BRect updateRect);
			void				_DrawMenu(BView* view);
			void				_Send(const char* bytes, int32 key, char raw);
	virtual	void				_Send(const char* bytes, int32 key, char raw,
									uint32 modifiers);
			void				_SendText(const char* text);
			void				_Backspace(int32 count);
			bool				_CanSwipe(int32 key) const;
			void				_Decode();
			void				_CommitSwipe(const BString& word);
			void				_EndWord();
			BRect				_SuggestionFrame(int32 slot) const;
			int32				_SuggestionAt(BPoint where) const;
			void				_DrawSuggestions(BView* view);
			void				_DrawTrail(BView* view);
			BRect				_TrailBounds() const;
			int32				_KeyAt(BPoint where) const;
			bool				_IsOn(const Key& key) const;
			bool				_Corners() const;
			int32				_CornerAt(const Key& key, BPoint where) const;
			void				_SendSymbol(const char* symbol);
			void				_LayoutPad(float top);
			BRect				_AccessoryFrame(int32 index) const;
			int32				_AccessoryAt(BPoint where) const;
			void				_DrawAccessories(BView* view);

			Panel				fPanel = kTypingPanel;
			bool				fSelecting = false;
			bool				fMore = false;
			bool				fASCII = false;
			bool				fProse = true;
			bool				fCanPredict = true;
			BString				fDecimal;
			bool				fQuickSymbol = false;
			bool				fQuickShift = false;
			bool				fSavedShift = false;
			bigtime_t			fLastSpace = 0;
			bool				fAfterWord = false;
			int32				fDictionary = 0;
			bool				fOptions[kOptionCount];
			BMessenger			fDictation;
			int64				fVoiceSession = 0;
			bool				fFinishing = false;
			BString				fVoiceStatus;
			BString				fMapName;
			BString				fLanguage;
			BString				fNormal[128], fShifted[128];
			BString				fBeforeCorrection, fAfterCorrection, fAcceptedSpelling;
			BMessageRunner*		fAccentRunner = NULL;
			bigtime_t			fAccentStart = 0;
			std::vector<BString> fAccents;
			int32				fAccent = -1;
			std::vector<Key>	fKeys;
			bool				fShift;
			bool				fSymbols;
			int32				fLayout;
			// The layout the globe menu chose, while a field that asked
			// for its own (a terminal) is in front.
			int32				fChosenLayout = 0;
			bool				fFieldLayout = false;
			bool				fControl;
			bool				fAlt;
			int32				fPressed;
			bool				fMenu;
			int32				fMenuPressed;	// a row, or -1 outside

			bool				fEmoji;
			EmojiPanel			fEmojiPanel;
			const char*			fPressedEmoji;
			BPoint				fDragStart;
			float				fScrollStart;
			bool				fPanelPressed;	// tracking a finger on the grid
			bool				fDragging;

			struct TrailPoint {
				BPoint		where;
				bigtime_t	when;
			};
			SwipeDecoder		fDecoder;
			BPoint				fDownPoint;
			bool				fSwiping;
			std::vector<TrailPoint> fTrail;		// what's still drawn
			std::vector<SwipePoint> fSwipePath;	// the whole swipe
			BMessageRunner*		fTrailRunner;
			bigtime_t			fLastDecode;
			std::vector<BString> fSuggestions;	// best first
			int32				fSuggestionPressed;	// a slot, or -1
			BMessageRunner*		fDeleteRunner = NULL;
			bool				fRepeated = false;
			bool				fDeleteSwipe = false;
			bool				fDeleteWord = false;
			bigtime_t			fDeleteStart = 0;
			bool				fPredict = true;
			bool				fSecure = false;
			bool				fCapsLock = false;
			bigtime_t			fLastShift = 0;
			BString				fPrefix;
			BString				fSwiped;	// the word just swiped, while it
											// can still be swapped
			bool				fSpaceBefore;	// before the next word

			int32				fCorner;	// flicked to on the pressed key
			float				fSlideY = 0;
			float				fSlideX;	// where the space bar slide is
			bool				fSlid;

			BBitmap*			fBuffer;
			BView*				fBufferView;

			// keyboard traits
			int32				fPad;		// 0, or a B_KEYBOARD_*_PAD
			int32				fSpaceKeys;	// B_KEYBOARD_EMAIL or _URL: @ or /
			int32				fCapitalize;	// the field's Capitalization
			char				fLastTyped;	// the last character before spaces
			BString				fReturnLabel;	// empty: the glyph
			std::vector<BString> fAccessories;
			int32				fAccessoryPressed;
			BMessenger			fTraitsTarget;
};


#endif	// KEYBOARD_H
