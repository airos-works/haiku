/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

// Tests of the image engine of airView. They need nothing of the system; on
// the build machine:
//	c++ -std=c++17 -O2 -pthread -I../../../apps/airview/engine EngineTest.cpp
//		../../../apps/airview/engine/*.cpp -o EngineTest


#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <chrono>

#include "Annotation.h"
#include "Document.h"
#include "Effect.h"
#include "Filters.h"
#include "Parallel.h"
#include "PathFiller.h"
#include "PhotoInfo.h"
#include "Render.h"


static int sFailures = 0;
static int sChecks = 0;


#define CHECK(condition) \
	do { \
		sChecks++; \
		if (!(condition)) { \
			sFailures++; \
			printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #condition); \
		} \
	} while (false)


static int
difference(uint32_t a, uint32_t b)
{
	int most = 0;
	for (int c = 0; c < 32; c += 8) {
		most = std::max(most,
			abs((int)((a >> c) & 0xff) - (int)((b >> c) & 0xff)));
	}
	return most;
}


static MutableRasterRef
solid(int width, int height, uint32_t color, bool alpha = false)
{
	MutableRasterRef raster = create_raster(width, height, alpha);
	for (int y = 0; y < height; y++)
		std::fill(raster->Row(y), raster->Row(y) + width, color);
	return raster;
}


// every pixel has its own color
static MutableRasterRef
pattern(int width, int height, bool alpha = false)
{
	MutableRasterRef raster = create_raster(width, height, alpha);
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			raster->Row(y)[x] = make_pixel(x & 0xff, y & 0xff,
				(x * 7 + y * 13) & 0xff, alpha ? (x * 5) & 0xff : 255);
		}
	}
	return raster;
}


static MutableRasterRef
smooth_picture(int width, int height)
{
	MutableRasterRef raster = create_raster(width, height, false);
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			raster->Row(y)[x] = make_pixel(x * 255 / (width - 1),
				y * 255 / (height - 1), 128);
		}
	}
	return raster;
}


static bool
same(const Raster& a, const Raster& b, int tolerance = 0)
{
	if (a.Width() != b.Width() || a.Height() != b.Height())
		return false;
	for (int y = 0; y < a.Height(); y++) {
		for (int x = 0; x < a.Width(); x++) {
			if (difference(a.PixelAt(x, y), b.PixelAt(x, y)) > tolerance)
				return false;
		}
	}
	return true;
}


static void
test_parallel()
{
	std::atomic<int> sum(0);
	parallel_for(100000, 7, [&](int from, int to) {
		for (int i = from; i < to; i++)
			sum += i % 10;
	});
	CHECK(sum == 450000);
	// one within another
	sum = 0;
	parallel_for(40, 1, [&](int from, int to) {
		for (int i = from; i < to; i++) {
			parallel_for(100, 3, [&](int a, int b) { sum += b - a; });
		}
	});
	CHECK(sum == 4000);
	parallel_for(0, 1, [&](int, int) { sum = -1; });
	CHECK(sum == 4000);
}


static void
test_pixels()
{
	CHECK(scale_pixel(0xffffffff, 255) == 0xffffffff);
	CHECK(scale_pixel(0xffffffff, 0) == 0);
	CHECK(blend_straight(0xff000000, 0xffffffff, 255) == 0xffffffff);
	CHECK(difference(blend_straight(0xff000000, 0xffffffff, 128),
		0xff808080) <= 1);
	// over nothing the color stays, with the coverage as its alpha
	CHECK(difference(blend_straight(0x00000000, 0xffff8000, 128),
		0x80ff8000) <= 2);
	for (int alpha = 1; alpha < 256; alpha++) {
		uint32_t pixel = ((uint32_t)alpha << 24) | 0x00ff8000;
		CHECK(difference(unpremultiply(premultiply(pixel)), pixel)
			<= 128 / alpha + 1);
	}
}


static void
test_geometry()
{
	MutableRasterRef image = pattern(71, 43, true);
	MutableRasterRef right = turn_raster(*image, kTurnRight);
	CHECK(right->Width() == 43 && right->Height() == 71);
	// what was at the left top is at the right top
	CHECK(right->PixelAt(42, 0) == image->PixelAt(0, 0));
	MutableRasterRef left = turn_raster(*image, kTurnLeft);
	CHECK(left->PixelAt(0, 70) == image->PixelAt(0, 0));
	CHECK(same(*turn_raster(*right, kTurnLeft), *image));
	CHECK(same(*turn_raster(*right, kTurnRight),
		*turn_raster(*image, kTurnAround)));
	CHECK(same(*turn_raster(*turn_raster(*image, kFlipHorizontal),
		kFlipVertical), *turn_raster(*image, kTurnAround)));
	CHECK(turn_raster(*image, kFlipHorizontal)->PixelAt(70, 5)
		== image->PixelAt(0, 5));

	MutableRasterRef part = crop_raster(*image, PixelRect(10, 5, 100, 20));
	CHECK(part->Width() == 61 && part->Height() == 15);
	CHECK(part->PixelAt(0, 0) == image->PixelAt(10, 5));
	CHECK(crop_raster(*image, PixelRect(80, 0, 90, 10)) == NULL);
	CHECK(create_raster(0, 10, false) == NULL);
	CHECK(create_raster(1 << 30, 1 << 30, false) == NULL);
}


