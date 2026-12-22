/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Render.h"

#include <math.h>
#include <string.h>

#include <algorithm>

#include "Filters.h"
#include "Parallel.h"


namespace {


// four channels at once; the compiler turns it into SSE or NEON
typedef float float4 __attribute__((vector_size(16)));


inline float4
load_pixel(uint32_t pixel)
{
	float4 value = { (float)(pixel & 0xff), (float)((pixel >> 8) & 0xff),
		(float)((pixel >> 16) & 0xff), (float)(pixel >> 24) };
	return value;
}


inline uint32_t
store_pixel(const float4& value, bool premultiplied)
{
	int alpha = clamp_byte((int)(value[3] + 0.5f));
	int limit = premultiplied ? alpha : 255;
		// the filter rings a little: no color is more than its alpha
	int blue = std::min(clamp_byte((int)(value[0] + 0.5f)), limit);
	int green = std::min(clamp_byte((int)(value[1] + 0.5f)), limit);
	int red = std::min(clamp_byte((int)(value[2] + 0.5f)), limit);
	return make_pixel(red, green, blue, alpha);
}


// Catmull-Rom when it enlarges, a little softer (Mitchell) when it reduces
inline double
cubic(double x, double b, double c)
{
	x = fabs(x);
	if (x < 1) {
		return ((12 - 9 * b - 6 * c) * x * x * x
			+ (-18 + 12 * b + 6 * c) * x * x + (6 - 2 * b)) / 6;
	}
	if (x < 2) {
		return ((-b - 6 * c) * x * x * x + (6 * b + 30 * c) * x * x
			+ (-12 * b - 48 * c) * x + (8 * b + 24 * c)) / 6;
	}
	return 0;
}


// For every output position the source positions it is mixed from
struct FilterTable {
	std::vector<int>	first;
	std::vector<float>	weights;
	int					taps;

