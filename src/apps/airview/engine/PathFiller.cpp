/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "PathFiller.h"

#include <math.h>

#include <algorithm>

#include "Parallel.h"


PathFiller::PathFiller(double scale, double offsetX, double offsetY)
	:
	fScale(scale),
	fOffsetX(offsetX),
	fOffsetY(offsetY)
{
}


void
PathFiller::_AddEdge(double x0, double y0, double x1, double y1)
{
	Edge edge;
	edge.x0 = x0 * fScale + fOffsetX;
	edge.y0 = y0 * fScale + fOffsetY;
	edge.x1 = x1 * fScale + fOffsetX;
	edge.y1 = y1 * fScale + fOffsetY;
	if (edge.y0 != edge.y1)
		fEdges.push_back(edge);
}


void
PathFiller::MoveTo(double x, double y)
{
	Close();
	fStart = fLast = PointF(x, y);
}


void
PathFiller::LineTo(double x, double y)
{
	_AddEdge(fLast.x, fLast.y, x, y);
	fLast = PointF(x, y);
}


void
PathFiller::CurveTo(double x1, double y1, double x2, double y2, double x3,
	double y3)
{
	double length = (fabs(x1 - fLast.x) + fabs(y1 - fLast.y) + fabs(x2 - x1)
		+ fabs(y2 - y1) + fabs(x3 - x2) + fabs(y3 - y2)) * fScale;
	int steps = std::min(64, std::max(3, (int)(sqrt(length) * 1.2)));
	PointF from = fLast;
	for (int i = 1; i <= steps; i++) {
		double t = (double)i / steps;
		double u = 1 - t;
		double a = u * u * u;
		double b = 3 * u * u * t;
		double c = 3 * u * t * t;
		double d = t * t * t;
		LineTo(a * from.x + b * x1 + c * x2 + d * x3,
			a * from.y + b * y1 + c * y2 + d * y3);
	}
}


void
PathFiller::Close()
{
	if (fLast.x != fStart.x || fLast.y != fStart.y)
		LineTo(fStart.x, fStart.y);
}


void
PathFiller::_AddContour(const std::vector<PointF>& points, bool hole)
{
	const size_t count = points.size();
	if (count < 3)
		return;
	double area = 0;
	for (size_t i = 0; i < count; i++) {
		const PointF& a = points[i];
		const PointF& b = points[(i + 1) % count];
		area += a.x * b.y - b.x * a.y;
	}
	bool reverse = (area < 0) != hole;
	for (size_t i = 0; i < count; i++) {
		const PointF& a = points[i];
		const PointF& b = points[(i + 1) % count];
		if (reverse)
			_AddEdge(b.x, b.y, a.x, a.y);
		else
			_AddEdge(a.x, a.y, b.x, b.y);
	}
}


void
PathFiller::AddPolygon(const PointF* points, int count)
{
	_AddContour(std::vector<PointF>(points, points + count), false);
}


static void
ellipse_points(std::vector<PointF>& points, double centerX, double centerY,
	double radiusX, double radiusY, double from, double to, double scale)
{
	double size = std::max(radiusX, radiusY) * scale;
	int steps = std::max(4, (int)(sqrt(size) * 10 * (to - from) / (2 * M_PI)));
	for (int i = 0; i <= steps; i++) {
		double angle = from + (to - from) * i / steps;
		points.push_back(PointF(centerX + cos(angle) * radiusX,
			centerY + sin(angle) * radiusY));
	}
}


static void
round_rect_points(std::vector<PointF>& points, double left, double top,
	double right, double bottom, double radius, double scale)
{
	radius = std::min(radius, std::min(right - left, bottom - top) / 2);
	if (radius <= 0) {
		points.push_back(PointF(left, top));
		points.push_back(PointF(right, top));
		points.push_back(PointF(right, bottom));
		points.push_back(PointF(left, bottom));
		return;
	}
	ellipse_points(points, left + radius, top + radius, radius, radius,
		M_PI, M_PI * 1.5, scale);
	ellipse_points(points, right - radius, top + radius, radius, radius,
		M_PI * 1.5, M_PI * 2, scale);
	ellipse_points(points, right - radius, bottom - radius, radius, radius,
		0, M_PI * 0.5, scale);
	ellipse_points(points, left + radius, bottom - radius, radius, radius,
		M_PI * 0.5, M_PI, scale);
}