static void
test_render()
{
	RasterRef image = pattern(200, 120);
	Pyramid pyramid(image);
	CHECK(pyramid.IsValid());
	CHECK(pyramid.LevelFor(1) == 0);
	CHECK(pyramid.LevelFor(0.51) == 0);
	CHECK(pyramid.LevelFor(0.5) == 1);

	// one to one, all qualities give the pixels themselves
	RenderOptions options;
	options.matte = 0x80102030;
	for (int quality = kRenderPixels; quality <= kRenderFine; quality++) {
		options.quality = (render_quality)quality;
		MutableRasterRef out = solid(240, 140, 0x12345678, true);
		Viewport view;
		view.left = -20;
		view.top = -10;
		render_view(pyramid, view, options, *out, out->Bounds());
		CHECK(out->PixelAt(0, 0) == 0x80102030);
		CHECK(out->PixelAt(239, 139) == 0x80102030);
		CHECK(out->PixelAt(20, 10) == image->PixelAt(0, 0));
		CHECK(out->PixelAt(219, 129) == image->PixelAt(199, 119));
		CHECK(out->PixelAt(19, 10) == 0x80102030);
		CHECK(out->PixelAt(120, 70) == image->PixelAt(100, 60));
	}

	// a part drawn on its own is what it is in the whole
	RasterRef picture = smooth_picture(1000, 700);
	Pyramid large(picture);
	const double scales[] = { 0.13, 0.25, 0.37, 0.5, 0.8, 1.7, 9 };
	for (double scale : scales) {
		for (int quality = kRenderPixels; quality <= kRenderFine; quality++) {
			options.quality = (render_quality)quality;
			Viewport view;
			view.scale = scale;
			view.left = 33.3;
			view.top = -12.7;
			MutableRasterRef whole = solid(300, 200, 0, true);
			render_view(large, view, options, *whole, whole->Bounds());
			MutableRasterRef parts = solid(300, 200, 0, true);
			PixelRect areas[] = { PixelRect(0, 0, 131, 77),
				PixelRect(131, 0, 300, 77), PixelRect(0, 77, 300, 200) };
			for (const PixelRect& area : areas)
				render_view(large, view, options, *parts, area);
			CHECK(same(*whole, *parts, 1));

			// colors are where they belong
			int x = 150;
			int y = 120;
			double imageX = view.ToImageX(x + 0.5);
			double imageY = view.ToImageY(y + 0.5);
			if (imageX > 5 && imageX < 995 && imageY > 5 && imageY < 695) {
				uint32_t expected = make_pixel((int)(imageX / 1000 * 255),
					(int)(imageY / 700 * 255), 128);
				CHECK(difference(whole->PixelAt(x, y), expected) <= 3);
			}
		}
	}

	// all of one color stays that color, with every filter
	Pyramid flat(solid(333, 222, 0xff406080));
	for (double scale : scales) {
		for (int quality = kRenderPixels; quality <= kRenderFine; quality++) {
			options.quality = (render_quality)quality;
			Viewport view;
			view.scale = scale;
			MutableRasterRef out = solid(40, 25, 0, true);
			render_view(flat, view, options, *out, out->Bounds());
			CHECK(difference(out->PixelAt(0, 0), 0xff406080) <= 1);
			CHECK(difference(out->PixelAt(20, 12), 0xff406080) <= 1);
		}
	}

	// translucent images show the squares behind them
	Pyramid clear(solid(64, 64, 0x00ff0000, true));
	options.quality = kRenderFine;
	Viewport view;
	MutableRasterRef out = solid(64, 64, 0, true);
	render_view(clear, view, options, *out, out->Bounds());
	CHECK(out->PixelAt(0, 0) == options.checker[0]);
	CHECK(out->PixelAt(8, 0) == options.checker[1]);

	// tiny images
	for (int size = 1; size < 4; size++) {
		Pyramid tiny(solid(size, 1, 0xff112233));
		for (int quality = kRenderPixels; quality <= kRenderFine; quality++) {
			options.quality = (render_quality)quality;
			view.scale = 20;
			render_view(tiny, view, options, *out, out->Bounds());
			CHECK(difference(out->PixelAt(5, 5), 0xff112233) <= 1);
			view.scale = 0.1;
			render_view(tiny, view, options, *out, out->Bounds());
			CHECK(difference(out->PixelAt(0, 0), 0xff112233) <= 1);
		}
	}

	MutableRasterRef small = resize_raster(*picture, 100, 70);
	CHECK(small->Width() == 100 && small->Height() == 70);
	CHECK(difference(small->PixelAt(50, 35), picture->PixelAt(505, 355)) <= 3);
	MutableRasterRef clearSmall = resize_raster(*solid(50, 50, 0x40ff0000,
		true), 20, 20);
	CHECK(difference(clearSmall->PixelAt(10, 10), 0x40ff0000) <= 2);
}