	void SetTo(double start, double step, int from, int count, int size)
	{
		double stretch = std::max(1.0, step);
		double support = 2 * stretch;
		double b = step > 1.01 ? 1 / 3.0 : 0;
		double c = step > 1.01 ? 1 / 3.0 : 0.5;
		taps = (int)ceil(support * 2) + 1;
		first.resize(count);
		weights.resize((size_t)count * taps);
		for (int i = 0; i < count; i++) {
			double center = start + (from + i + 0.5) * step - 0.5;
			int begin = (int)ceil(center - support);
			float* out = &weights[(size_t)i * taps];
			double sum = 0;
			for (int t = 0; t < taps; t++) {
				double weight = cubic((begin + t - center) / stretch, b, c);
				out[t] = weight;
				sum += weight;
			}
			for (int t = 0; t < taps; t++)
				out[t] /= sum;
			// Positions beyond the edge read the edge: move their weights.
			int last = begin + taps - 1;
			if (begin < 0 || last >= size) {
				int newBegin = std::max(0, std::min(begin, size - taps));
				std::vector<float> moved(taps, 0.0f);
				for (int t = 0; t < taps; t++) {
					int position = std::min(std::max(begin + t, 0), size - 1);
					int slot = std::min(std::max(position - newBegin, 0),
						taps - 1);
					moved[slot] += out[t];
				}
				std::copy(moved.begin(), moved.end(), out);
				begin = newBegin;
			}
			first[i] = begin;
		}
	}
};


// Fills the target area. Output position (x, y) shows the source around
// startX + (x + 0.5) * stepX.
void
resample(const Raster& from, double startX, double stepX, double startY,
	double stepY, Raster& to, const PixelRect& area)
{
	FilterTable columns;
	FilterTable rows;
	columns.SetTo(startX, stepX, area.left, area.Width(), from.Width());
	rows.SetTo(startY, stepY, area.top, area.Height(), from.Height());
	const int width = area.Width();
	const bool alpha = from.HasAlpha();
	const uint32_t opaque = alpha ? 0 : 0xff000000;

	parallel_for(area.Height(), 24, [&](int firstRow, int lastRow) {
		int sourceTop = rows.first[firstRow];
		int sourceBottom = std::min(from.Height(),
			rows.first[lastRow - 1] + rows.taps);
		std::vector<float4> lines((size_t)width * (sourceBottom - sourceTop));
		for (int y = sourceTop; y < sourceBottom; y++) {
			const uint32_t* in = from.Row(y);
			float4* out = &lines[(size_t)(y - sourceTop) * width];
			const int taps = std::min(columns.taps, from.Width());
			for (int x = 0; x < width; x++) {
				const float* weights
					= &columns.weights[(size_t)x * columns.taps];
				const uint32_t* source = in + columns.first[x];
				float4 sum = { 0, 0, 0, 0 };
				for (int t = 0; t < taps; t++)
					sum += load_pixel(source[t] | opaque) * weights[t];
				out[x] = sum;
			}
		}

		std::vector<float4> total(width);
		for (int row = firstRow; row < lastRow; row++) {
			const float* weights = &rows.weights[(size_t)row * rows.taps];
			const float4 zero = { 0, 0, 0, 0 };
			std::fill(total.begin(), total.end(), zero);
			for (int t = 0; t < rows.taps; t++) {
				int y = rows.first[row] + t;
				if (weights[t] == 0 || y >= sourceBottom)
					continue;
				const float4* in = &lines[(size_t)(y - sourceTop) * width];
				const float weight = weights[t];
				for (int x = 0; x < width; x++)
					total[x] += in[x] * weight;
			}
			uint32_t* out = to.Row(area.top + row) + area.left;
			for (int x = 0; x < width; x++)
				out[x] = store_pixel(total[x], alpha);
		}
	});
}


// Interpolates one source row for every output column.
inline void
stretch_row(const uint32_t* in, const std::vector<int>& index,
	const std::vector<uint16_t>& fraction, int last, uint32_t opaque,
	uint32_t* out, int width)
{
	for (int x = 0; x < width; x++) {
		int at = index[x];
		uint32_t left = in[at] | opaque;
		uint32_t right = in[at < last ? at + 1 : at] | opaque;
		out[x] = mix_pixels(left, right, fraction[x]);
	}
}


void
render_fast(const Raster& from, double startX, double startY, double step,
	bool smooth, Raster& to, const PixelRect& area)
{
	const int width = area.Width();
	const uint32_t opaque = from.HasAlpha() ? 0 : 0xff000000;
	const double half = smooth ? 0.5 : 0;

	std::vector<int> index(width);
	std::vector<uint16_t> fraction(width, 0);
	bool direct = true;
		// one to one: rows are copied
	for (int x = 0; x < width; x++) {
		double position = startX + (area.left + x + 0.5) * step - half;
		position = std::max(0.0, std::min(position, from.Width() - 1.0));
		index[x] = (int)position;
		if (smooth) {
			int part = (int)((position - index[x]) * 256 + 0.5);
			if (part == 256) {
				index[x]++;
				part = 0;
			}
			fraction[x] = part;
		}
		if (fraction[x] != 0 || index[x] != index[0] + x)
			direct = false;
	}

	parallel_for(area.Height(), 16, [&](int first, int last) {
		std::vector<uint32_t> buffers[2];
		int cached[2] = { -1, -1 };
		buffers[0].resize(width);
		buffers[1].resize(width);

		for (int row = first; row < last; row++) {
			uint32_t* out = to.Row(area.top + row) + area.left;
			double position = startY + (area.top + row + 0.5) * step - half;
			position = std::max(0.0, std::min(position, from.Height() - 1.0));
			int y = (int)position;
			int part = smooth ? (int)((position - y) * 256 + 0.5) : 0;
			if (part == 256) {
				y++;
				part = 0;
			}

			const uint32_t* lines[2];
			for (int i = 0; i < (part != 0 ? 2 : 1); i++) {
				int line = std::min(y + i, from.Height() - 1);
				int slot = line & 1;
				if (cached[slot] != line) {
					const uint32_t* in = from.Row(line);
					uint32_t* buffer = buffers[slot].data();
					if (direct) {
						in += index[0];
						for (int x = 0; x < width; x++)
							buffer[x] = in[x] | opaque;
					} else if (smooth) {
						stretch_row(in, index, fraction, from.Width() - 1,
							opaque, buffer, width);
					} else {
						for (int x = 0; x < width; x++)
							buffer[x] = in[index[x]] | opaque;
					}
					cached[slot] = line;
				}
				lines[i] = buffers[slot].data();
			}

			if (part == 0)
				memcpy(out, lines[0], (size_t)width * 4);
			else {
				const uint32_t* a = lines[0];
				const uint32_t* b = lines[1];
				for (int x = 0; x < width; x++)
					out[x] = mix_pixels(a[x], b[x], part);
			}
		}
	});
}


// The source at a position between its pixels, whose centers are at .5
inline uint32_t
sample(const Raster& from, double x, double y, uint32_t opaque)
{
	x = std::max(0.0, std::min(x - 0.5, from.Width() - 1.0));
	y = std::max(0.0, std::min(y - 0.5, from.Height() - 1.0));
	int column = (int)x;
	int row = (int)y;
	uint32_t fractionX = (uint32_t)((x - column) * 256);
	uint32_t fractionY = (uint32_t)((y - row) * 256);
	int next = column + 1 < from.Width() ? 1 : 0;
	const uint32_t* top = from.Row(row) + column;
	const uint32_t* bottom = row + 1 < from.Height() ? top + from.Stride()
		: top;
	return mix_pixels(mix_pixels(top[0], top[next], fractionX),
		mix_pixels(bottom[0], bottom[next], fractionX), fractionY) | opaque;
}


const int kMapCell = 8;


// Where a cell of the output comes from: the corners are computed, and what
// is between them interpolated.
struct MapNode {
	float		x;
	float		y;
	bool		inside;
};


void
render_distorted(const Pyramid& image, const Viewport& view,
	const Distortion& distortion, int levelIndex, Raster& to,
	const PixelRect& area)
{
	const Raster& from = image.Level(levelIndex);
	const uint32_t opaque = from.HasAlpha() ? 0 : 0xff000000;
	const double levelScale = 1.0 / (1 << levelIndex);
	const int columns = area.Width() / kMapCell + 2;

	auto node = [&](double x, double y) {
		double sourceX;
		double sourceY;
		MapNode result;
		result.inside = distortion.Map(view.ToImageX(x), view.ToImageY(y),
			sourceX, sourceY);
		result.x = sourceX * levelScale;
		result.y = sourceY * levelScale;
		return result;
	};

	parallel_for((area.Height() + kMapCell - 1) / kMapCell, 1,
			[&](int first, int last) {
		std::vector<MapNode> upper(columns);
		std::vector<MapNode> lower(columns);
		for (int cellRow = first; cellRow < last; cellRow++) {
			double top = area.top + cellRow * kMapCell + 0.5;
			for (int i = 0; i < columns; i++) {
				double x = area.left + i * kMapCell + 0.5;
				if (cellRow == first)
					upper[i] = node(x, top);
				lower[i] = node(x, top + kMapCell);
			}
			int bottom = std::min(area.bottom,
				area.top + (cellRow + 1) * kMapCell);
			for (int y = area.top + cellRow * kMapCell; y < bottom; y++) {
				uint32_t* out = to.Row(y);
				float fy = (y + 0.5f - (float)top) / kMapCell;
				for (int i = 0; i + 1 < columns; i++) {
					int begin = area.left + i * kMapCell;
					int end = std::min(area.right, begin + kMapCell);
					bool whole = upper[i].inside && upper[i + 1].inside
						&& lower[i].inside && lower[i + 1].inside;
					if (!whole) {
						for (int x = begin; x < end; x++) {
							MapNode exact = node(x + 0.5, y + 0.5);
							out[x] = exact.inside ? sample(from, exact.x,
								exact.y, opaque) : 0;
						}
						continue;
					}
					float x0 = upper[i].x
						+ (lower[i].x - upper[i].x) * fy;
					float y0 = upper[i].y
						+ (lower[i].y - upper[i].y) * fy;
					float dx = (upper[i + 1].x
						+ (lower[i + 1].x - upper[i + 1].x) * fy - x0)
							/ kMapCell;
					float dy = (upper[i + 1].y
						+ (lower[i + 1].y - upper[i + 1].y) * fy - y0)
							/ kMapCell;
					for (int x = begin; x < end; x++) {
						out[x] = sample(from, x0, y0, opaque);
						x0 += dx;
						y0 += dy;
					}
				}
			}
			upper.swap(lower);
		}
	});
}


void
fill_rect(Raster& output, const PixelRect& rect, uint32_t pixel)
{
	for (int y = rect.top; y < rect.bottom; y++) {
		uint32_t* row = output.Row(y);
		std::fill(row + rect.left, row + rect.right, pixel);
	}
}


}	// namespace


