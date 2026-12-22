/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Annotation.h"

#include <math.h>
#include <stdio.h>

#include <algorithm>

#include "Filters.h"


TextOutliner* Annotation::sOutliner = NULL;


static double
distance_to_segment(PointF p, PointF a, PointF b)
{
	double dx = b.x - a.x;
	double dy = b.y - a.y;
	double square = dx * dx + dy * dy;
	double t = 0;
	if (square > 0) {
		t = ((p.x - a.x) * dx + (p.y - a.y) * dy) / square;
		t = std::max(0.0, std::min(1.0, t));
	}
	return hypot(a.x + t * dx - p.x, a.y + t * dy - p.y);
}


static PathFiller
path_for(const AnnotationTarget& target)
{
	const Viewport& view = target.view;
	return PathFiller(view.scale, -view.left * view.scale,
		-view.top * view.scale);
}


static uint32_t
with_alpha(uint32_t color, int alpha)
{
	return (color & 0x00ffffff) | ((uint32_t)alpha << 24);
}


static uint32_t
contrasting(uint32_t color)
{
	return pixel_luma(color) > 150 ? 0xff141414 : 0xffffffff;
}


AnnotationStyle::AnnotationStyle()
	:
	color(0xffe62e2e),
	strokeWidth(4),
	fontSize(24),
	filled(false),
	pixelate(false)
{
}


bool
AnnotationStyle::operator==(const AnnotationStyle& other) const
{
	return color == other.color && strokeWidth == other.strokeWidth
		&& fontSize == other.fontSize && filled == other.filled
		&& pixelate == other.pixelate;
}


RectF::RectF(PointF a, PointF b)
	:
	left(std::min(a.x, b.x)),
	top(std::min(a.y, b.y)),
	right(std::max(a.x, b.x)),
	bottom(std::max(a.y, b.y))
{
}


// #pragma mark - Annotation


Annotation::Annotation(annotation_type type, const AnnotationStyle& style)
	:
	fType(type),
	fStyle(style)
{
}


Annotation::~Annotation()
{
}


bool
Annotation::HitTest(PointF where, double tolerance) const
{
	return Bounds().Grown(tolerance).Contains(where);
}


void
Annotation::SetEndPoints(PointF start, PointF end)
{
}


void
Annotation::AddPoint(PointF point)
{
}


bool
Annotation::IsUsable() const
{
	return true;
}


int
Annotation::CountHandles() const
{
	return 0;
}


PointF
Annotation::HandleAt(int index) const
{
	return PointF();
}


void
Annotation::MoveHandleTo(int index, PointF where)
{
}


void
Annotation::SetStyle(const AnnotationStyle& style)
{
	fStyle = style;
}


Annotation*
Annotation::Create(annotation_type type, const AnnotationStyle& style)
{
	switch (type) {
		case kArrow:
		case kLine:
			return new LineAnnotation(type, style);
		case kRectangle:
		case kEllipse:
		case kObscure:
			return new RectAnnotation(type, style);
		case kPen:
		case kHighlighter:
			return new PenAnnotation(type, style);
		case kText:
			return new TextAnnotation(style, PointF(), "");
		case kCounter:
			return new CounterAnnotation(style, PointF(), 1);
	}
	return NULL;
}


void
Annotation::SetOutliner(TextOutliner* outliner)
{
	sOutliner = outliner;
}


// #pragma mark - LineAnnotation


LineAnnotation::LineAnnotation(annotation_type type,
	const AnnotationStyle& style)
	:
	Annotation(type, style)
{
}


Annotation*
LineAnnotation::Clone() const
{
	return new LineAnnotation(*this);
}


double
LineAnnotation::_HeadSize() const
{
	return std::min(std::max(8.0, fStyle.strokeWidth * 4),
		std::max(1.0, hypot(fEnd.x - fStart.x, fEnd.y - fStart.y)));
}