static void
test_filters()
{
	// a blur keeps a flat area, and the mean of others
	MutableRasterRef flat = solid(100, 80, 0xff406080);
	for (double radius : { 1.0, 5.0, 30.0 }) {
		CHECK(blur_area(*flat, flat->Bounds(), radius));
		CHECK(difference(flat->PixelAt(50, 40), 0xff406080) <= 1);
		CHECK(difference(flat->PixelAt(0, 0), 0xff406080) <= 1);
	}
	for (double radius : { 3.0, 12.0 }) {
		MutableRasterRef dot = solid(101, 101, 0xff000000);
		for (int y = 40; y < 61; y++)
			std::fill(dot->Row(y) + 40, dot->Row(y) + 61, 0xffffffff);
		blur_area(*dot, dot->Bounds(), radius);
		double sum = 0;
		for (int y = 0; y < 101; y++) {
			for (int x = 0; x < 101; x++)
				sum += dot->PixelAt(x, y) & 0xff;
		}
		CHECK(fabs(sum / (441 * 255) - 1) < 0.03);
		// the same to all sides
		CHECK(difference(dot->PixelAt(38, 50), dot->PixelAt(62, 50)) <= 1);
		CHECK(difference(dot->PixelAt(38, 50), dot->PixelAt(50, 38)) <= 1);
	}

	// only the area changes
	MutableRasterRef image = pattern(120, 90);
	MutableRasterRef copy = image->Clone();
	PixelRect area(30, 20, 80, 60);
	blur_area(*copy, area, 8);
	CHECK(copy->PixelAt(29, 30) == image->PixelAt(29, 30));
	CHECK(copy->PixelAt(80, 30) == image->PixelAt(80, 30));
	CHECK(copy->PixelAt(50, 40) != image->PixelAt(50, 40));

	copy = solid(60, 60, 0xff404040);
	for (int y = 0; y < 60; y++)
		std::fill(copy->Row(y) + 30, copy->Row(y) + 60, 0xffc0c0c0);
	sharpen_area(*copy, copy->Bounds(), 1, 2);
	CHECK((copy->PixelAt(29, 30) & 0xff) < 0x40);
	CHECK((copy->PixelAt(30, 30) & 0xff) > 0xc0);
	CHECK(copy->PixelAt(5, 30) == 0xff404040);

	copy = image->Clone();
	pixelate_area(*copy, area, 10);
	CHECK(copy->PixelAt(30, 20) == copy->PixelAt(39, 29));
	CHECK(copy->PixelAt(30, 20) != copy->PixelAt(40, 20));
	CHECK(copy->PixelAt(29, 20) == image->PixelAt(29, 20));
	// partly outside, the squares stay where they are
	MutableRasterRef moved = image->Clone();
	pixelate_area(*moved, PixelRect(-5, -5, 40, 40), 10);
	CHECK(moved->PixelAt(0, 0) == moved->PixelAt(4, 4));
	CHECK(moved->PixelAt(4, 4) != moved->PixelAt(5, 4));

	// a hidden color of clear pixels does not bleed out
	MutableRasterRef edge = solid(40, 40, 0x00ff0000, true);
	for (int y = 0; y < 40; y++)
		std::fill(edge->Row(y) + 20, edge->Row(y) + 40, 0xff0000ff);
	blur_area(*edge, edge->Bounds(), 6);
	uint32_t pixel = edge->PixelAt(19, 20);
	CHECK(((pixel >> 16) & 0xff) < 8);
	CHECK((pixel & 0xff) > 245);
	CHECK((pixel >> 24) > 60 && (pixel >> 24) < 200);
}


static void
test_adjustments()
{
	Adjustments none;
	CHECK(none.IsNeutral());
	MutableRasterRef image = pattern(256, 64);
	MutableRasterRef copy = image->Clone();
	Adjuster(none).Apply(*copy, copy->Bounds());
	CHECK(same(*copy, *image, 1));

	// each control goes the way it says, and tones never change places
	for (int control = 0; control < 6; control++) {
		int before = 0;
		for (int step = -10; step <= 10; step++) {
			Adjustments change;
			float value = step / 10.0f;
			float* values[] = { &change.exposure, &change.contrast,
				&change.highlights, &change.shadows, &change.whites,
				&change.blacks };
			*values[control] = control == 0 ? value * 2 : value;
			uint32_t ramp[256];
			for (int i = 0; i < 256; i++)
				ramp[i] = make_pixel(i, i, i);
			Adjuster(change).Apply(ramp, 256);
			bool rising = true;
			for (int i = 1; i < 256; i++)
				rising &= (ramp[i] & 0xff) >= (ramp[i - 1] & 0xff);
			if (!rising)
				printf("control %d at %g folds tones\n", control, value);
			CHECK(rising);
			int probe = ramp[control == 5 || control == 3 ? 70 : 190] & 0xff;
			CHECK(step == -10 || probe >= before);
			before = probe;
		}
	}
	Adjustments gray;
	gray.saturation = -1;
	uint32_t red = 0xffff0000;
	Adjuster(gray).Apply(&red, 1);
	CHECK(((red >> 16) & 0xff) == (red & 0xff));
	uint32_t clear = 0x33445566;
	Adjuster(gray).Apply(&clear, 1);
	CHECK((clear >> 24) == 0x33);

	// a flat, dark, yellow picture gets better
	MutableRasterRef dull = create_raster(400, 300, false);
	for (int y = 0; y < 300; y++) {
		for (int x = 0; x < 400; x++) {
			int value = 40 + (x * 60) / 400 + (y * 20) / 300;
			dull->Row(y)[x] = make_pixel(value + 6, value, value - 8);
		}
	}
	Adjustments better = auto_enhance(Pyramid(dull));
	CHECK(!better.IsNeutral());
	CHECK(better.whites > 0 && better.blacks < 0);
	CHECK(better.warmth < 0);
	copy = dull->Clone();
	Adjuster(better).Apply(*copy, copy->Bounds());
	int span = pixel_luma(copy->PixelAt(399, 299))
		- pixel_luma(copy->PixelAt(0, 0));
	CHECK(span > 120);
	uint32_t middle = copy->PixelAt(200, 150);
	CHECK((int)((middle >> 16) & 0xff) - (int)(middle & 0xff) < 24);

	// one that is fine already is left nearly alone
	Adjustments fine = auto_enhance(Pyramid(smooth_picture(400, 300)));
	CHECK(fabs(fine.exposure) < 0.3);
	CHECK(fine.whites < 0.6);
	CHECK(auto_enhance(Pyramid(solid(50, 50, 0xff808080))).IsNeutral());
	CHECK(auto_enhance(Pyramid(solid(50, 50, 0, true))).IsNeutral());
}


