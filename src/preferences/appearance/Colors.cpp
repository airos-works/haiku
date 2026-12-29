/*
 * Copyright 2001-2015, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		DarkWyrm <bpmagic@columbus.rr.com>
 *		Stephan Aßmus <superstippi@gmx.de>
 *		Rene Gollent <rene@gollent.com>
 *		Joseph Groover <looncraz@looncraz.net>
 */


#include <stdio.h>
#include <Catalog.h>
#include <DefaultColors.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <InterfaceDefs.h>
#include <Locale.h>
#include <Message.h>
#include <ServerReadOnlyMemory.h>
#include <UITheme.h>
#include <String.h>
#include "Colors.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Colors tab"


static ColorDescription sColorDescriptionTable[] = {
	{ B_PANEL_BACKGROUND_COLOR, B_TRANSLATE_MARK("Panel background") },
	{ B_PANEL_TEXT_COLOR, B_TRANSLATE_MARK("Panel text") },
	{ B_DOCUMENT_BACKGROUND_COLOR, B_TRANSLATE_MARK("Document background") },
	{ B_DOCUMENT_TEXT_COLOR, B_TRANSLATE_MARK("Document text") },
	{ B_CONTROL_BACKGROUND_COLOR, B_TRANSLATE_MARK("Control background") },
	{ B_CONTROL_TEXT_COLOR, B_TRANSLATE_MARK("Control text") },
	{ B_CONTROL_BORDER_COLOR, B_TRANSLATE_MARK("Control border") },
	{ B_CONTROL_HIGHLIGHT_COLOR, B_TRANSLATE_MARK("Control highlight") },
	{ B_CONTROL_MARK_COLOR, B_TRANSLATE_MARK("Control mark") },
	{ B_NAVIGATION_BASE_COLOR, B_TRANSLATE_MARK("Navigation base") },
	{ B_NAVIGATION_PULSE_COLOR, B_TRANSLATE_MARK("Navigation pulse") },
	{ B_SHINE_COLOR, B_TRANSLATE_MARK("Shine") },
	{ B_SHADOW_COLOR, B_TRANSLATE_MARK("Shadow") },
	{ B_LINK_TEXT_COLOR, B_TRANSLATE_MARK("Link text") },
	{ B_LINK_HOVER_COLOR, B_TRANSLATE_MARK("Link hover") },
	{ B_LINK_VISITED_COLOR, B_TRANSLATE_MARK("Link visited") },
	{ B_LINK_ACTIVE_COLOR, B_TRANSLATE_MARK("Link active") },
	{ B_MENU_BACKGROUND_COLOR, B_TRANSLATE_MARK("Menu background") },
	{ B_MENU_SELECTED_BACKGROUND_COLOR,
		B_TRANSLATE_MARK("Selected menu item background") },
	{ B_MENU_ITEM_TEXT_COLOR, B_TRANSLATE_MARK("Menu item text") },
	{ B_MENU_SELECTED_ITEM_TEXT_COLOR,
		B_TRANSLATE_MARK("Selected menu item text") },
	{ B_MENU_SELECTED_BORDER_COLOR,
		B_TRANSLATE_MARK("Selected menu item border") },
	{ B_LIST_BACKGROUND_COLOR, B_TRANSLATE_MARK("List background") },
	{ B_LIST_SELECTED_BACKGROUND_COLOR,
		B_TRANSLATE_MARK("Selected list item background") },
	{ B_LIST_ITEM_TEXT_COLOR, B_TRANSLATE_MARK("List item text") },
	{ B_LIST_SELECTED_ITEM_TEXT_COLOR,
		B_TRANSLATE_MARK("Selected list item text") },
	{ B_SCROLL_BAR_THUMB_COLOR,
		B_TRANSLATE_MARK("Scroll bar thumb") },
	{ B_TOOL_TIP_BACKGROUND_COLOR, B_TRANSLATE_MARK("Tooltip background") },
	{ B_TOOL_TIP_TEXT_COLOR, B_TRANSLATE_MARK("Tooltip text") },
	{ B_STATUS_BAR_COLOR, B_TRANSLATE_MARK("Progress bar") },
	{ B_SUCCESS_COLOR, B_TRANSLATE_MARK("Success") },
	{ B_FAILURE_COLOR, B_TRANSLATE_MARK("Failure") },
	{ B_WINDOW_TAB_COLOR, B_TRANSLATE_MARK("Window tab") },
	{ B_WINDOW_TEXT_COLOR, B_TRANSLATE_MARK("Window tab text") },
	{ B_WINDOW_INACTIVE_TAB_COLOR, B_TRANSLATE_MARK("Inactive window tab") },
	{ B_WINDOW_INACTIVE_TEXT_COLOR,
		B_TRANSLATE_MARK("Inactive window tab text") },
	{ B_WINDOW_BORDER_COLOR, B_TRANSLATE_MARK("Window border") },
	{ B_WINDOW_INACTIVE_BORDER_COLOR,
		B_TRANSLATE_MARK("Inactive window border") }
};