void
LineAnnotation::Draw(const AnnotationTarget& target) const
{
	PathFiller path = path_for(target);
	double length = hypot(fEnd.x - fStart.x, fEnd.y - fStart.y);
	if (fType == kArrow && length > 0) {
		double head = _HeadSize();
		double x = (fEnd.x - fStart.x) / length;
		double y = (fEnd.y - fStart.y) / length;
		PointF base(fEnd.x - x * head, fEnd.y - y * head);
		// the shaft ends inside of the head, so that the tip stays sharp
		PointF neck(fEnd.x - x * head * 0.8, fEnd.y - y * head * 0.8);
		path.AddLine(fStart, neck, fStyle.strokeWidth, false);
		path.AddEllipse(fStart.x, fStart.y, fStyle.strokeWidth / 2,
			fStyle.strokeWidth / 2);
		PointF points[4] = {
			fEnd,
			PointF(base.x - y * head * 0.48, base.y + x * head * 0.48),
			neck,
			PointF(base.x + y * head * 0.48, base.y - x * head * 0.48)
		};
		path.AddPolygon(points, 4);
	} else
		path.AddLine(fStart, fEnd, fStyle.strokeWidth);
	path.Fill(target.raster, target.clip, fStyle.color);
}


RectF
LineAnnotation::Bounds() const
{
	double margin = fStyle.strokeWidth / 2 + 1;
	if (fType == kArrow)
		margin = std::max(margin, _HeadSize() * 0.5 + 1);
	return RectF(fStart, fEnd).Grown(margin);
}


bool
LineAnnotation::HitTest(PointF where, double tolerance) const
{
	return distance_to_segment(where, fStart, fEnd)
		<= fStyle.strokeWidth / 2 + tolerance;
}


void
LineAnnotation::MoveBy(double dx, double dy)
{
	fStart = PointF(fStart.x + dx, fStart.y + dy);
	fEnd = PointF(fEnd.x + dx, fEnd.y + dy);
}


void
LineAnnotation::SetEndPoints(PointF start, PointF end)
{
	fStart = start;
	fEnd = end;
}


bool
LineAnnotation::IsUsable() const
{
	return hypot(fEnd.x - fStart.x, fEnd.y - fStart.y) >= 2;
}


int
LineAnnotation::CountHandles() const
{
	return 2;
}


PointF
LineAnnotation::HandleAt(int index) const
{
	return index == 0 ? fStart : fEnd;
}


void
LineAnnotation::MoveHandleTo(int index, PointF where)
{
	if (index == 0)
		fStart = where;
	else
		fEnd = where;
}


// #pragma mark - RectAnnotation


RectAnnotation::RectAnnotation(annotation_type type,
	const AnnotationStyle& style)
	:
	Annotation(type, style)
{
}


Annotation*
RectAnnotation::Clone() const
{
	return new RectAnnotation(*this);
}


void
RectAnnotation::Draw(const AnnotationTarget& target) const
{
	if (fType == kObscure) {
		// Works on what is there already: other drawings under it disappear
		// as well.
		const Viewport& view = target.view;
		PixelRect area((int)floor(view.FromImageX(fFrame.left) + 0.5),
			(int)floor(view.FromImageY(fFrame.top) + 0.5),
			(int)floor(view.FromImageX(fFrame.right) + 0.5),
			(int)floor(view.FromImageY(fFrame.bottom) + 0.5));
		if (area.Intersect(target.clip).IsEmpty())
			return;
		// Strong enough that text in it can't be made out again
		double smaller = std::min(fFrame.Width(), fFrame.Height());
		double size = std::max(fStyle.strokeWidth * 3,
			std::min(smaller / 6, 40.0));
		pixelate_area(target.raster, area, size * view.scale);
		if (!fStyle.pixelate)
			blur_area(target.raster, area, size * 1.2 * view.scale);
		return;
	}

	double width = std::min(fStyle.strokeWidth,
		std::min(fFrame.Width(), fFrame.Height()) / 2);
	double centerX = (fFrame.left + fFrame.right) / 2;
	double centerY = (fFrame.top + fFrame.bottom) / 2;
	double radius = std::min(fStyle.strokeWidth, 6.0);
	PathFiller path = path_for(target);
	if (fStyle.filled) {
		if (fType == kEllipse) {
			path.AddEllipse(centerX, centerY, fFrame.Width() / 2,
				fFrame.Height() / 2);
		} else {
			path.AddRect(fFrame.left, fFrame.top, fFrame.right,
				fFrame.bottom, radius);
		}
		path.Fill(target.raster, target.clip, with_alpha(fStyle.color, 80));
	}
	if (fType == kEllipse) {
		path.AddEllipseFrame(centerX, centerY, fFrame.Width() / 2,
			fFrame.Height() / 2, width);
	} else {
		path.AddFrame(fFrame.left, fFrame.top, fFrame.right, fFrame.bottom,
			radius, width);
	}
	path.Fill(target.raster, target.clip, fStyle.color);
}