static void
test_distortion()
{
	RasterRef picture = smooth_picture(300, 200);
	for (int type = kDistortBulge; type <= kDistortPush; type++) {
		Distortion distortion;
		distortion.SetTo((distortion_type)type, 300, 200);
		if (type == kDistortPush) {
			CHECK(distortion.IsNeutral());
			CHECK(same(*distort_raster(*picture, distortion), *picture, 2));
			distortion.mesh->Push(150, 100, 30, 0, 40);
			// what was at 150 is now near 180
			double x, y;
			distortion.Map(180, 100, x, y);
			CHECK(fabs(x - 150) < 6 && fabs(y - 100) < 1);
			distortion.Map(20, 20, x, y);
			CHECK(x == 20 && y == 20);
		}
		if (type == kDistortPerspective) {
			CHECK(distortion.IsNeutral());
			distortion.corners[0][0] = 60;
			distortion.corners[1][0] = 240;
			distortion.Prepare();
			double x, y;
			CHECK(distortion.Map(60.001, 0.001, x, y));
			CHECK(fabs(x) < 0.1 && fabs(y) < 0.1);
			CHECK(distortion.Map(299.99, 199.99, x, y));
			CHECK(fabs(x - 300) < 0.1 && fabs(y - 200) < 0.1);
			CHECK(!distortion.Map(5, 5, x, y));
		}
		CHECK(!distortion.IsNeutral());
		MutableRasterRef result = distort_raster(*picture, distortion);
		CHECK(result != NULL && !same(*result, *picture, 1));
		CHECK(result->HasAlpha() == (type == kDistortPerspective));
		if (type == kDistortPerspective)
			CHECK((result->PixelAt(3, 3) >> 24) == 0);

		// what is seen while it is set up is what it becomes
		Pyramid pyramid(picture);
		RenderOptions options;
		options.distortion = &distortion;
		options.checker[0] = options.checker[1] = 0xff000000;
		MutableRasterRef shown = solid(300, 200, 0, true);
		render_view(pyramid, Viewport(), options, *shown, shown->Bounds());
		CHECK(difference(shown->PixelAt(150, 60),
			result->PixelAt(150, 60)) <= 3);
	}
}


static void
test_paths()
{
	// half covered pixels are half painted
	MutableRasterRef raster = solid(40, 40, 0xffffffff);
	PathFiller path;
	path.AddRect(10.5, 10, 20.5, 20);
	path.Fill(*raster, raster->Bounds(), 0xff000000);
	CHECK(raster->PixelAt(9, 15) == 0xffffffff);
	CHECK(difference(raster->PixelAt(10, 15), 0xff808080) <= 2);
	CHECK(raster->PixelAt(15, 15) == 0xff000000);
	CHECK(difference(raster->PixelAt(20, 15), 0xff808080) <= 2);
	CHECK(raster->PixelAt(21, 15) == 0xffffffff);
	CHECK(raster->PixelAt(15, 20) == 0xffffffff);

	// areas add up, wherever the shape is and however it is cut off
	const double places[][2] = { { 50, 50 }, { 3.3, 50.7 }, { 97.2, 4 },
		{ 0, 0 }, { 100, 100 }, { -6, 40 } };
	for (const double* place : places) {
		MutableRasterRef whole = solid(140, 140, 0xffffffff);
		path = PathFiller(1, 20, 20);
		path.AddEllipse(place[0], place[1], 10, 10);
		path.Fill(*whole, whole->Bounds(), 0xff000000);
		double sum = 0;
		for (int y = 0; y < 140; y++) {
			for (int x = 0; x < 140; x++)
				sum += 255 - (whole->PixelAt(x, y) & 0xff);
		}
		CHECK(fabs(sum / 255 - M_PI * 100) < 4);

		MutableRasterRef cut = solid(140, 140, 0xffffffff);
		path.AddEllipse(place[0], place[1], 10, 10);
		path.Fill(*cut, PixelRect(20, 20, 120, 120), 0xff000000);
		bool equal = true;
		for (int y = 0; y < 140; y++) {
			for (int x = 0; x < 140; x++) {
				bool inside = x >= 20 && x < 120 && y >= 20 && y < 120;
				equal &= difference(cut->PixelAt(x, y), inside
					? whole->PixelAt(x, y) : 0xffffffff) <= 1;
			}
		}
		CHECK(equal);
	}

	// overlapping strokes are one shape
	raster = solid(60, 60, 0xffffffff);
	PointF zigzag[] = { PointF(10, 30), PointF(50, 30), PointF(10, 30) };
	path = PathFiller();
	path.AddPolyline(zigzag, 3, 8);
	path.Fill(*raster, raster->Bounds(), 0x80000000);
	CHECK(difference(raster->PixelAt(30, 30), 0xff7f7f7f) <= 1);
	CHECK(difference(raster->PixelAt(10, 30), 0xff7f7f7f) <= 1);

	// a frame has a hole
	raster = solid(60, 60, 0xffffffff);
	path.AddFrame(10, 10, 50, 50, 5, 4);
	path.Fill(*raster, raster->Bounds(), 0xff000000);
	CHECK(raster->PixelAt(30, 30) == 0xffffffff);
	CHECK(raster->PixelAt(12, 30) == 0xff000000);

	// drawn on nothing the color is pure and the edge translucent
	raster = solid(40, 40, 0, true);
	path.AddEllipse(20, 20, 10, 10);
	path.Fill(*raster, raster->Bounds(), 0xffff0000);
	for (int x = 0; x < 40; x++) {
		uint32_t pixel = raster->PixelAt(x, 20);
		if ((pixel >> 24) > 8)
			CHECK((pixel & 0x00ffffff) == 0x00ff0000);
	}
}


