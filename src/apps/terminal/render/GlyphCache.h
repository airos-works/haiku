/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef GLYPH_CACHE_H
#define GLYPH_CACHE_H


#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include <Font.h>
#include <Locker.h>

#include "ColorEmoji.h"
#include "Ligatures.h"
#include "RenderFrame.h"


class BBitmap;
class BView;


// glyph styles
enum {
	GLYPH_BOLD		= 0x1,
	GLYPH_ITALIC	= 0x2
};

//! Set in a slot Lookup() returns when the glyph is in color (an emoji).
static const uint32 kColorGlyphSlot = 0x80000000;


//! When ligatures are drawn, as kitty's disable_ligatures has it.
enum {
	LIGATURES_ALWAYS	= 0,
	LIGATURES_NOT_AT_CURSOR,	// not in the word the cursor is on
	LIGATURES_NEVER
};


//! How the text of a text sizing block is laid out (see TermMulticell).
struct MulticellShape {
	int32		columns;
	int32		rows;		// the scale
	int32		numerator;
	int32		denominator;
	int32		verticalAlignment;
	int32		horizontalAlignment;
};


/*!	Glyphs drawn once by app_server (so they look like all other text) at
	the frame buffer's density, kept in an atlas of cell sized slots that
	the renderers draw from. Box drawing and block characters are drawn
	here instead, to meet exactly from cell to cell, and so are emoji when a
	color emoji font is installed: into color pages beside the coverage
	ones.

	One cache serves all views of the process that draw with the same font
	at the same scale: the tabs and panes of a window. The views of a window
	share its thread; views in more than one window (replicants) hold
	Locker() while they look up glyphs, draw them and render a frame, which
	is all the methods but Get(), Put(), AddConsumer(), RemoveConsumer() and
	ReleaseStaging() need.
*/
class GlyphCache {
public:
			/*!	The cache for a font, at its size in view coordinates, and
				with \a scale frame buffer pixels a view coordinate. Put()
				gives it back. Returns NULL when out of memory.
			*/
	static	GlyphCache*			Get(const BFont& font, float scale,
									bool allowBold, bool emulateBold,
									int32 ligatureMode);
			void				Put();

			BLocker&			Locker()	{ return fLock; }

			/*!	A renderer that keeps a copy of the atlas (the OpenGL one,
				in textures) learns the areas that changed since it last
				took them from the atlas of its consumer. A new consumer
				finds all of it changed.
			*/
			int32				AddConsumer();
			void				RemoveConsumer(int32 consumer);

			const RenderMetrics& Metrics() const	{ return fMetrics; }
			//! The cell size in view coordinates.
			float				CellWidth() const;
			float				CellHeight() const;

			/*!	The slot of a glyph, given as UTF-8, that is \a cells wide.
				New glyphs get a slot at once and are drawn by
				DrawPending(). Returns 0 when there is no room, and has
				kColorGlyphSlot set for a glyph in the color pages.
			*/
			uint32				Lookup(uint64 key, const char* utf8,
									uint32 firstCodePoint, int32 cells,
									uint32 style);
			/*!	The slot of one cell of a text sizing block: the piece of
				the block's text, drawn in its size, that falls into the
				cell at \a x, \a y of the block.
			*/
			uint32				LookupMulticell(uint64 key, const char* utf8,
									const MulticellShape& shape, int32 x,
									int32 y, uint32 style);
			/*!	The slots of the cells of a run of characters, one a cell, in
				one style, where the font makes ligatures of them; 0 for the
				other cells. Returns false when there is none.
			*/
			bool				LookupRun(const uint32* codePoints,
									int32 count, uint32 style, uint32* slots);
			int32				LigatureMode() const
									{ return fLigatureMode; }

			bool				HasPending() const
									{ return !fPending.empty()
										|| !fPendingRuns.empty(); }
			//! Draws the glyphs looked up since the last call.
			void				DrawPending();

			/*!	Gives back the bitmap app_server draws new glyphs into (up
				to 2 MiB, and a window thread in app_server) when it has not
				been used for \a idle microseconds. Returns how long until
				it may be given back, or B_INFINITE_TIMEOUT when there is
				none.
			*/
			bigtime_t			ReleaseStaging(bigtime_t idle);
			bool				HasStaging() const
									{ return fStaging != NULL; }

			//! Changes when every slot was given up (the atlas was full):
			//! renderers must look up all glyphs again. No two caches have
			//! the same epoch.
			uint32				Epoch() const		{ return fEpoch; }

			GlyphAtlasInfo		Atlas(int32 consumer);

private:
								GlyphCache();
								~GlyphCache();

			void				_SetFont(const BFont& font, float scale,
									bool allowBold, bool emulateBold);
			bool				_Matches(const BFont& font, float scale,
									bool allowBold, bool emulateBold,
									int32 ligatureMode) const;

			struct Pending {
				uint32			slot;
				std::string		text;
				uint32			codePoint;
				int32			cells;
				uint32			style;
				uint32			emoji;	// the color font's glyph, or 0
				bool			multicell;
				MulticellShape	shape;	// of the multicell
				int32			x;		// the cell in it
				int32			y;
			};

			void				_Reset();
			uint32				_AllocateSlot(int32 cells);
			bool				_AddPage();
			uint32*				_ColorPage(int32 page);
			void				_MarkDirty(int32 page, int32 top,
									int32 bottom);
			bool				_EnsureStaging(int32 width, int32 height);
			void				_EmboldenSlot(uint32 slot, int32 cells);
			void				_DrawCluster(const Pending& pending,
									const BFont& font, BPoint origin);
			void				_DrawMulticells(std::vector<Pending>& pending);
			void				_DrawRuns();

private:
			BLocker				fLock;
			int32				fReferences;

			BFont				fFont;			// as asked for
			BFont				fFonts[4];		// by style
			float				fScale;
			bool				fAllowBold;
			bool				fEmulateBold;
			RenderMetrics		fMetrics;
			float				fFontAscent;

			std::unordered_map<uint64, uint32> fSlots;
			std::vector<Pending> fPending;
			uint32				fNextSlot;
			uint32				fEpoch;

			std::vector<uint8*>	fPages;
			std::vector<uint32*> fColorPages;	// NULL until a page has one
			ColorEmoji			fEmoji;

			struct PendingRun {
				std::vector<uint32> codePoints;
				uint32			style;
				LigatureSegment	segment;
				std::vector<uint32> slots;
			};
			Ligatures			fLigatures;
			int32				fLigatureMode;
			std::unordered_map<std::string, std::vector<uint32> > fRuns;
									// slots by style and text, empty for
									// runs without ligatures
			std::vector<PendingRun> fPendingRuns;
			typedef std::vector<GlyphAtlasInfo::Dirty> DirtyList;
			std::map<int32, DirtyList> fConsumers;
			int32				fNextConsumer;
			GlyphAtlasInfo		fAtlas;

			BBitmap*			fStaging;
			BView*				fStagingView;
			bigtime_t			fStagingUsed;
};


#endif	// GLYPH_CACHE_H