RectF
RectAnnotation::Bounds() const
{
	return fFrame.Grown(1);
}


bool
RectAnnotation::HitTest(PointF where, double tolerance) const
{
	if (!fFrame.Grown(tolerance).Contains(where))
		return false;
	if (fType == kEllipse) {
		double x = (where.x - (fFrame.left + fFrame.right) / 2)
			/ (fFrame.Width() / 2 + tolerance);
		double y = (where.y - (fFrame.top + fFrame.bottom) / 2)
			/ (fFrame.Height() / 2 + tolerance);
		if (x * x + y * y > 1)
			return false;
	}
	if (fStyle.filled || fType == kObscure)
		return true;
	// Only its line can be grabbed, so that what is inside stays reachable.
	double line = fStyle.strokeWidth + tolerance;
	if (fType == kEllipse) {
		double radiusX = fFrame.Width() / 2 - line;
		double radiusY = fFrame.Height() / 2 - line;
		if (radiusX <= 0 || radiusY <= 0)
			return true;
		double x = (where.x - (fFrame.left + fFrame.right) / 2) / radiusX;
		double y = (where.y - (fFrame.top + fFrame.bottom) / 2) / radiusY;
		return x * x + y * y >= 1;
	}
	RectF inner = fFrame.Grown(-line);
	return inner.Width() <= 0 || inner.Height() <= 0
		|| !inner.Contains(where);
}


void
RectAnnotation::MoveBy(double dx, double dy)
{
	fFrame = RectF(fFrame.left + dx, fFrame.top + dy, fFrame.right + dx,
		fFrame.bottom + dy);
}


void
RectAnnotation::SetEndPoints(PointF start, PointF end)
{
	fFrame = RectF(start, end);
}


bool
RectAnnotation::IsUsable() const
{
	return fFrame.Width() >= 2 && fFrame.Height() >= 2;
}


int
RectAnnotation::CountHandles() const
{
	return 4;
}


PointF
RectAnnotation::HandleAt(int index) const
{
	switch (index) {
		case 0:
			return PointF(fFrame.left, fFrame.top);
		case 1:
			return PointF(fFrame.right, fFrame.top);
		case 2:
			return PointF(fFrame.right, fFrame.bottom);
		default:
			return PointF(fFrame.left, fFrame.bottom);
	}
}


void
RectAnnotation::MoveHandleTo(int index, PointF where)
{
	// Never turned inside out: the handle that is dragged stays the same.
	const double least = 2;
	if (index == 0 || index == 3)
		fFrame.left = std::min(where.x, fFrame.right - least);
	else
		fFrame.right = std::max(where.x, fFrame.left + least);
	if (index == 0 || index == 1)
		fFrame.top = std::min(where.y, fFrame.bottom - least);
	else
		fFrame.bottom = std::max(where.y, fFrame.top + least);
}


// #pragma mark - PenAnnotation


PenAnnotation::PenAnnotation(annotation_type type,
	const AnnotationStyle& style)
	:
	Annotation(type, style)
{
}


Annotation*
PenAnnotation::Clone() const
{
	return new PenAnnotation(*this);
}


double
PenAnnotation::_Width() const
{
	return fType == kHighlighter ? fStyle.strokeWidth * 4
		: fStyle.strokeWidth;
}