class BoxOutliner : public TextOutliner {
public:
	virtual void AddText(PathFiller& path, const char* text, PointF baseline,
		double size)
	{
		path.AddRect(baseline.x, baseline.y - size * 0.7,
			baseline.x + TextWidth(text, size), baseline.y);
	}

	virtual double TextWidth(const char* text, double size)
	{
		return strlen(text) * size * 0.5;
	}

	virtual void GetHeight(double size, double& ascent, double& descent,
		double& leading)
	{
		ascent = size * 0.9;
		descent = size * 0.2;
		leading = 0;
	}
};


static void
test_annotations()
{
	BoxOutliner outliner;
	Annotation::SetOutliner(&outliner);
	AnnotationStyle style;
	style.strokeWidth = 6;

	std::vector<AnnotationRef> all;
	for (int type = kArrow; type <= kObscure; type++) {
		AnnotationRef item;
		if (type == kText)
			item.reset(new TextAnnotation(style, PointF(60, 50), "Hello\nyou"));
		else if (type == kCounter)
			item.reset(new CounterAnnotation(style, PointF(90, 80), 12));
		else {
			item.reset(Annotation::Create((annotation_type)type, style));
			CHECK(!item->IsUsable());
			item->SetEndPoints(PointF(60, 50), PointF(140, 110));
			for (int i = 0; i <= 10; i++)
				item->AddPoint(PointF(60 + i * 8, 50 + i * 6));
		}
		CHECK(item->IsUsable());
		all.push_back(item);
	}

	for (const AnnotationRef& item : all) {
		// nothing is painted beyond what it says are its bounds
		RasterRef base = pattern(200, 160);
		MutableRasterRef drawn = base->Clone();
		AnnotationTarget target = { *drawn, drawn->Bounds(), Viewport() };
		item->Draw(target);
		RectF bounds = item->Bounds();
		int changed = 0;
		int outside = 0;
		for (int y = 0; y < 160; y++) {
			for (int x = 0; x < 200; x++) {
				if (drawn->PixelAt(x, y) == base->PixelAt(x, y))
					continue;
				changed++;
				if (x + 1 < bounds.left || x > bounds.right
					|| y + 1 < bounds.top || y > bounds.bottom)
					outside++;
			}
		}
		if (changed < 50 || outside > 0) {
			printf("type %d: %d changed, %d outside\n", item->Type(), changed,
				outside);
		}
		CHECK(changed >= 50);
		CHECK(outside == 0);

		// a copy is on its own
		AnnotationRef copy(item->Clone());
		copy->MoveBy(1000, 1000);
		CHECK(item->Bounds().left == bounds.left);
		CHECK(fabs(copy->Bounds().left - bounds.left - 1000) < 0.01);
		CHECK(!copy->HitTest(PointF(100, 80), 4));

		// handles stay where they are put
		if (item->Type() != kText) {
			for (int i = 0; i < copy->CountHandles(); i++) {
				PointF at = copy->HandleAt(i);
				PointF to(at.x + (i == 1 || i == 2 ? 5 : -5),
					at.y + (i >= 2 ? 5 : -5));
				copy->MoveHandleTo(i, to);
				CHECK(fabs(copy->HandleAt(i).x - to.x) < 0.01);
				CHECK(fabs(copy->HandleAt(i).y - to.y) < 0.01);
			}
		} else {
			double before = copy->Style().fontSize;
			PointF at = copy->HandleAt(0);
			copy->MoveHandleTo(0, PointF(at.x + 40, at.y + 40));
			CHECK(copy->Style().fontSize > before);
			CHECK(fabs(copy->HandleAt(0).y - at.y - 40) < 1);
		}
	}

	// the middle of an empty rectangle belongs to what is under it
	CHECK(!all[kRectangle]->HitTest(PointF(100, 80), 3));
	CHECK(all[kRectangle]->HitTest(PointF(61, 80), 3));
	CHECK(!all[kEllipse]->HitTest(PointF(61, 51), 3));
	CHECK(all[kObscure]->HitTest(PointF(100, 80), 3));
	CHECK(all[kArrow]->HitTest(PointF(100, 80), 3));
	CHECK(!all[kArrow]->HitTest(PointF(130, 60), 3));
	CHECK(!TextAnnotation(style, PointF(), " \n ").IsUsable());
	Annotation::SetOutliner(NULL);
}


