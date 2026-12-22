/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef FONT_OUTLINER_H
#define FONT_OUTLINER_H


#include <map>
#include <vector>

#include <Font.h>
#include <Locker.h>

#include "Annotation.h"


// Gives the shapes of the bold system font to annotations. May be used from
// every thread.
class FontOutliner : public TextOutliner {
public:
								FontOutliner();

	virtual	void				AddText(PathFiller& path, const char* text,
									PointF baseline, double size);
	virtual	double				TextWidth(const char* text, double size);
	virtual	void				GetHeight(double size, double& ascent,
									double& descent, double& leading);

private:
	struct Command {
		char	type;
			// M, L, C, Z
		float	points[6];
	};
	struct Glyph {
		std::vector<Command> commands;
		double	advance;
	};
	class Recorder;

			const Glyph&		_GlyphFor(const char* bytes, int32 length);

			BLocker				fLock;
			BFont				fFont;
			std::map<uint32, Glyph> fGlyphs;
};


#endif	// FONT_OUTLINER_H