void
PenAnnotation::Draw(const AnnotationTarget& target) const
{
	PathFiller path = path_for(target);
	path.AddPolyline(fPoints.data(), (int)fPoints.size(), _Width());
	path.Fill(target.raster, target.clip, fType == kHighlighter
		? with_alpha(fStyle.color, 100) : fStyle.color);
}


RectF
PenAnnotation::Bounds() const
{
	if (fPoints.empty())
		return RectF();
	RectF bounds(fPoints[0], fPoints[0]);
	for (const PointF& point : fPoints) {
		bounds.left = std::min(bounds.left, point.x);
		bounds.top = std::min(bounds.top, point.y);
		bounds.right = std::max(bounds.right, point.x);
		bounds.bottom = std::max(bounds.bottom, point.y);
	}
	return bounds.Grown(_Width() / 2 + 1);
}


bool
PenAnnotation::HitTest(PointF where, double tolerance) const
{
	double reach = _Width() / 2 + tolerance;
	for (size_t i = 0; i < fPoints.size(); i++) {
		if (distance_to_segment(where, fPoints[i > 0 ? i - 1 : 0],
				fPoints[i]) <= reach)
			return true;
	}
	return false;
}


void
PenAnnotation::MoveBy(double dx, double dy)
{
	for (PointF& point : fPoints)
		point = PointF(point.x + dx, point.y + dy);
}


void
PenAnnotation::AddPoint(PointF point)
{
	if (!fPoints.empty() && fabs(fPoints.back().x - point.x) < 0.5
		&& fabs(fPoints.back().y - point.y) < 0.5)
		return;
	fPoints.push_back(point);
}


bool
PenAnnotation::IsUsable() const
{
	return !fPoints.empty();
}


// #pragma mark - TextAnnotation


TextAnnotation::TextAnnotation(const AnnotationStyle& style, PointF position,
	const char* text)
	:
	Annotation(kText, style),
	fPosition(position),
	fText(text)
{
	while (!fText.empty() && fText[fText.size() - 1] == '\n')
		fText.resize(fText.size() - 1);
}


Annotation*
TextAnnotation::Clone() const
{
	return new TextAnnotation(*this);
}


static std::vector<std::string>
split_lines(const std::string& text)
{
	std::vector<std::string> lines;
	size_t start = 0;
	while (true) {
		size_t end = text.find('\n', start);
		if (end == std::string::npos) {
			lines.push_back(text.substr(start));
			return lines;
		}
		lines.push_back(text.substr(start, end - start));
		start = end + 1;
	}
}


void
TextAnnotation::_Measure(double& width, double& height, double& lineHeight,
	double& ascent) const
{
	width = 0;
	height = lineHeight = ascent = 0;
	if (sOutliner == NULL)
		return;
	double descent;
	double leading;
	sOutliner->GetHeight(fStyle.fontSize, ascent, descent, leading);
	lineHeight = ascent + descent + leading;
	std::vector<std::string> lines = split_lines(fText);
	for (const std::string& line : lines) {
		width = std::max(width, sOutliner->TextWidth(line.c_str(),
			fStyle.fontSize));
	}
	height = lineHeight * lines.size();
}


void
TextAnnotation::Draw(const AnnotationTarget& target) const
{
	double width, height, lineHeight, ascent;
	_Measure(width, height, lineHeight, ascent);
	if (lineHeight <= 0)
		return;
	std::vector<std::string> lines = split_lines(fText);

	if (fStyle.filled) {
		// on a label
		double margin = fStyle.fontSize * 0.3;
		PathFiller label = path_for(target);
		label.AddRect(fPosition.x - margin, fPosition.y - margin / 2,
			fPosition.x + width + margin, fPosition.y + height + margin / 2,
			margin);
		label.Fill(target.raster, target.clip, fStyle.color);
	}

	uint32_t color = fStyle.filled ? contrasting(fStyle.color)
		: fStyle.color;
	for (int pass = fStyle.filled ? 1 : 0; pass < 2; pass++) {
		// A faint shadow in the opposite tone keeps the text readable on
		// every picture.
		double offset = pass == 0 ? std::max(1.0, fStyle.fontSize / 20) : 0;
		PathFiller path = path_for(target);
		double y = fPosition.y + ascent + offset;
		for (const std::string& line : lines) {
			sOutliner->AddText(path, line.c_str(),
				PointF(fPosition.x + offset, y), fStyle.fontSize);
			y += lineHeight;
		}
		path.Fill(target.raster, target.clip, pass == 0
			? with_alpha(pixel_luma(color) > 60 ? 0xff000000 : 0xffffffff, 110)
			: color);
	}
}