static void
test_document()
{
	Document document;
	CHECK(!document.HasImage() && !document.CanUndo()
		&& !document.IsModified());
	PyramidRef image(new Pyramid(pattern(100, 80)));
	document.SetTo(image);
	CHECK(document.Width() == 100 && !document.IsModified());
	CHECK(document.State().Flattened() == image->Base());

	DocumentState state = document.State();
	state.image.reset(new Pyramid(turn_raster(*image->Base(), kTurnRight)));
	document.Change(state, "Rotate");
	CHECK(document.Width() == 80 && document.IsModified());
	CHECK(document.UndoAction() == "Rotate");

	// a slider that moves is one step
	for (int i = 1; i <= 5; i++) {
		state = document.State();
		state.adjustments.exposure = i / 5.0f;
		document.Change(state, "Exposure", 7);
	}
	document.EndMerging();
	state.adjustments.exposure = 0.3f;
	document.Change(state, "Exposure", 7);
	document.Undo();
	CHECK(document.State().adjustments.exposure == 1);
	document.Undo();
	CHECK(document.State().adjustments.IsNeutral());
	CHECK(document.UndoAction() == "Rotate");
	CHECK(document.RedoAction() == "Exposure");
	document.Undo();
	CHECK(!document.CanUndo() && !document.IsModified());
	CHECK(document.State().image == image);
	document.Redo();
	document.MarkSaved();
	CHECK(!document.IsModified());
	document.Undo();
	CHECK(document.IsModified());

	state = document.State();
	state.annotations.push_back(AnnotationRef(Annotation::Create(kRectangle,
		AnnotationStyle())));
	state.annotations[0]->SetEndPoints(PointF(10, 10), PointF(50, 50));
	document.Change(state, "Rectangle");
	CHECK(!document.CanRedo());
	RasterRef flat = document.State().Flattened();
	CHECK(flat->PixelAt(11, 30) == AnnotationStyle().color);
	CHECK(image->Base()->PixelAt(11, 30) != AnnotationStyle().color);

	// memory for old steps is limited, but one step always goes back
	document.SetUndoLimit(100);
	for (int i = 0; i < 5; i++) {
		state = document.State();
		state.image.reset(new Pyramid(pattern(100, 80)));
		document.Change(state, "New");
	}
	document.Undo();
	CHECK(!document.CanUndo());

	// all effects do something, only where they should
	for (int type = kEffectBlur; type <= kEffectPush; type++) {
		Effect effect;
		PixelRect area(20, 20, 60, 60);
		effect.SetTo((effect_type)type, area, 100, 80);
		if (type == kEffectPush)
			effect.distortion.mesh->Push(50, 40, 10, 4, 20);
		if (type == kEffectPerspective) {
			effect.distortion.corners[0][0] = 20;
			effect.distortion.Prepare();
		}
		CHECK(!effect.IsNeutral());
		MutableRasterRef result = effect.Apply(*image->Base());
		CHECK(result != NULL && !same(*result, *image->Base(), 3));
		if (!effect.IsDistortion()) {
			CHECK(result->PixelAt(70, 70) == image->Base()->PixelAt(70, 70));
			effect.SetStrength(0);
			CHECK(effect.IsNeutral());
		}
	}
}


// Builds TIFF structures, in both byte orders.
struct TiffBuilder {
	std::vector<uint8_t>	data;
	bool					big;

	TiffBuilder(bool big)
		:
		big(big)
	{
		const char* order = big ? "MM" : "II";
		data.insert(data.end(), order, order + 2);
		Add16(42);
		Add32(8);
	}

	void Add16(uint32_t value)
	{
		data.push_back(big ? value >> 8 : value);
		data.push_back(big ? value : value >> 8);
	}

	void Add32(uint32_t value)
	{
		Add16(big ? value >> 16 : value & 0xffff);
		Add16(big ? value & 0xffff : value >> 16);
	}

	void Entry(uint16_t tag, uint16_t type, uint32_t count, uint32_t value)
	{
		Add16(tag);
		Add16(type);
		Add32(count);
		if (type == 3) {
			Add16(value);
			Add16(0);
		} else
			Add32(value);
	}
};


static std::vector<uint8_t>
tiff_sample(bool big, bool withPreview)
{
	TiffBuilder tiff(big);
	// directory at 8 with 4 or 6 entries, Exif at 200, values from 300
	int count = withPreview ? 6 : 4;
	tiff.Add16(count);
	tiff.Entry(0x010f, 2, 6, 300);
	tiff.Entry(0x0110, 2, 9, 310);
	tiff.Entry(0x0112, 3, 1, 6);
	if (withPreview) {
		tiff.Entry(0x0201, 4, 1, 400);
		tiff.Entry(0x0202, 4, 1, 200);
	}
	tiff.Entry(0x8769, 4, 1, 200);
	tiff.Add32(0);
	tiff.data.resize(200);
	tiff.Add16(4);
	tiff.Entry(0x829a, 5, 1, 320);
	tiff.Entry(0x829d, 5, 1, 328);
	tiff.Entry(0x8827, 3, 1, 400);
	tiff.Entry(0x9003, 2, 20, 340);
	tiff.data.resize(300);
	const char make[] = "Canon";
	tiff.data.insert(tiff.data.end(), make, make + 6);
	tiff.data.resize(310);
	const char model[] = "EOS R5  ";
	tiff.data.insert(tiff.data.end(), model, model + 9);
	tiff.data.resize(320);
	tiff.Add32(1);
	tiff.Add32(250);
	tiff.Add32(28);
	tiff.Add32(10);
	tiff.data.resize(340);
	const char date[] = "2026:12:24 18:30:00";
	tiff.data.insert(tiff.data.end(), date, date + 20);
	tiff.data.resize(400);
	const uint8_t jpeg[] = { 0xff, 0xd8, 0xff, 0xe0, 0, 4, 0, 0, 0xff, 0xc0,
		0, 17, 8, 0x0b, 0xb8, 0x0f, 0xa0, 3 };
	tiff.data.insert(tiff.data.end(), jpeg, jpeg + sizeof(jpeg));
	tiff.data.resize(620);
	return tiff.data;
}


