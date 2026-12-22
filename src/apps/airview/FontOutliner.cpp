/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "FontOutliner.h"

#include <string.h>

#include <Autolock.h>
#include <Shape.h>


// Shapes are taken from the font at this size, and scaled.
static const float kShapeSize = 128;


static int32
character_length(const char* bytes)
{
	int32 length = 1;
	while (length < 4 && (bytes[length] & 0xc0) == 0x80)
		length++;
	return length;
}


class FontOutliner::Recorder : public BShapeIterator {
public:
	Recorder(Glyph& glyph)
		:
		fGlyph(glyph)
	{
	}

	virtual status_t IterateMoveTo(BPoint* point)
	{
		_Add('M', point, 1);
		return B_OK;
	}

	virtual status_t IterateLineTo(int32 count, BPoint* points)
	{
		for (int32 i = 0; i < count; i++)
			_Add('L', points + i, 1);
		return B_OK;
	}

	virtual status_t IterateBezierTo(int32 count, BPoint* points)
	{
		for (int32 i = 0; i < count; i++)
			_Add('C', points + i * 3, 3);
		return B_OK;
	}

	virtual status_t IterateClose()
	{
		_Add('Z', NULL, 0);
		return B_OK;
	}

private:
	void _Add(char type, const BPoint* points, int count)
	{
		Command command;
		memset(&command, 0, sizeof(command));
		command.type = type;
		for (int i = 0; i < count; i++) {
			command.points[i * 2] = points[i].x / kShapeSize;
			command.points[i * 2 + 1] = points[i].y / kShapeSize;
		}
		fGlyph.commands.push_back(command);
	}

	Glyph&	fGlyph;
};


FontOutliner::FontOutliner()
	:
	fLock("font outliner"),
	fFont(be_bold_font)
{
	fFont.SetSize(kShapeSize);
	fFont.SetSpacing(B_CHAR_SPACING);
}


const FontOutliner::Glyph&
FontOutliner::_GlyphFor(const char* bytes, int32 length)
{
	uint32 key = 0;
	memcpy(&key, bytes, length);
	std::map<uint32, Glyph>::iterator found = fGlyphs.find(key);
	if (found != fGlyphs.end())
		return found->second;

	Glyph& glyph = fGlyphs[key];
	char text[8] = {};
	memcpy(text, bytes, length);
	BShape shape;
	BShape* shapes[1] = { &shape };
	fFont.GetGlyphShapes(text, 1, shapes);
	Recorder(glyph).Iterate(&shape);
	glyph.advance = fFont.StringWidth(text, length) / kShapeSize;
	return glyph;
}


void
FontOutliner::AddText(PathFiller& path, const char* text, PointF baseline,
	double size)
{
	BAutolock _(fLock);
	double x = baseline.x;
	while (*text != '\0') {
		int32 length = character_length(text);
		const Glyph& glyph = _GlyphFor(text, length);
		for (const Command& command : glyph.commands) {
			double points[6];
			for (int i = 0; i < 6; i += 2) {
				points[i] = x + command.points[i] * size;
				points[i + 1] = baseline.y + command.points[i + 1] * size;
			}
			switch (command.type) {
				case 'M':
					path.MoveTo(points[0], points[1]);
					break;
				case 'L':
					path.LineTo(points[0], points[1]);
					break;
				case 'C':
					path.CurveTo(points[0], points[1], points[2], points[3],
						points[4], points[5]);
					break;
				case 'Z':
					path.Close();
					break;
			}
		}
		x += glyph.advance * size;
		text += length;
	}
	path.Close();
}


double
FontOutliner::TextWidth(const char* text, double size)
{
	// The same sum as above, so that the frame fits the letters
	BAutolock _(fLock);
	double width = 0;
	while (*text != '\0') {
		int32 length = character_length(text);
		width += _GlyphFor(text, length).advance;
		text += length;
	}
	return width * size;
}


void
FontOutliner::GetHeight(double size, double& ascent, double& descent,
	double& leading)
{
	BAutolock _(fLock);
	font_height height;
	fFont.GetHeight(&height);
	ascent = height.ascent / kShapeSize * size;
	descent = height.descent / kShapeSize * size;
	leading = height.leading / kShapeSize * size;
}