// #pragma mark -


PixelRect
Viewport::ImageFrame(int width, int height) const
{
	PixelRect frame((int)floor(FromImageX(0) + 0.5),
		(int)floor(FromImageY(0) + 0.5),
		(int)floor(FromImageX(width) + 0.5),
		(int)floor(FromImageY(height) + 0.5));
	frame.right = std::max(frame.right, frame.left + 1);
	frame.bottom = std::max(frame.bottom, frame.top + 1);
	return frame;
}


RenderOptions::RenderOptions()
	:
	quality(kRenderFast),
	matte(0xff404040),
	checkerSize(8),
	distortion(NULL),
	adjuster(NULL)
{
	checker[0] = 0xffffffff;
	checker[1] = 0xffd8d8d8;
}


static MutableRasterRef
premultiplied_copy(const Raster& from)
{
	MutableRasterRef copy = create_raster(from.Width(), from.Height(), true);
	if (copy == NULL)
		return copy;
	parallel_for(from.Height(), 32, [&](int first, int last) {
		for (int y = first; y < last; y++) {
			for (int x = 0; x < from.Width(); x++)
				copy->Row(y)[x] = premultiply(from.Row(y)[x]);
		}
	});
	return copy;
}


static void
unpremultiply_all(Raster& raster)
{
	parallel_for(raster.Height(), 32, [&](int first, int last) {
		for (int y = first; y < last; y++) {
			uint32_t* row = raster.Row(y);
			for (int x = 0; x < raster.Width(); x++)
				row[x] = unpremultiply(row[x]);
		}
	});
}