const int32 sColorDescriptionCount = sizeof(sColorDescriptionTable)
	/ sizeof(ColorDescription);


const ColorDescription*
get_color_description(int32 index)
{
	if (index < 0 || index >= sColorDescriptionCount)
		return NULL;
	return &sColorDescriptionTable[index];
}


int32
color_description_count(void)
{
	return sColorDescriptionCount;
}


void
get_default_colors(BMessage* message)
{
	if (message == NULL)
		return;

	// the defaults of the current appearance, light or dark
	const bool dark = ui_dark_mode();
	message->AddUInt8(BPrivate::kThemeField, BPrivate::kDefaultTheme);
	for (int32 index = 0; index < kColorWhichCount; ++index) {
		color_which which = index_to_color_which(index);
		if (which == B_DESKTOP_COLOR || color_which_to_index(which) != index)
			continue;
		message->AddColor(ui_color_name(which),
			BPrivate::GetSystemColor(which, dark));
	}
}


void
get_current_colors(BMessage* message)
{
	if (message == NULL)
		return;

	message->AddUInt8(BPrivate::kThemeField, BPrivate::ui_theme());
	for (int32 index = 0; index < kColorWhichCount; ++index) {
		color_which which = index_to_color_which(index);
		if (which == B_DESKTOP_COLOR || color_which_to_index(which) != index)
			continue;
		message->AddColor(ui_color_name(which), ui_color(which));
	}
}



// Each theme has a light and a dark palette. Keep text and the surface it
// belongs to together. Shine and shadow retain their system endpoints.
struct ThemePalette {
	uint32 panel, ink, paper, text;
	uint32 control, outline, accent, mark;
	uint32 selection, selectedText, thumb;
	uint32 tab, title, frame;
	uint32 inactiveTab, inactiveTitle, inactiveFrame;
	uint32 tip, tipText;
	uint32 link, hover, visited, active;
	uint32 success, failure;
};


static const ThemePalette kPalettes[][2] = {
	// Bubblegum
	{
		{
			0xffe1dc, 0x51203d, 0xfffaf2, 0x421932,
			0xffb9cf, 0x973865, 0x00857c, 0x00605c,
			0x8cebd6, 0x163d43, 0xf484aa,
			0xff83a8, 0x45112f, 0xeb7898,
			0xeacbd3, 0x694356, 0xe0bcc9,
			0xfff2a8, 0x51203d,
			0x00685f, 0xb01656, 0x813594, 0x972234,
			0x007450, 0xac1641
		},
		{
			0x402338, 0xffe5dc, 0x291827, 0xfff2e8,
			0x673452, 0xf189ad, 0x59e3ca, 0x80f8df,
			0x14625e, 0xedfffa, 0xbe6083,
			0xff89b4, 0x44122d, 0x9f486c,
			0x533449, 0xe6bccc, 0x583549,
			0x683b43, 0xffefb3,
			0x73f5dc, 0xffa7c2, 0xe2afff, 0xffc779,
			0x74efac, 0xff8f99
		}
	},
	// Arcade
	{
		{
			0xdcdcff, 0x25204c, 0xf6f6ff, 0x1b163d,
			0xc4c1ff, 0x392183, 0x6543e5, 0x4611a7,
			0x92f8ee, 0x251451, 0x9986ff,
			0x48229d, 0xffffff, 0x795ae9,
			0xbfb5eb, 0x372967, 0xa7a1cf,
			0x242051, 0x85ffeb,
			0x4524be, 0xb10072, 0x831590, 0x006654,
			0x006548, 0xb00845
		},
		{
			0x211d42, 0xebeaff, 0x11102a, 0xf7f6ff,
			0x39336b, 0x9b80ff, 0x46f8e4, 0x77ffea,
			0x5445ab, 0xffffff, 0x906cef,
			0x5122a4, 0xffffff, 0x5935b0,
			0x353057, 0xc7bff3, 0x39325a,
			0x301f63, 0x78ffec,
			0x6af1ff, 0xff8be4, 0xc6a8ff, 0xffc656,
			0x4fffa8, 0xff7b9a
		}
	},
	// Folio
	{
		{
			0xede7da, 0x362e28, 0xfffdf7, 0x27241e,
			0xfaf6ec, 0x897b6a, 0xa43828, 0x8e3023,
			0xecc9ae, 0x442514, 0xb7a994,
			0x813628, 0xfffaf0, 0xbfb39e,
			0xd8d0c0, 0x544940, 0xccc2b1,
			0x41352b, 0xfff7df,
			0x8a3022, 0xac3912, 0x714567, 0x593021,
			0x366736, 0xab2325
		},
		{
			0x312d28, 0xf6ebd8, 0x211e1a, 0xfff5e4,
			0x484038, 0xa1907e, 0xf39a72, 0xffac83,
			0x75412f, 0xfff6e5, 0x8c7866,
			0x873e2c, 0xfff9ed, 0x5f5146,
			0x4c433b, 0xdbcab5, 0x484039,
			0x564735, 0xffedca,
			0xfaa87e, 0xffc498, 0xe0a7be, 0xffe09b,
			0xa3d793, 0xff8b82
		}
	},
	// Harbour
	{
		{
			0xe1ebf1, 0x172d40, 0xfcfeff, 0x132435,
			0xf1f7fa, 0x66849b, 0x006d83, 0x005a74,
			0xaddbeb, 0x092c3c, 0x85a9bc,
			0x153d59, 0xffffff, 0x799bb1,
			0xbacdd7, 0x354b5b, 0xadbfca,
			0x173449, 0xebf9ff,
			0x005b81, 0x007066, 0x544694, 0x174164,
			0x146844, 0xa82b38
		},
		{
			0x1d2a37, 0xe0ebf4, 0x111c27, 0xf2f7fb,
			0x2e4356, 0x7096ad, 0x51c8df, 0x85e5f6,
			0x165873, 0xf2fcff, 0x59869d,
			0x154563, 0xf4fdff, 0x30536a,
			0x283947, 0xb5c9d6, 0x2e414f,
			0x29475c, 0xf5fbff,
			0x74dafa, 0x72e7d3, 0xbab7ff, 0xb6eaff,
			0x7fdab5, 0xff969b
		}
	}
};