typedef std::vector<uint8_t> Bytes;


// One box of a CR3 file; its content may be more boxes.
static Bytes
canon_box(const char* type, const Bytes& content)
{
	Bytes box;
	uint32_t size = 8 + (uint32_t)content.size();
	for (int shift = 24; shift >= 0; shift -= 8)
		box.push_back(size >> shift);
	box.insert(box.end(), type, type + 4);
	box.insert(box.end(), content.begin(), content.end());
	return box;
}


static Bytes
operator+(Bytes a, const Bytes& b)
{
	a.insert(a.end(), b.begin(), b.end());
	return a;
}


static Bytes
canon_sample()
{
	Bytes jpeg = { 0xff, 0xd8, 0xff, 0xe0, 0, 4, 0, 0, 0xff, 0xc0,
		0, 17, 8, 0x0b, 0xb8, 0x0f, 0xa0, 3 };
	jpeg.resize(200);

	Bytes kind = canon_box("ftyp", { 'c', 'r', 'x', ' ', 0, 0, 0, 1 });
	Bytes id = { 0x85, 0xc0, 0xb6, 0x87 };
	id.resize(16);
	Bytes tags = tiff_sample(false, false);
	auto movie = [&](uint32_t position) {
		Bytes sizes = { 0, 0, 0, 0, 0, 0, 0, 200, 0, 0, 0, 1 };
		sizes.resize(16);
		Bytes offsets = { 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0,
			(uint8_t)(position >> 24), (uint8_t)(position >> 16),
			(uint8_t)(position >> 8), (uint8_t)position };
		return canon_box("moov",
			canon_box("uuid", id + canon_box("CMT1", tags)
				+ canon_box("CMT2", tags))
			+ canon_box("trak", canon_box("mdia", canon_box("minf",
				canon_box("stbl", canon_box("stsz", sizes)
					+ canon_box("co64", offsets))))));
	};
	uint32_t position = (uint32_t)(kind.size() + movie(0).size()) + 8;
	return kind + movie(position) + canon_box("mdat", jpeg);
}


// An ORF file: the picture is in the notes of the maker, at 100.
static Bytes
olympus_sample(bool big, bool old)
{
	TiffBuilder tiff(big);
	tiff.data.resize(2);
	tiff.Add16(0x4f52);
	tiff.Add32(8);
	tiff.Add16(1);
	tiff.Entry(0x8769, 4, 1, 40);
	tiff.Add32(0);
	tiff.data.resize(40);
	tiff.Add16(1);
	tiff.Entry(0x927c, 7, 400, 100);
	tiff.data.resize(100);
	const char* maker = old ? "OLYMPUS\0" : "OM SYSTEM\0\0\0";
	tiff.data.insert(tiff.data.end(), maker, maker + (old ? 8 : 12));
	tiff.Add16(big ? 0x4d4d : 0x4949);
	tiff.Add16(old ? 3 : 4);
	tiff.Add16(1);
	tiff.Entry(0x2020, 13, 1, 50);
	tiff.data.resize(150);
	tiff.Add16(3);
	tiff.Entry(0x0100, 4, 1, 1);
	tiff.Entry(0x0101, 4, 1, 110);
	tiff.Entry(0x0102, 4, 1, 200);
	tiff.data.resize(210);
	const uint8_t jpeg[] = { 0xff, 0xd8, 0xff, 0xe0, 0, 4, 0, 0, 0xff, 0xc0,
		0, 17, 8, 0x09, 0x60, 0x0c, 0x80, 3 };
	tiff.data.insert(tiff.data.end(), jpeg, jpeg + sizeof(jpeg));
	tiff.data.resize(410);
	return tiff.data;
}


static void
check_sample(DataSource& source)
{
	PhotoInfo info;
	CHECK(read_photo_info(source, info));
	CHECK(info.make == "Canon" && info.model == "EOS R5");
	CHECK(info.orientation == 6);
	CHECK(fabs(info.exposureTime - 1 / 250.0) < 1e-6);
	CHECK(fabs(info.aperture - 2.8) < 1e-6);
	CHECK(info.iso == 400);
	CHECK(info.dateTaken == "2026:12:24 18:30:00");
}


