/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef PATH_FILLER_H
#define PATH_FILLER_H


#include <vector>

#include "Raster.h"


struct PointF {
	double		x;
	double		y;

				PointF() : x(0), y(0) {}
				PointF(double x, double y) : x(x), y(y) {}
};


// Draws smooth shapes into a raster, with its alpha kept right, which
// app_server doesn't do in bitmaps. What is on screen and what is saved come
// from the same code.
class PathFiller {
public:
								PathFiller(double scale = 1, double offsetX = 0,
									double offsetY = 0);
									// points are scaled and then moved

			// Shapes that overlap count once; holes run the other way round
			// than what they are cut from.
			void				MoveTo(double x, double y);
			void				LineTo(double x, double y);
			void				CurveTo(double x1, double y1, double x2,
									double y2, double x3, double y3);
			void				Close();

			void				AddPolygon(const PointF* points, int count);
									// turned the way all others are
			void				AddRect(double left, double top, double right,
									double bottom, double radius = 0);
			void				AddEllipse(double centerX, double centerY,
									double radiusX, double radiusY);
			void				AddLine(PointF from, PointF to, double width,
									bool roundCaps = true);
			void				AddPolyline(const PointF* points, int count,
									double width);
			void				AddFrame(double left, double top, double right,
									double bottom, double radius,
									double width);
									// the width lies inside of the rectangle
			void				AddEllipseFrame(double centerX, double centerY,
									double radiusX, double radiusY,
									double width);

			void				Fill(Raster& target, const PixelRect& clip,
									uint32_t color);
									// a straight color; forgets the shapes

private:
	struct Edge {
		float x0;
		float y0;
		float x1;
		float y1;
	};

			void				_AddEdge(double x0, double y0, double x1,
									double y1);
			void				_AddContour(const std::vector<PointF>& points,
									bool hole);

			double				fScale;
			double				fOffsetX;
			double				fOffsetY;
			PointF				fStart;
			PointF				fLast;
			std::vector<Edge>	fEdges;
};


#endif	// PATH_FILLER_H
