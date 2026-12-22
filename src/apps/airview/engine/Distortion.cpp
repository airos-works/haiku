/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Distortion.h"

#include <math.h>
#include <string.h>

#include <algorithm>


// #pragma mark - PushMesh


PushMesh::PushMesh(int width, int height)
	:
	fCell(std::max(4.0, std::max(width, height) / 160.0)),
	fPushed(false)
{
	fColumns = (int)ceil(width / fCell) + 2;
	fRows = (int)ceil(height / fCell) + 2;
	Offset none = { 0, 0 };
	fOffsets.assign((size_t)fColumns * fRows, none);
}


void
PushMesh::OffsetAt(double x, double y, double& dx, double& dy) const
{
	x = std::min(std::max(x / fCell, 0.0), fColumns - 1.001);
	y = std::min(std::max(y / fCell, 0.0), fRows - 1.001);
	int column = (int)x;
	int row = (int)y;
	double fx = x - column;
	double fy = y - row;
	const Offset* top = &fOffsets[(size_t)row * fColumns + column];
	const Offset* bottom = top + fColumns;
	dx = (top[0].x * (1 - fx) + top[1].x * fx) * (1 - fy)
		+ (bottom[0].x * (1 - fx) + bottom[1].x * fx) * fy;
	dy = (top[0].y * (1 - fx) + top[1].y * fx) * (1 - fy)
		+ (bottom[0].y * (1 - fx) + bottom[1].y * fx) * fy;
}


void
PushMesh::Push(double x, double y, double dx, double dy, double radius)
{
	if (radius <= 0 || (dx == 0 && dy == 0))
		return;
	// A longer step than this would fold the image over itself.
	double length = sqrt(dx * dx + dy * dy);
	int steps = (int)ceil(length / (radius * 0.25));
	if (steps > 1) {
		steps = std::min(steps, 64);
		for (int i = 0; i < steps; i++) {
			Push(x + dx * i / steps, y + dy * i / steps, dx / steps,
				dy / steps, radius);
		}
		return;
	}

	// what is under the brush at the end of the step came along with it
	x += dx;
	y += dy;
	int left = std::max(0, (int)floor((x - radius) / fCell));
	int right = std::min(fColumns - 1, (int)ceil((x + radius) / fCell));
	int top = std::max(0, (int)floor((y - radius) / fCell));
	int bottom = std::min(fRows - 1, (int)ceil((y + radius) / fCell));
	if (left > right || top > bottom)
		return;

	std::vector<Offset> pushed;
	pushed.reserve((size_t)(right - left + 1) * (bottom - top + 1));
	for (int row = top; row <= bottom; row++) {
		for (int column = left; column <= right; column++) {
			double nodeX = column * fCell;
			double nodeY = row * fCell;
			double distance = sqrt((nodeX - x) * (nodeX - x)
				+ (nodeY - y) * (nodeY - y)) / radius;
			Offset offset = fOffsets[(size_t)row * fColumns + column];
			if (distance < 1) {
				double weight = 1 - distance * distance;
				weight *= weight;
				double fromX = nodeX - dx * weight;
				double fromY = nodeY - dy * weight;
				double oldX;
				double oldY;
				OffsetAt(fromX, fromY, oldX, oldY);
				offset.x = fromX + oldX - nodeX;
				offset.y = fromY + oldY - nodeY;
			}
			pushed.push_back(offset);
		}
	}
	size_t index = 0;
	for (int row = top; row <= bottom; row++) {
		for (int column = left; column <= right; column++)
			fOffsets[(size_t)row * fColumns + column] = pushed[index++];
	}
	fPushed = true;
}


// #pragma mark - Distortion


Distortion::Distortion()
	:
	type(kDistortNone),
	width(0),
	height(0),
	centerX(0),
	centerY(0),
	radius(1),
	amount(0),
	wavelength(1)
{
	memset(corners, 0, sizeof(corners));
	memset(fInverse, 0, sizeof(fInverse));
}


void
Distortion::SetTo(distortion_type newType, int newWidth, int newHeight)
{
	type = newType;
	width = newWidth;
	height = newHeight;
	centerX = width / 2.0;
	centerY = height / 2.0;
	radius = std::max(1.0, std::min(width, height) * 0.4);
	amount = type == kDistortNone || type == kDistortPerspective ? 0 : 0.5;
	wavelength = std::max(4.0, std::min(width, height) / 8.0);
	corners[0][0] = corners[3][0] = 0;
	corners[0][1] = corners[1][1] = 0;
	corners[1][0] = corners[2][0] = width;
	corners[2][1] = corners[3][1] = height;
	mesh.reset();
	if (type == kDistortPush) {
		mesh.reset(new PushMesh(width, height));
		radius = std::max(8.0, std::min(width, height) * 0.12);
	}
	Prepare();
}