static void
test_photo_info()
{
	for (int big = 0; big < 2; big++) {
		std::vector<uint8_t> tiff = tiff_sample(big, true);
		MemorySource source(tiff.data(), tiff.size());
		check_sample(source);
		PhotoInfo info;
		read_photo_info(source, info);
		CHECK(info.previewOffset == 400 && info.previewSize == 200);
		CHECK(info.previewWidth == 4000 && info.previewHeight == 3000);

		// into a JPEG file and out of it
		std::vector<uint8_t> jpeg = { 0xff, 0xd8, 0xff, 0xe0, 0, 4, 1, 2,
			0xff, 0xda, 0, 2 };
		std::vector<uint8_t> block = tiff_sample(big, false);
		CHECK(insert_exif_block(jpeg, block));
		MemorySource jpegSource(jpeg.data(), jpeg.size());
		check_sample(jpegSource);
		std::vector<uint8_t> found;
		CHECK(read_exif_block(jpegSource, found) && found == block);
		reset_exif_orientation(found);
		MemorySource upright(found.data(), found.size());
		PhotoInfo turned;
		CHECK(read_photo_info(upright, turned) && turned.orientation == 1);
		CHECK(turned.model == "EOS R5");

		// damaged files are harmless
		srand(4711);
		for (int i = 0; i < 20000; i++) {
			std::vector<uint8_t> bad = i % 2 == 0 ? tiff : jpeg;
			for (int j = rand() % 8; j >= 0; j--)
				bad[rand() % bad.size()] = rand();
			bad.resize(rand() % bad.size() + 1);
			MemorySource badSource(bad.data(), bad.size());
			PhotoInfo ignored;
			read_photo_info(badSource, ignored);
			if (read_exif_block(badSource, found))
				reset_exif_orientation(found);
		}
	}

	for (int kind = 0; kind < 4; kind++) {
		Bytes olympus = olympus_sample(kind % 2 != 0, kind / 2 != 0);
		MemorySource source(olympus.data(), olympus.size());
		PhotoInfo info;
		CHECK(read_photo_info(source, info));
		CHECK(info.previewOffset == 210 && info.previewSize == 200);
		CHECK(info.previewWidth == 3200 && info.previewHeight == 2400);
		for (int i = 0; i < 10000; i++) {
			Bytes bad = olympus;
			for (int j = rand() % 8; j >= 0; j--)
				bad[rand() % bad.size()] = rand();
			bad.resize(rand() % bad.size() + 1);
			MemorySource badSource(bad.data(), bad.size());
			PhotoInfo ignored;
			read_photo_info(badSource, ignored);
		}
	}

	std::vector<uint8_t> canon = canon_sample();
	MemorySource canonSource(canon.data(), canon.size());
	check_sample(canonSource);
	PhotoInfo canonInfo;
	read_photo_info(canonSource, canonInfo);
	CHECK(canonInfo.previewOffset == canon.size() - 200
		&& canonInfo.previewSize == 200);
	CHECK(canonInfo.previewWidth == 4000);
	for (int i = 0; i < 40000; i++) {
		std::vector<uint8_t> bad = canon;
		for (int j = rand() % 8; j >= 0; j--)
			bad[rand() % bad.size()] = rand();
		bad.resize(rand() % bad.size() + 1);
		MemorySource badSource(bad.data(), bad.size());
		PhotoInfo ignored;
		read_photo_info(badSource, ignored);
	}

	MemorySource nothing("", 0);
	PhotoInfo info;
	CHECK(!read_photo_info(nothing, info) && info.IsEmpty());
}


template<typename Function>
static void
measure(const char* what, const Function& function)
{
	function();
	auto start = std::chrono::steady_clock::now();
	const int rounds = 5;
	for (int i = 0; i < rounds; i++)
		function();
	double time = std::chrono::duration<double, std::milli>(
		std::chrono::steady_clock::now() - start).count() / rounds;
	printf("%-44s %8.2f ms\n", what, time);
}


static void
benchmark()
{
	RasterRef image = smooth_picture(6000, 4000);
	Pyramid pyramid(image);
	MutableRasterRef out = create_raster(2560, 1440, true);
	RenderOptions options;
	Viewport view;
	measure("pyramid of 24 megapixels", [&] { Pyramid other(image); });
	for (double scale : { 0.36, 1.0, 1.5, 4.0 }) {
		view.scale = scale;
		view.left = 100.3;
		view.top = 50.2;
		for (int quality = kRenderPixels; quality <= kRenderFine; quality++) {
			options.quality = (render_quality)quality;
			char name[64];
			snprintf(name, sizeof(name), "2560 x 1440 at %g, quality %d",
				scale, quality);
			measure(name, [&] {
				render_view(pyramid, view, options, *out, out->Bounds());
			});
		}
	}
	Distortion swirl;
	swirl.SetTo(kDistortSwirl, 6000, 4000);
	options.distortion = &swirl;
	view.scale = 0.36;
	measure("the same, distorted", [&] {
		render_view(pyramid, view, options, *out, out->Bounds());
	});
	measure("distort 24 megapixels", [&] { distort_raster(*image, swirl); });
	Adjustments change;
	change.exposure = 0.5;
	change.saturation = 0.3;
	measure("adjust 2560 x 1440", [&] {
		Adjuster(change).Apply(*out, out->Bounds());
	});
	measure("auto enhance", [&] { auto_enhance(pyramid); });
	MutableRasterRef copy = image->Clone();
	measure("blur 24 megapixels by 20", [&] {
		blur_area(*copy, copy->Bounds(), 20);
	});
	measure("sharpen 24 megapixels", [&] {
		sharpen_area(*copy, copy->Bounds(), 0.5, 2);
	});
	measure("turn 24 megapixels", [&] { turn_raster(*image, kTurnRight); });
}


int
main(int argc, char** argv)
{
	if (argc > 1 && strcmp(argv[1], "--benchmark") == 0) {
		benchmark();
		return 0;
	}
	test_parallel();
	test_pixels();
	test_geometry();
	test_render();
	test_filters();
	test_adjustments();
	test_distortion();
	test_paths();
	test_annotations();
	test_document();
	test_photo_info();
	printf("%d checks, %d failed\n", sChecks, sFailures);
	return sFailures == 0 ? 0 : 1;
}