static void
premultiply_all(Raster& raster)
{
	parallel_for(raster.Height(), 32, [&](int first, int last) {
		for (int y = first; y < last; y++) {
			uint32_t* row = raster.Row(y);
			for (int x = 0; x < raster.Width(); x++)
				row[x] = premultiply(row[x]);
		}
	});
}


void
render_view(const Pyramid& image, const Viewport& view,
	const RenderOptions& options, Raster& output, const PixelRect& clip)
{
	PixelRect visible = clip.Intersect(output.Bounds());
	if (visible.IsEmpty() || !image.IsValid())
		return;
	PixelRect frame = view.ImageFrame(image.Width(), image.Height());
	PixelRect area = frame.Intersect(visible);
	if (area.IsEmpty()) {
		fill_rect(output, visible, options.matte);
		return;
	}

	fill_rect(output, PixelRect(visible.left, visible.top, visible.right,
		area.top), options.matte);
	fill_rect(output, PixelRect(visible.left, area.bottom, visible.right,
		visible.bottom), options.matte);
	fill_rect(output, PixelRect(visible.left, area.top, area.left,
		area.bottom), options.matte);
	fill_rect(output, PixelRect(area.right, area.top, visible.right,
		area.bottom), options.matte);

	bool translucent = image.HasAlpha();
	int level = image.LevelFor(view.scale);
	if (options.distortion != NULL && !options.distortion->IsNeutral()) {
		render_distorted(image, view, *options.distortion, level, output,
			area);
		translucent |= options.distortion->LeavesGaps();
	} else {
		bool smooth = options.quality != kRenderPixels || view.scale < 1;
		// at whole scales nothing needs a filter
		bool exact = fabs(view.scale * (1 << level) - 1) < 1e-9
			&& view.left * view.scale == floor(view.left * view.scale)
			&& view.top * view.scale == floor(view.top * view.scale);
		if (options.quality == kRenderFine && !exact) {
			// The level above has the detail that the filter needs.
			if (level > 0)
				level--;
			double scale = 1.0 / (1 << level);
			resample(image.Level(level), view.left * scale,
				scale / view.scale, view.top * scale, scale / view.scale,
				output, area);
		} else {
			double scale = 1.0 / (1 << level);
			render_fast(image.Level(level), view.left * scale,
				view.top * scale, scale / view.scale, smooth, output, area);
		}
	}

	if (options.filter != NULL || options.adjuster != NULL) {
		// The part of the output with the image, as straight colors
		Raster part(area.Width(), area.Height(), output.Stride(),
			output.Row(area.top) + area.left, translucent,
			std::shared_ptr<void>());
		if (translucent)
			unpremultiply_all(part);
		if (options.filter != NULL)
			options.filter(part, area);
		if (options.adjuster != NULL)
			options.adjuster->Apply(part, part.Bounds());
		if (translucent)
			premultiply_all(part);
	}

	if (translucent) {
		const int size = std::max(1, options.checkerSize);
		parallel_for(area.Height(), 32, [&](int first, int last) {
			for (int y = area.top + first; y < area.top + last; y++) {
				uint32_t* row = output.Row(y);
				int line = (y - frame.top) / size;
				for (int x = area.left; x < area.right; x++) {
					if ((row[x] >> 24) == 255)
						continue;
					int square = (line + (x - frame.left) / size) & 1;
					row[x] = over_premultiplied(row[x],
						options.checker[square]);
				}
			}
		});
	}
}


MutableRasterRef
resize_raster(const Raster& from, int width, int height)
{
	MutableRasterRef result = create_raster(width, height, from.HasAlpha());
	if (result == NULL)
		return result;
	MutableRasterRef copy;
	const Raster* source = &from;
	if (from.HasAlpha()) {
		copy = premultiplied_copy(from);
		if (copy == NULL)
			return copy;
		source = copy.get();
	}
	resample(*source, 0, (double)from.Width() / width, 0,
		(double)from.Height() / height, *result, result->Bounds());
	if (from.HasAlpha())
		unpremultiply_all(*result);
	return result;
}


MutableRasterRef
distort_raster(const Raster& from, const Distortion& distortion)
{
	bool alpha = from.HasAlpha() || distortion.LeavesGaps();
	MutableRasterRef result = create_raster(from.Width(), from.Height(),
		alpha);
	if (result == NULL)
		return result;
	// The pyramid of a wrapper that belongs to the caller
	RasterRef source(&from, [](const Raster*) {});
	Pyramid pyramid(source);
	if (!pyramid.IsValid())
		return MutableRasterRef();
	render_distorted(pyramid, Viewport(), distortion, 0, *result,
		result->Bounds());
	if (alpha)
		unpremultiply_all(*result);
	return result;
}
