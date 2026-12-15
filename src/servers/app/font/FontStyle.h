/*
 * Copyright 2001-2008, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		DarkWyrm <bpmagic@columbus.rr.com>
 *		Axel Dörfler, axeld@pinc-software.de
 */
#ifndef FONT_STYLE_H_
#define FONT_STYLE_H_


#include <Font.h>
#include <Locker.h>
#include <Node.h>
#include <ObjectList.h>
#include <Path.h>
#include <Rect.h>
#include <Referenceable.h>
#include <String.h>

#include <util/DoublyLinkedList.h>

#include <ft2build.h>
#include FT_FREETYPE_H


struct node_ref;
class FontFamily;
class FontManager;
class ServerFont;


// What the initial scan needs from a single-face system font. The face itself
// is still opened from the file the first time a client needs it.
struct FontStyleInfo {
	font_family		family;
	font_style		style;
	font_height		height;
	int32			tunedCount;
	uint16			glyphCount;
	uint16			charMapCount;
	uint8			fixedWidth;
	uint8			scalable;
	uint8			hasKerning;
	uint8			fullAndHalfFixed;
};


/*!
	\class FontStyle FontStyle.h
	\brief Object used to represent a font style

	FontStyle objects help abstract a lot of the font engine details while
	still offering plenty of information the style in question.
*/
class FontStyle : public BReferenceable {
	public:
						FontStyle(node_ref& nodeRef, const char* path,
							FT_Face face, FontManager* fontManager,
							bool openOnDemand = false);
						FontStyle(node_ref& nodeRef, const char* path,
							const FontStyleInfo& info, FontManager* fontManager);
		virtual			~FontStyle();

		void			GetInfo(FontStyleInfo& info) const;
		const node_ref& NodeRef() const { return fNodeRef; }

		bool			Lock();
		void			Unlock();

/*!
	\fn bool FontStyle::IsFixedWidth(void)
	\brief Determines whether the font's character width is fixed
	\return true if fixed, false if not
*/
		bool			IsFixedWidth() const
							{ return fIsFixedWidth; }


/*	\fn bool FontStyle::IsFullAndHalfFixed()
	\brief Determines whether the font has 2 different, fixed, widths.
	\return false (for now)
*/
		bool			IsFullAndHalfFixed() const
							{ return fFullAndHalfFixed; };

/*!
	\fn bool FontStyle::IsScalable(void)
	\brief Determines whether the font can be scaled to any size
	\return true if scalable, false if not
*/
		bool			IsScalable() const
							{ return fIsScalable; }
/*!
	\fn bool FontStyle::HasKerning(void)
	\brief Determines whether the font has kerning information
	\return true if kerning info is available, false if not
*/
		bool			HasKerning() const
							{ return fHasKerning; }
/*!
	\fn bool FontStyle::HasTuned(void)
	\brief Determines whether the font contains strikes
	\return true if it has strikes included, false if not
*/
		bool			HasTuned() const
							{ return fTunedCount > 0; }
/*!
	\fn bool FontStyle::TunedCount(void)
	\brief Returns the number of strikes the style contains
	\return The number of strikes the style contains
*/
		int32			TunedCount() const
							{ return fTunedCount; }
/*!
	\fn bool FontStyle::GlyphCount(void)
	\brief Returns the number of glyphs in the style
	\return The number of glyphs the style contains
*/
		uint16			GlyphCount() const
							{ return fGlyphCount; }
/*!
	\fn bool FontStyle::CharMapCount(void)
	\brief Returns the number of character maps the style contains
	\return The number of character maps the style contains
*/
		uint16			CharMapCount() const
							{ return fCharMapCount; }

		const char*		Name() const
							{ return fName.String(); }
		FontFamily*		Family() const
							{ return fFamily; }
		uint16			ID() const
							{ return fID; }
		uint32			Flags() const;

		uint16			Face() const
							{ return fFace; }
		uint16			PreservedFace(uint16) const;

		const char*		Path() const;
		void			UpdatePath(const node_ref& parentNodeRef);

		void			GetHeight(float size, font_height &height) const;
		font_direction	Direction() const
							{ return B_FONT_LEFT_TO_RIGHT; }
		font_file_format FileFormat() const
							{ return B_TRUETYPE_WINDOWS; }

		FT_Face			FreeTypeFace();
							// The style must be locked while the face is
							// used: an unused face may be closed when the
							// last lock is released.
		long			FaceIndex() const
							{ return fFaceIndex; }

		FontManager*	Manager() const
							{ return fFontManager; }

		uint32			FontDataSize() const
							{ return fFontDataSize; }

		void 			SetFontData(FT_Byte* location, uint32 size);
		FT_Byte*  		FontData() const
							{ return fFontData; }

	private:
		friend class FontFamily;
		friend class FontManager;
		uint16			_TranslateStyleToFace(const char *name) const;
		void			_SetFontFamily(FontFamily* family, uint16 id);
		FT_Face			_OpenFace();
		static void		_CloseUnusedFaces();

	private:
		FT_Face			fFreeTypeFace;
		FT_Long			fFaceIndex;
		bool			fOpenOnDemand;
		DoublyLinkedListLink<FontStyle> fOpenFaceLink;

		bool			fIsFixedWidth;
		bool			fIsScalable;
		bool			fHasKerning;
		int32			fTunedCount;
		uint16			fGlyphCount;
		uint16			fCharMapCount;

		BString			fName;
		BPath			fPath;
		node_ref		fNodeRef;

		BReference<FontFamily>
						fFamily;
		uint16			fID;

		BRect			fBounds;

		font_height		fHeight;
		uint16			fFace;
		bool			fFullAndHalfFixed;

		FT_Byte*		fFontData;
		uint32			fFontDataSize;
		FontManager*	fFontManager;

		typedef DoublyLinkedList<FontStyle,
			DoublyLinkedListMemberGetLink<FontStyle,
				&FontStyle::fOpenFaceLink> > OpenFaceList;
		static OpenFaceList	sOpenFaces;
		static int32	sOpenFaceCount;
		static FT_Library sFaceLibrary;
};

#endif	// FONT_STYLE_H_