RectF
TextAnnotation::Bounds() const
{
	double width, height, lineHeight, ascent;
	_Measure(width, height, lineHeight, ascent);
	return RectF(fPosition.x, fPosition.y, fPosition.x + width,
		fPosition.y + height).Grown(fStyle.fontSize * 0.3 + 1);
}


void
TextAnnotation::MoveBy(double dx, double dy)
{
	fPosition = PointF(fPosition.x + dx, fPosition.y + dy);
}


bool
TextAnnotation::IsUsable() const
{
	return fText.find_first_not_of(" \t\n") != std::string::npos;
}


int
TextAnnotation::CountHandles() const
{
	return 1;
}


PointF
TextAnnotation::HandleAt(int index) const
{
	double width, height, lineHeight, ascent;
	_Measure(width, height, lineHeight, ascent);
	return PointF(fPosition.x + width, fPosition.y + height);
}


void
TextAnnotation::MoveHandleTo(int index, PointF where)
{
	// the corner sets the size of the letters
	double width, height, lineHeight, ascent;
	_Measure(width, height, lineHeight, ascent);
	if (height <= 0)
		return;
	double factor = (where.y - fPosition.y) / height;
	fStyle.fontSize = std::min(4000.0, std::max(6.0,
		fStyle.fontSize * std::max(0.05, factor)));
}


// #pragma mark - CounterAnnotation


CounterAnnotation::CounterAnnotation(const AnnotationStyle& style,
	PointF center, int number)
	:
	Annotation(kCounter, style),
	fCenter(center),
	fNumber(number)
{
}


Annotation*
CounterAnnotation::Clone() const
{
	return new CounterAnnotation(*this);
}


double
CounterAnnotation::_Radius() const
{
	return std::max(6.0, fStyle.fontSize * 0.75);
}


void
CounterAnnotation::Draw(const AnnotationTarget& target) const
{
	double radius = _Radius();
	PathFiller path = path_for(target);
	path.AddEllipse(fCenter.x + radius * 0.06, fCenter.y + radius * 0.12,
		radius, radius);
	path.Fill(target.raster, target.clip, 0x50000000);
	path.AddEllipse(fCenter.x, fCenter.y, radius, radius);
	path.Fill(target.raster, target.clip, fStyle.color);
	uint32_t ink = contrasting(fStyle.color);
	path.AddEllipseFrame(fCenter.x, fCenter.y, radius * 0.92, radius * 0.92,
		radius * 0.1);
	path.Fill(target.raster, target.clip, ink);
	if (sOutliner == NULL)
		return;

	char text[16];
	snprintf(text, sizeof(text), "%d", fNumber);
	double size = radius * (fNumber < 10 ? 1.25 : fNumber < 100 ? 1 : 0.75);
	double ascent, descent, leading;
	sOutliner->GetHeight(size, ascent, descent, leading);
	double width = sOutliner->TextWidth(text, size);
	// digits are about 72 % of the size high
	sOutliner->AddText(path, text, PointF(fCenter.x - width / 2,
		fCenter.y + size * 0.36), size);
	path.Fill(target.raster, target.clip, ink);
}


RectF
CounterAnnotation::Bounds() const
{
	double radius = _Radius() * 1.15 + 1;
	return RectF(fCenter.x - radius, fCenter.y - radius, fCenter.x + radius,
		fCenter.y + radius);
}


bool
CounterAnnotation::HitTest(PointF where, double tolerance) const
{
	return hypot(where.x - fCenter.x, where.y - fCenter.y)
		<= _Radius() + tolerance;
}


void
CounterAnnotation::MoveBy(double dx, double dy)
{
	fCenter = PointF(fCenter.x + dx, fCenter.y + dy);
}
