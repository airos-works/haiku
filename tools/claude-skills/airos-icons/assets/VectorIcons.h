/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Symbols, badges and icons that stay sharp at every display scale. Copy this
 * file into the program; it needs only headers/private/interface (IconUtils.h)
 * and libbe.
 *
 * air/OS remembers which vector icon a bitmap was made from and draws it again
 * at the density of the screen, as long as nobody touches the pixels. So a
 * symbol is recolored in its data, before it becomes a bitmap, never after.
 * The same bitmap then serves buttons, tool bars, menus and DrawBitmap().
 */
#ifndef VECTOR_ICONS_H
#define VECTOR_ICONS_H


#include <Bitmap.h>
#include <IconUtils.h>
#include <InterfaceDefs.h>
#include <MenuItem.h>
#include <View.h>

#include <math.h>
#include <string.h>

#include <vector>


namespace VectorIcons {


// An icon as airicon.py writes it into a header, or a loaded #'VICN' resource.
struct Data {
	const uint8*	bytes;
	size_t			size;

	Data() : bytes(NULL), size(0) {}
	Data(const void* bytes, size_t size)
		: bytes((const uint8*)bytes), size(size) {}
	template<size_t N> Data(const unsigned char (&array)[N])
		: bytes(array), size(N) {}
};


// The size of an icon next to text: 16, 24 or 32 with the default font, more
// with a larger one. Always a multiple of 4, which is a whole number of pixels
// at 125, 150 and 175 %.
inline int32
Size(int32 sizeAt12Points)
{
	float scale = fmaxf(1, be_plain_font->Size() / 12);
	return (int32)roundf(sizeAt12Points * scale / 4) * 4;
}


// The data of a symbol in another color; its parts keep their opacity.
// Returns an empty vector for icons with gradients: those have fixed colors.
inline std::vector<uint8>
Recolored(const Data& icon, rgb_color color)
{
	std::vector<uint8> out;
	if (icon.size < 6 || memcmp(icon.bytes, "ncif", 4) != 0)
		return out;
	uint8 styles = icon.bytes[4];
	size_t at = 5;
	out.assign(icon.bytes, icon.bytes + 5);
	for (uint8 i = 0; i < styles; i++) {
		// solid color, gradient, and solid color without alpha, gray with
		// and without alpha
		static const size_t kLength[] = { 0, 4, 0, 3, 2, 1 };
		uint8 type = at < icon.size ? icon.bytes[at] : 0;
		size_t length = type < 6 ? kLength[type] : 0;
		if (length == 0 || at + 1 + length >= icon.size)
			return std::vector<uint8>();
		uint8 alpha = type == 1 || type == 4 ? icon.bytes[at + length] : 255;
		at += 1 + length;
		out.push_back(1);
		out.push_back(color.red);
		out.push_back(color.green);
		out.push_back(color.blue);
		out.push_back((uint8)(alpha * color.alpha / 255));
	}
	out.insert(out.end(), icon.bytes + at, icon.bytes + icon.size);
	return out;
}


// A badge, an application icon or another icon with colors of its own. The
// caller owns the bitmap. NULL if the data is no icon.
inline BBitmap*
CreateBitmap(const Data& icon, int32 size)
{
	BBitmap* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), 0,
		B_RGBA32);
	if (bitmap->InitCheck() != B_OK || BIconUtils::GetVectorIcon(icon.bytes,
			icon.size, bitmap) != B_OK) {
		delete bitmap;
		return NULL;
	}
	return bitmap;
}


// A symbol in one color. Make it anew in AttachedToWindow() and when the
// window or view gets B_COLORS_UPDATED or B_FONTS_UPDATED.
//	button->SetIcon(bitmap, B_CREATE_DISABLED_ICON_BITMAPS);
//	toolBar->AddAction(kMsgSave, this, bitmap, B_TRANSLATE("Save"));
// Both copy it: delete it afterwards.
inline BBitmap*
CreateSymbol(const Data& icon, int32 size, rgb_color color)
{
	std::vector<uint8> data = Recolored(icon, color);
	return data.empty() ? CreateBitmap(icon, size)
		: CreateBitmap(Data(data.data(), data.size()), size);
}


// Draws a bitmap from above in a view of your own. Always at whole
// coordinates and at its own size: anything else blurs it.
inline void
Draw(BView* view, const BBitmap* bitmap, BPoint leftTop)
{
	if (bitmap == NULL)
		return;
	view->PushState();
	view->SetDrawingMode(B_OP_ALPHA);
	view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
	view->DrawBitmap(bitmap, BPoint(roundf(leftTop.x), roundf(leftTop.y)));
	view->PopState();
}


// A menu item with a symbol before its label. Give every item of a group one,
// or an empty Data() where nothing fits, so that the labels line up. The data
// must outlive the item (arrays from airicon.py do).
class MenuItem : public BMenuItem {
public:
	MenuItem(const char* label, BMessage* message, const Data& icon,
		char shortcut = 0, uint32 modifiers = 0)
		:
		BMenuItem(label, message, shortcut, modifiers),
		fIcon(icon),
		fBitmap(NULL),
		fColor(make_color(0, 0, 0)),
		fSize(0)
	{
	}

	virtual ~MenuItem()
	{
		delete fBitmap;
	}

protected:
	virtual void GetContentSize(float* _width, float* _height)
	{
		BMenuItem::GetContentSize(_width, _height);
		if (_width != NULL)
			*_width += Size(16) + _Gap();
		if (_height != NULL)
			*_height = fmaxf(*_height, Size(16));
	}

	virtual void DrawContent()
	{
		BMenu* menu = Menu();
		BPoint at = ContentLocation();
		float height;
		BMenuItem::GetContentSize(NULL, &height);

		int32 size = Size(16);
		rgb_color color = ui_color(IsSelected()
			? B_MENU_SELECTED_ITEM_TEXT_COLOR : B_MENU_ITEM_TEXT_COLOR);
		if (!IsEnabled())
			color.alpha = 100;
		if (fIcon.bytes != NULL && (fBitmap == NULL || fColor != color
				|| fSize != size)) {
			delete fBitmap;
			fBitmap = CreateSymbol(fIcon, size, color);
			fColor = color;
			fSize = size;
		}

		float row = Frame().Height() + 1;
		VectorIcons::Draw(menu, fBitmap, BPoint(at.x,
			Frame().top + floorf((row - size) / 2)));
		menu->MovePenTo(at.x + size + _Gap(),
			at.y + fmaxf(0, floorf((size - height) / 2)));
		BMenuItem::DrawContent();
	}

private:
	static float _Gap() { return Size(8); }

	Data		fIcon;
	BBitmap*	fBitmap;
	rgb_color	fColor;
	int32		fSize;
};


}	// namespace VectorIcons


#endif	// VECTOR_ICONS_H