bool
Distortion::IsNeutral() const
{
	switch (type) {
		case kDistortNone:
			return true;
		case kDistortPush:
			return mesh == NULL || mesh->IsEmpty();
		case kDistortPerspective:
			return corners[0][0] == 0 && corners[0][1] == 0
				&& corners[1][0] == width && corners[1][1] == 0
				&& corners[2][0] == width && corners[2][1] == height
				&& corners[3][0] == 0 && corners[3][1] == height;
		default:
			return amount == 0;
	}
}


void
Distortion::Prepare()
{
	if (type != kDistortPerspective)
		return;

	// The projection of the unit square to the four corners (Heckbert), and
	// then its inverse.
	double x0 = corners[0][0], y0 = corners[0][1];
	double x1 = corners[1][0], y1 = corners[1][1];
	double x2 = corners[2][0], y2 = corners[2][1];
	double x3 = corners[3][0], y3 = corners[3][1];
	double dx1 = x1 - x2, dy1 = y1 - y2;
	double dx2 = x3 - x2, dy2 = y3 - y2;
	double sx = x0 - x1 + x2 - x3, sy = y0 - y1 + y2 - y3;
	double det = dx1 * dy2 - dx2 * dy1;
	double g = 0;
	double h = 0;
	if (fabs(det) > 1e-9) {
		g = (sx * dy2 - dx2 * sy) / det;
		h = (dx1 * sy - sx * dy1) / det;
	}
	double m[9] = {
		x1 - x0 + g * x1, x3 - x0 + h * x3, x0,
		y1 - y0 + g * y1, y3 - y0 + h * y3, y0,
		g, h, 1
	};
	fInverse[0] = m[4] * m[8] - m[5] * m[7];
	fInverse[1] = m[2] * m[7] - m[1] * m[8];
	fInverse[2] = m[1] * m[5] - m[2] * m[4];
	fInverse[3] = m[5] * m[6] - m[3] * m[8];
	fInverse[4] = m[0] * m[8] - m[2] * m[6];
	fInverse[5] = m[2] * m[3] - m[0] * m[5];
	fInverse[6] = m[3] * m[7] - m[4] * m[6];
	fInverse[7] = m[1] * m[6] - m[0] * m[7];
	fInverse[8] = m[0] * m[4] - m[1] * m[3];
}


bool
Distortion::Map(double x, double y, double& sourceX, double& sourceY) const
{
	sourceX = x;
	sourceY = y;
	double dx = x - centerX;
	double dy = y - centerY;

	switch (type) {
		case kDistortNone:
			break;

		case kDistortBulge:
		{
			double distance = sqrt(dx * dx + dy * dy) / radius;
			if (distance >= 1)
				break;
			double factor = 1 - amount * 0.9 * (1 - distance) * (1 - distance);
			sourceX = centerX + dx * factor;
			sourceY = centerY + dy * factor;
			break;
		}

		case kDistortSwirl:
		{
			double distance = sqrt(dx * dx + dy * dy) / radius;
			if (distance >= 1)
				break;
			double angle = -amount * 2 * M_PI * (1 - distance)
				* (1 - distance);
			double c = cos(angle);
			double s = sin(angle);
			sourceX = centerX + dx * c - dy * s;
			sourceY = centerY + dx * s + dy * c;
			break;
		}

		case kDistortRipple:
		{
			double distance = sqrt(dx * dx + dy * dy);
			if (distance >= radius || distance == 0)
				break;
			double fade = 1 - distance / radius;
			double shift = amount * wavelength / 7
				* sin(2 * M_PI * distance / wavelength) * fade;
			sourceX = x + dx / distance * shift;
			sourceY = y + dy / distance * shift;
			break;
		}

		case kDistortWave:
			sourceX = x + amount * wavelength / 5
				* sin(2 * M_PI * y / wavelength);
			sourceY = y + amount * wavelength / 5
				* sin(2 * M_PI * x / wavelength);
			break;

		case kDistortLens:
		{
			// Always reads inside of the image, so that no edge is empty.
			double corner = (width * (double)width + height * (double)height)
				/ 4;
			dx = x - width / 2.0;
			dy = y - height / 2.0;
			double square = (dx * dx + dy * dy) / corner;
			double factor = amount > 0 ? (1 + amount * square) / (1 + amount)
				: 1 + amount * 0.32 * square;
			sourceX = width / 2.0 + dx * factor;
			sourceY = height / 2.0 + dy * factor;
			break;
		}

		case kDistortPerspective:
		{
			double w = fInverse[6] * x + fInverse[7] * y + fInverse[8];
			if (fabs(w) < 1e-12)
				return false;
			double u = (fInverse[0] * x + fInverse[1] * y + fInverse[2]) / w;
			double v = (fInverse[3] * x + fInverse[4] * y + fInverse[5]) / w;
			sourceX = u * width;
			sourceY = v * height;
			return u >= 0 && u <= 1 && v >= 0 && v <= 1;
		}

		case kDistortPush:
		{
			double offsetX;
			double offsetY;
			mesh->OffsetAt(x, y, offsetX, offsetY);
			sourceX = x + offsetX;
			sourceY = y + offsetY;
			break;
		}
	}
	return true;
}