void
PathFiller::AddRect(double left, double top, double right, double bottom,
	double radius)
{
	std::vector<PointF> points;
	round_rect_points(points, left, top, right, bottom, radius, fScale);
	_AddContour(points, false);
}


void
PathFiller::AddFrame(double left, double top, double right, double bottom,
	double radius, double width)
{
	AddRect(left, top, right, bottom, radius);
	if (right - left > width * 2 && bottom - top > width * 2) {
		std::vector<PointF> points;
		round_rect_points(points, left + width, top + width, right - width,
			bottom - width, std::max(0.0, radius - width), fScale);
		_AddContour(points, true);
	}
}


void
PathFiller::AddEllipse(double centerX, double centerY, double radiusX,
	double radiusY)
{
	std::vector<PointF> points;
	ellipse_points(points, centerX, centerY, radiusX, radiusY, 0, 2 * M_PI,
		fScale);
	_AddContour(points, false);
}


void
PathFiller::AddEllipseFrame(double centerX, double centerY, double radiusX,
	double radiusY, double width)
{
	AddEllipse(centerX, centerY, radiusX, radiusY);
	if (radiusX > width && radiusY > width) {
		std::vector<PointF> points;
		ellipse_points(points, centerX, centerY, radiusX - width,
			radiusY - width, 0, 2 * M_PI, fScale);
		_AddContour(points, true);
	}
}


void
PathFiller::AddLine(PointF from, PointF to, double width, bool roundCaps)
{
	double dx = to.x - from.x;
	double dy = to.y - from.y;
	double length = sqrt(dx * dx + dy * dy);
	if (length > 0) {
		dx *= width / 2 / length;
		dy *= width / 2 / length;
		PointF points[4] = {
			PointF(from.x - dy, from.y + dx), PointF(to.x - dy, to.y + dx),
			PointF(to.x + dy, to.y - dx), PointF(from.x + dy, from.y - dx)
		};
		AddPolygon(points, 4);
	}
	if (roundCaps) {
		AddEllipse(from.x, from.y, width / 2, width / 2);
		if (length > 0)
			AddEllipse(to.x, to.y, width / 2, width / 2);
	}
}


void
PathFiller::AddPolyline(const PointF* points, int count, double width)
{
	if (count == 1)
		AddEllipse(points[0].x, points[0].y, width / 2, width / 2);
	for (int i = 1; i < count; i++)
		AddLine(points[i - 1], points[i], width, true);
}


// Adds what an edge covers to one row of the accumulation buffer: the sum of
// its values up to a pixel is how much of that pixel lies inside.
static inline void
accumulate_row(float* row, int width, float x0, float x1, float coverage,
	int& lowest, int& highest)
{
	if (x0 > x1)
		std::swap(x0, x1);
	if (x0 >= width)
		return;
	if (x1 <= 0) {
		row[0] += coverage;
		lowest = 0;
		highest = std::max(highest, 0);
		return;
	}
	if (x0 < 0) {
		// what lies to the left counts for the whole row
		float part = -x0 / (x1 - x0);
		row[0] += coverage * part;
		coverage *= 1 - part;
		x0 = 0;
	}
	if (x1 > width) {
		coverage *= (width - x0) / (x1 - x0);
		x1 = width;
	}
	int first = (int)x0;
	int last = (int)ceilf(x1);
	lowest = std::min(lowest, first);
	highest = std::max(highest, std::min(last, width));
	if (last <= first + 1) {
		float middle = (x0 + x1) / 2 - first;
		row[first] += coverage * (1 - middle);
		row[first + 1] += coverage * middle;
		return;
	}
	float slope = 1 / (x1 - x0);
	float start = first + 1 - x0;
	float area = 0.5f * slope * start * start;
	row[first] += coverage * area;
	float previous = area;
	for (int x = first + 1; x < last; x++) {
		float end = std::min((float)(x + 1), x1);
		float covered = (end - x) * (((end + x) / 2) - x0) * slope
			+ (x + 1 - end);
		row[x] += coverage * (covered - previous);
		previous = covered;
	}
	row[last] += coverage * (1 - previous);
}