void
get_theme_colors(uint8 theme, BMessage& colors)
{
	colors.MakeEmpty();
	get_default_colors(&colors);
	if (theme == BPrivate::kDefaultTheme || theme >= BPrivate::kThemeCount)
		return;

	static_assert(B_COUNT_OF(kPalettes) == BPrivate::kThemeCount - 1);
	const ThemePalette& p = kPalettes[theme - 1][ui_dark_mode()];
	auto set = [&colors](color_which which, uint32 rgb) {
		colors.SetColor(ui_color_name(which),
			make_color(rgb >> 16, rgb >> 8, rgb));
	};

	colors.SetUInt8(BPrivate::kThemeField, theme);
	set(B_PANEL_BACKGROUND_COLOR, p.panel);
	set(B_PANEL_TEXT_COLOR, p.ink);
	set(B_DOCUMENT_BACKGROUND_COLOR, p.paper);
	set(B_DOCUMENT_TEXT_COLOR, p.text);
	set(B_CONTROL_BACKGROUND_COLOR, p.control);
	set(B_CONTROL_TEXT_COLOR, p.ink);
	set(B_CONTROL_BORDER_COLOR, p.outline);
	set(B_CONTROL_HIGHLIGHT_COLOR, p.accent);
	set(B_CONTROL_MARK_COLOR, p.mark);
	set(B_NAVIGATION_BASE_COLOR, p.mark);
	set(B_NAVIGATION_PULSE_COLOR, p.accent);
	set(B_LINK_TEXT_COLOR, p.link);
	set(B_LINK_HOVER_COLOR, p.hover);
	set(B_LINK_VISITED_COLOR, p.visited);
	set(B_LINK_ACTIVE_COLOR, p.active);
	set(B_MENU_BACKGROUND_COLOR, p.panel);
	set(B_MENU_ITEM_TEXT_COLOR, p.ink);
	set(B_MENU_SELECTED_BACKGROUND_COLOR, p.selection);
	set(B_MENU_SELECTED_ITEM_TEXT_COLOR, p.selectedText);
	set(B_MENU_SELECTED_BORDER_COLOR, p.outline);
	set(B_LIST_BACKGROUND_COLOR, p.paper);
	set(B_LIST_ITEM_TEXT_COLOR, p.text);
	set(B_LIST_SELECTED_BACKGROUND_COLOR, p.selection);
	set(B_LIST_SELECTED_ITEM_TEXT_COLOR, p.selectedText);
	set(B_SCROLL_BAR_THUMB_COLOR, p.thumb);
	set(B_TOOL_TIP_BACKGROUND_COLOR, p.tip);
	set(B_TOOL_TIP_TEXT_COLOR, p.tipText);
	set(B_STATUS_BAR_COLOR, p.accent);
	set(B_SUCCESS_COLOR, p.success);
	set(B_FAILURE_COLOR, p.failure);
	set(B_WINDOW_TAB_COLOR, p.tab);
	set(B_WINDOW_TEXT_COLOR, p.title);
	set(B_WINDOW_BORDER_COLOR, p.frame);
	set(B_WINDOW_INACTIVE_TAB_COLOR, p.inactiveTab);
	set(B_WINDOW_INACTIVE_TEXT_COLOR, p.inactiveTitle);
	set(B_WINDOW_INACTIVE_BORDER_COLOR, p.inactiveFrame);
}
