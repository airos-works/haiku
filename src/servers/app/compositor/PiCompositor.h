/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef PI_COMPOSITOR_H
#define PI_COMPOSITOR_H

#include <GraphicsDefs.h>
#include <OS.h>
#include <Region.h>


// Single-threaded. The compositor looper owns the EGL context and the
// presentation target. Other threads (e.g. synchronous captures) use CPU.
class PiCompositor {
public:
	PiCompositor();
	~PiCompositor();
	PiCompositor(const PiCompositor&) = delete;
	PiCompositor& operator=(const PiCompositor&) = delete;

	bool Init();
	bool Begin(int32 width, int32 height, uint32 generation);
	bool Fill(const BRegion& region, rgb_color color);
	bool Surface(area_id key, BRect frame, const void* pixels, uint32 stride,
		uint64 revision, uint64 base, BRect changes, BRect crop = BRect());
	uint64 Uploaded() const;
	bool Window(const BRegion& region, uint8 alpha, bool perPixel = false);
	bool Corner(const BRegion& region, uint8 alpha, BRect frame, int32 flip,
		const uint8* coverage);
	bool Shadow(const BRegion& region, const uint8* profile, const BRect* boxes,
		size_t count, uint8 alpha, rgb_color color, bool glow);
	bool Finish();
	bool Present(const BRegion& damage, uint32 generation, uint32 pitch,
		void* testBuffer = NULL);
	bool Failed() const;
	bool Pending() const;
	bool CompletedLate(BRegion& damage);
	void Trim();

private:
	struct Context;
	Context* fContext;
};

#endif