void
PathFiller::Fill(Raster& target, const PixelRect& wanted, uint32_t color)
{
	Close();
	std::vector<Edge> edges;
	edges.swap(fEdges);
	fStart = fLast = PointF();
	if (edges.empty())
		return;

	float left = edges[0].x0, right = left;
	float top = edges[0].y0, bottom = top;
	for (const Edge& edge : edges) {
		left = std::min(left, std::min(edge.x0, edge.x1));
		right = std::max(right, std::max(edge.x0, edge.x1));
		top = std::min(top, std::min(edge.y0, edge.y1));
		bottom = std::max(bottom, std::max(edge.y0, edge.y1));
	}
	PixelRect clip = wanted.Intersect(target.Bounds());
	if (clip.IsEmpty() || right <= clip.left || left >= clip.right
		|| bottom <= clip.top || top >= clip.bottom)
		return;
	PixelRect area((int)floorf(std::max(left, (float)clip.left)),
		(int)floorf(std::max(top, (float)clip.top)),
		(int)ceilf(std::min(right, (float)clip.right)),
		(int)ceilf(std::min(bottom, (float)clip.bottom)));
	area = area.Intersect(clip);
	if (area.IsEmpty())
		return;

	const uint32_t opacity = color >> 24;
	const bool alpha = target.HasAlpha();
	const int width = area.Width();
	const int bandRows = 32;
	parallel_for((area.Height() + bandRows - 1) / bandRows, 1,
			[&](int firstBand, int lastBand) {
		std::vector<float> sums((size_t)(width + 2) * bandRows, 0.0f);
		for (int band = firstBand; band < lastBand; band++) {
			int bandTop = area.top + band * bandRows;
			int bandBottom = std::min(bandTop + bandRows, area.bottom);
			int lowest[bandRows];
			int highest[bandRows];
			std::fill(lowest, lowest + bandRows, width);
			std::fill(highest, highest + bandRows, -1);

			for (const Edge& edge : edges) {
				float y0 = edge.y0, y1 = edge.y1;
				float x0 = edge.x0, x1 = edge.x1;
				float direction = 1;
				if (y0 > y1) {
					std::swap(y0, y1);
					std::swap(x0, x1);
					direction = -1;
				}
				if (y1 <= bandTop || y0 >= bandBottom)
					continue;
				float slope = (x1 - x0) / (y1 - y0);
				int from = std::max(bandTop, (int)floorf(y0));
				int to = std::min(bandBottom, (int)ceilf(y1));
				for (int y = from; y < to; y++) {
					float begin = std::max((float)y, y0);
					float end = std::min((float)(y + 1), y1);
					if (end <= begin)
						continue;
					int row = y - bandTop;
					accumulate_row(&sums[(size_t)row * (width + 2)], width,
						x0 + (begin - y0) * slope - area.left,
						x0 + (end - y0) * slope - area.left,
						direction * (end - begin), lowest[row],
						highest[row]);
				}
			}

			for (int y = bandTop; y < bandBottom; y++) {
				int row = y - bandTop;
				if (highest[row] < 0)
					continue;
				float* sum = &sums[(size_t)row * (width + 2)];
				uint32_t* out = target.Row(y) + area.left;
				float covered = 0;
				int x = lowest[row];
				for (; x < width; x++) {
					covered += sum[x];
					if (x > highest[row] && fabsf(covered) < 0.002f)
						break;
					uint32_t coverage = (uint32_t)(std::min(fabsf(covered),
						1.0f) * opacity + 0.5f);
					if (coverage == 0)
						continue;
					out[x] = alpha ? blend_straight(out[x], color, coverage)
						: blend_straight(out[x] | 0xff000000, color, coverage);
				}
				std::fill(sum + lowest[row],
					sum + std::min(highest[row] + 2, width + 2), 0.0f);
			}
		}
	});
}
