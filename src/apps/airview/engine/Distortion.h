/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef DISTORTION_H
#define DISTORTION_H


#include <memory>
#include <vector>


enum distortion_type {
	kDistortNone = 0,
	kDistortBulge,			// enlarges the middle, or pinches it
	kDistortSwirl,
	kDistortRipple,			// rings around the center
	kDistortWave,
	kDistortLens,			// barrel or pincushion, over the whole image
	kDistortPerspective,	// pulls the four corners
	kDistortPush,			// pushed around with a brush
};


// Where the pixels of a pushed image come from, as offsets at the nodes of a
// grid over the image.
class PushMesh {
public:
								PushMesh(int width, int height);

			void				Push(double x, double y, double dx, double dy,
									double radius);
									// moves what is within the radius around
									// a point, less towards the edge
			void				OffsetAt(double x, double y, double& dx,
									double& dy) const;
			bool				IsEmpty() const { return !fPushed; }

private:
	struct Offset {
		float x;
		float y;
	};

			int					fColumns;
			int					fRows;
			double				fCell;
			bool				fPushed;
			std::vector<Offset>	fOffsets;
};


// A distortion, in the coordinates of the image. It is described backwards:
// Map() tells where in the original the content of a point comes from.
struct Distortion {
	distortion_type		type;
	int					width;
	int					height;
		// of the image
	double				centerX;
	double				centerY;
	double				radius;
	double				amount;
		// -1 to 1
	double				wavelength;
	double				corners[4][2];
		// left top, right top, right bottom, left bottom
	std::shared_ptr<PushMesh> mesh;

						Distortion();

	void				SetTo(distortion_type type, int width, int height);
							// with settings that show what it does
	bool				IsNeutral() const;
	void				Prepare();
							// after a change of the corners
	bool				Map(double x, double y, double& sourceX,
							double& sourceY) const;
							// false: there is nothing at that point
	bool				LeavesGaps() const
							{ return type == kDistortPerspective; }

	double				fInverse[9];
		// from the pulled corners to the image
};


#endif	// DISTORTION_H
