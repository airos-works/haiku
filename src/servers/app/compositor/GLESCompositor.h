/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef GLES_COMPOSITOR_H
#define GLES_COMPOSITOR_H

#include <GraphicsDefs.h>
#include <OS.h>
#include <Region.h>

#include "ColorTransform.h"


// Single-threaded. The compositor looper owns the EGL context and the
// presentation target. Other threads (e.g. synchronous captures) use CPU.
class GLESCompositor {
public:
	GLESCompositor();
	~GLESCompositor();
	GLESCompositor(const GLESCompositor&) = delete;
	GLESCompositor& operator=(const GLESCompositor&) = delete;

	bool Init(bool buffered = false);
	bool Buffered() const;
	bool SupportsReadback() const;
	uint64 ResidentBytes() const;
	enum LoadAction { kPreserve, kClear, kDiscard };
	bool Begin(int32 width, int32 height, uint32 generation, LoadAction load = kPreserve);
	void SetOffset(BPoint offset);
	static const int32 kSlideTile = 512;
	bool Slide(const void* pixels, uint32 stride, uint64 revision, BPoint origin,
		bigtime_t preloadUntil = 0);
	bool OpaqueTile(int64 key, BRect frame, const void* pixels, uint32 stride,
		uint64 revision, BRect crop, bool preload = false);
	bool Fill(const BRegion& region, rgb_color color);
	bool Surface(int64 key, BRect frame, const void* pixels, uint32 stride,
		uint64 revision, uint64 base, BRect changes, BRect crop = BRect(),
		const BRect* retained = NULL, BRegion* repaint = NULL);
	uint64 Uploaded() const;
	bool Window(const BRegion& region, uint8 alpha, bool perPixel = false,
		const ColorTransform* color = NULL);
	bool Scale(BRect source, BRect destination, uint8 alpha, const ColorTransform* color = NULL);
	bool Blur(BRect area);
	bool Corner(const BRegion& region, uint8 alpha, BRect frame, int32 flip,
		const uint8* coverage, const ColorTransform* color = NULL);
	bool Shadow(const BRegion& region, const uint8* profile, const BRect* boxes,
		size_t count, uint8 alpha, rgb_color color, bool glow);
	bool Finish();
	bool Present(const BRegion& damage, uint32 generation, uint32 pitch,
		void* destination = NULL, bool readback = false);
	bool Failed() const;
	bool CanRecover() const;
	bool Pending() const;
	bool CompletedLate(BRegion& damage);
	void Trim();

private:
	friend class GLESCompletionTest;
	bool _Submit();
	bool _Retire(bigtime_t timeout);
	bool _FinishWait(uint32 status, bool reset);

	struct Context;
	Context* fContext;
};

#endif
