/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef ANNOTATION_H
#define ANNOTATION_H


#include <memory>
#include <string>
#include <vector>

#include "PathFiller.h"
#include "Render.h"


enum annotation_type {
	kArrow = 0,
	kLine,
	kRectangle,
	kEllipse,
	kPen,
	kHighlighter,
	kText,
	kCounter,
	kObscure			// a blurred or pixelated rectangle
};


struct AnnotationStyle {
	uint32_t	color;
	double		strokeWidth;
		// this and the font size are in image pixels
	double		fontSize;
	bool		filled;
	bool		pixelate;

				AnnotationStyle();

	bool		operator==(const AnnotationStyle& other) const;
};


struct RectF {
	double		left;
	double		top;
	double		right;
	double		bottom;

				RectF() : left(0), top(0), right(0), bottom(0) {}
				RectF(double left, double top, double right, double bottom)
					: left(left), top(top), right(right), bottom(bottom) {}
				RectF(PointF a, PointF b);

	double		Width() const { return right - left; }
	double		Height() const { return bottom - top; }
	bool		Contains(PointF point) const
					{ return point.x >= left && point.x <= right
						&& point.y >= top && point.y <= bottom; }
	RectF		Grown(double by) const
					{ return RectF(left - by, top - by, right + by,
						bottom + by); }
};


// Gives the shapes of text. The program does it with its fonts.
class TextOutliner {
public:
	virtual						~TextOutliner() {}

	virtual	void				AddText(PathFiller& path, const char* text,
									PointF baseline, double size) = 0;
	virtual	double				TextWidth(const char* text, double size) = 0;
	virtual	void				GetHeight(double size, double& ascent,
									double& descent, double& leading) = 0;
};


struct AnnotationTarget {
	Raster&				raster;
	PixelRect			clip;
	Viewport			view;
		// where the image is in the raster
};


// Something drawn on an image. It stays an object until the image is saved,
// so that it can be moved and changed. All coordinates are of the image.
class Annotation {
public:
								Annotation(annotation_type type,
									const AnnotationStyle& style);
	virtual						~Annotation();

	virtual	Annotation*			Clone() const = 0;
	virtual	void				Draw(const AnnotationTarget& target) const = 0;
	virtual	RectF				Bounds() const = 0;
									// everything it touches
	virtual	bool				HitTest(PointF where, double tolerance) const;
	virtual	void				MoveBy(double dx, double dy) = 0;

	virtual	void				SetEndPoints(PointF start, PointF end);
									// how it is made by dragging
	virtual	void				AddPoint(PointF point);
	virtual	bool				IsUsable() const;

	virtual	int					CountHandles() const;
	virtual	PointF				HandleAt(int index) const;
	virtual	void				MoveHandleTo(int index, PointF where);

			annotation_type		Type() const { return fType; }
			const AnnotationStyle& Style() const { return fStyle; }
	virtual	void				SetStyle(const AnnotationStyle& style);

	static	Annotation*			Create(annotation_type type,
									const AnnotationStyle& style);
	static	void				SetOutliner(TextOutliner* outliner);

protected:
	static	TextOutliner*		sOutliner;

			annotation_type		fType;
			AnnotationStyle		fStyle;
};

typedef std::shared_ptr<Annotation> AnnotationRef;


class LineAnnotation : public Annotation {
public:
								LineAnnotation(annotation_type type,
									const AnnotationStyle& style);

	virtual	Annotation*			Clone() const;
	virtual	void				Draw(const AnnotationTarget& target) const;
	virtual	RectF				Bounds() const;
	virtual	bool				HitTest(PointF where, double tolerance) const;
	virtual	void				MoveBy(double dx, double dy);
	virtual	void				SetEndPoints(PointF start, PointF end);
	virtual	bool				IsUsable() const;
	virtual	int					CountHandles() const;
	virtual	PointF				HandleAt(int index) const;
	virtual	void				MoveHandleTo(int index, PointF where);

private:
			double				_HeadSize() const;

			PointF				fStart;
			PointF				fEnd;
};


class RectAnnotation : public Annotation {
public:
								RectAnnotation(annotation_type type,
									const AnnotationStyle& style);

	virtual	Annotation*			Clone() const;
	virtual	void				Draw(const AnnotationTarget& target) const;
	virtual	RectF				Bounds() const;
	virtual	bool				HitTest(PointF where, double tolerance) const;
	virtual	void				MoveBy(double dx, double dy);
	virtual	void				SetEndPoints(PointF start, PointF end);
	virtual	bool				IsUsable() const;
	virtual	int					CountHandles() const;
	virtual	PointF				HandleAt(int index) const;
	virtual	void				MoveHandleTo(int index, PointF where);

private:
			RectF				fFrame;
};


class PenAnnotation : public Annotation {
public:
								PenAnnotation(annotation_type type,
									const AnnotationStyle& style);

	virtual	Annotation*			Clone() const;
	virtual	void				Draw(const AnnotationTarget& target) const;
	virtual	RectF				Bounds() const;
	virtual	bool				HitTest(PointF where, double tolerance) const;
	virtual	void				MoveBy(double dx, double dy);
	virtual	void				AddPoint(PointF point);
	virtual	bool				IsUsable() const;

private:
			double				_Width() const;

			std::vector<PointF>	fPoints;
};


class TextAnnotation : public Annotation {
public:
								TextAnnotation(const AnnotationStyle& style,
									PointF position, const char* text);

	virtual	Annotation*			Clone() const;
	virtual	void				Draw(const AnnotationTarget& target) const;
	virtual	RectF				Bounds() const;
	virtual	void				MoveBy(double dx, double dy);
	virtual	bool				IsUsable() const;
	virtual	int					CountHandles() const;
	virtual	PointF				HandleAt(int index) const;
	virtual	void				MoveHandleTo(int index, PointF where);

			const std::string&	Text() const { return fText; }
			PointF				Position() const { return fPosition; }

private:
			void				_Measure(double& width, double& height,
									double& lineHeight, double& ascent) const;

			PointF				fPosition;
				// left top of the first line
			std::string			fText;
};


class CounterAnnotation : public Annotation {
public:
								CounterAnnotation(const AnnotationStyle& style,
									PointF center, int number);

	virtual	Annotation*			Clone() const;
	virtual	void				Draw(const AnnotationTarget& target) const;
	virtual	RectF				Bounds() const;
	virtual	bool				HitTest(PointF where, double tolerance) const;
	virtual	void				MoveBy(double dx, double dy);

private:
			double				_Radius() const;

			PointF				fCenter;
			int					fNumber;
};


#endif	// ANNOTATION_H
