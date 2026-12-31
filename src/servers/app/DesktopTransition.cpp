/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#include "DesktopTransition.h"

#include <algorithm>
#include <math.h>
#include <new>
#include <string.h>

#include <DeskbarPrivate.h>
#include <WindowPrivate.h>

#include "CompositorScale.h"
#include "Desktop.h"
#include "DesktopSettings.h"
#include "HWInterface.h"
#include "MallocBuffer.h"
#include "ServerApp.h"
#include "ServerWindow.h"
#include "Window.h"
#include "WindowBuffer.h"
#include "compositor/GLESCompositor.h"
#include "compositor/TransitionLimits.h"
#include "compositor/VulkanCompositor.h"


typedef VulkanCompositor GPU;
static const uint64 kSnapshotKey = UINT64_MAX - 1;
static const bigtime_t kSlideTime = 210000;
static const bigtime_t kZoomTime = 180000;
static const bigtime_t kLifecycleTime = 130000;


static bool
can_animate(Desktop* desktop)
{
	if (desktop->IsDirectScreenLocked() || desktop->MouseEventWindow())
		return false;
	for (Window* w = desktop->CurrentWindows().LastWindow(); w != NULL;
			w = w->PreviousWindow(desktop->CurrentWorkspace())) {
		if (!w->IsHidden() && (w->IsModal() || w->Feel() == kPasswordWindowFeel
			|| w->Feel() == kWindowScreenFeel || w->Feel() == kMenuWindowFeel))
			return false;
	}
	return true;
}


DesktopTransition::~DesktopTransition()
{
	Trim();
	Cancel();
}


void
DesktopTransition::Trim()
{
	delete fSpare;
	fSpare = NULL;
	fReuse = false;
}


void
DesktopTransition::Cancel()
{
	if (fReuse)
		fSpare = fSnapshot;
	else
		delete fSnapshot;
	fReuse = false;
	fSnapshot = NULL;
	fKind = kNone;
	fStart = 0;
	fElapsed = 0;
	fWaitFrames = 0;
	fRetrySlide = false;
	fFrame = BRect();
	fOffset = BPoint(0, 0);
	fRegion.MakeEmpty();
	fSnapshotColors.clear();
	fRestores.clear();
}


bool
DesktopTransition::_Allocate(BRect frame)
{
	if (!frame.IsValid())
		return false;
	uint32 width = frame.IntegerWidth() + 1;
	uint32 height = frame.IntegerHeight() + 1;
	if (uint64(width) * height > kMaxTransitionPixels)
		return false;
	// Reuse only the allocation. StartWorkspace repaints every pixel
	// from the current windows. Never keep two snapshots or a window pointer.
	if (fSpare && fSpare->Width() == width && fSpare->Height() == height) {
		fSnapshot = fSpare;
		fSpare = NULL;
	} else {
		Trim();
		fSnapshot = new(std::nothrow) MallocBuffer(width, height);
	}
	if (!fSnapshot || fSnapshot->InitCheck() != B_OK) {
		Cancel();
		return false;
	}
	fRevision++;
	return true;
}


RenderingBuffer*
DesktopTransition::StartWorkspace(Desktop* desktop, int32 destination, bool reuse)
{
	Cancel();
	RenderingBuffer* target = desktop->HWInterface()->DrawingBuffer();
	if (!target || !can_animate(desktop))
		return NULL;
	fBounds = target->Bounds();
	if (!_Allocate(fBounds))
		return NULL;
	fReuse = reuse;

	int32 current = desktop->CurrentWorkspace();
	int32 columns = std::max(1, DesktopSettings(desktop).WorkspacesColumns());
	int32 dx = destination % columns - current % columns;
	int32 dy = destination / columns - current / columns;
	// One axis per switch, including jumps across the workspace grid.
	fTravel = BPoint(0, 0);
	if (abs(dx) >= abs(dy))
		fTravel.x = (dx > 0 ? 1 : -1) * (fBounds.Width() + 1);
	else
		fTravel.y = (dy > 0 ? 1 : -1) * (fBounds.Height() + 1);
	fWorkspace = destination;
	fFrame = fBounds;
	fKind = kWorkspace;
	// Count the outgoing snapshot and workspace setup against the slide.
	// On a large display they can take several refreshes, and the screen
	// already shows the old workspace at the start of that work.
	fStart = system_time();
	return fSnapshot;
}


void
DesktopTransition::StartWindow(Desktop* desktop, Window* window, bool restoring,
	bool lifecycle, bool reuse)
{
	if (lifecycle && (desktop->FocusWindow() != window || fKind == kWorkspace
		|| fKind == kRestore || window->IsTransparent()))
		return;
	if (!window->IsVisible() || window->Feel() != B_NORMAL_WINDOW_FEEL
		|| (window->Flags() & (B_AVOID_FOCUS | B_AVOID_FRONT))
		|| window->TopLayerStackWindow() != window || window->Sheet() != NULL
		|| !can_animate(desktop))
		return;

	RenderingBuffer* target = desktop->HWInterface()->DrawingBuffer();
	if (!target)
		return;

	// Deskbar sends Show All to the team, then its window loopers reply
	// independently. Joining the group must not restart earlier windows.
	if (restoring && fKind == kRestore && fWorkspace == desktop->CurrentWorkspace()
		&& fBounds == (BRect)target->Bounds()) {
		if (!IsRestoring(window))
			fRestores.push_back({window->ServerWindow()->ServerToken(), system_time(), 0, 0});
		return;
	}

	Cancel();
	fBounds = target->Bounds();
	fWorkspace = desktop->CurrentWorkspace();

	// Deskbar can dock on any edge. Aim at its visible frame, using the
	// standard top-right corner only if Deskbar isn't running.
	fAnchor = fBounds.RightTop();
	for (Window* w = desktop->CurrentWindows().LastWindow(); w != NULL;
			w = w->PreviousWindow(fWorkspace)) {
		if (w->IsHidden() || strcmp(w->ServerWindow()->App()->Signature(),
				kDeskbarSignature) != 0)
			continue;
		BRect bar = compositor_pixels(w->Frame(),
			desktop->HWInterface()->RenderScaleFactor()) & fBounds;
		if (bar.IsValid()) {
			fAnchor = BPoint((bar.left + bar.right) / 2, (bar.top + bar.bottom) / 2);
			break;
		}
	}

	if (restoring) {
		fRestores.push_back({window->ServerWindow()->ServerToken(), system_time(), 0, 0});
		fKind = lifecycle ? kOpen : kRestore;
		return;
	}

	// The buffer is released by HideWindow. Take only the on-screen crop
	// and keep the clip so pixels outside the decorator are never sampled.
	if (!window->IsBufferReady())
		return;
	const WindowBuffer& buffer = window->BufferInterface()->Buffer();
	fSource = window->CompositeRegion().Frame() & buffer.Frame() & fBounds;
	if (buffer.InitCheck() != B_OK || !fSource.IsValid())
		return;

	// A large zoom followed by a workspace switch otherwise faults in
	// most of a 4K image twice. Reuse the one desktop allocation for
	// either effect. Only the window crop is valid until the next slide.
	uint32 width = fSource.IntegerWidth() + 1;
	uint32 height = fSource.IntegerHeight() + 1;
	uint64 pixels = uint64(target->Width()) * target->Height();
	bool reserve = reuse && pixels > 1920 * 1080 && pixels <= kMaxTransitionPixels
		&& (fSpare || uint64(width) * height * 4 >= pixels * 3);
	if (reserve && _Allocate(fBounds))
		fReuse = true;
	else if (!_Allocate(fSource))
		return;
	// A full snapshot of a tracked window has the same texels as its
	// resident surface. Retain only its cache identity. The owned copy
	// below is still needed for a miss, CPU fallback or display change.
	fSnapshotTexture = INT64_MAX - 1;
	fTextureRevision = fRevision;
	if (!buffer.HasScreenLayout() && fSource == buffer.Frame()
		&& window->BufferInterface()->TextureKey() >= 0) {
		fSnapshotTexture = window->BufferInterface()->TextureKey();
		fTextureRevision = window->BufferInterface()->Revision();
	}
	// The original size is already visible during the snapshot.
	if (!lifecycle)
		fStart = system_time();
	fRegion = window->CompositeRegion();
	window->GetColorRegions(fRegion, fSnapshotColors, system_time());
	for (uint32 y = 0; y < height; y++) {
		memcpy((uint8*)fSnapshot->Bits() + y * fSnapshot->BytesPerRow(),
			buffer.PixelAt(fSource.left, fSource.top + y), width * 4);
	}
	fKind = lifecycle ? kClose : kMinimize;
}


bool
DesktopTransition::IsRestoring(Window* window) const
{
	if ((fKind != kRestore && fKind != kOpen) || !window)
		return false;
	int32 token = window->ServerWindow()->ServerToken();
	for (const Restore& restore : fRestores) {
		if (restore.token == token)
			return true;
	}
	return false;
}


// A slow redraw should still show motion. Limit a single step and then
// catch up with the clock. Never replay an animation after a long stall.
static bigtime_t
advance(bigtime_t elapsed, bigtime_t duration, int steps, bigtime_t& previous)
{
	if (elapsed < duration + duration / 2)
		elapsed = std::min(elapsed, previous + duration / steps);
	previous = elapsed;
	return elapsed;
}


static float
ease(float t)
{
	return t * t * (3 - 2 * t);
}


static BRect
zoom_frame(BRect source, BPoint anchor, float progress, uint8& alpha)
{
	auto toward = [progress](float pixel, float anchor) {
		return roundf(pixel + (anchor - pixel) * progress);
	};
	alpha = uint8(255 * std::min(1.0f, (1 - progress) * 3));
	return BRect(toward(source.left, anchor.x), toward(source.top, anchor.y),
		toward(source.right, anchor.x), toward(source.bottom, anchor.y));
}


static BRect
lifecycle_frame(BRect source, float hidden, uint8& alpha)
{
	// Move each edge only 3% toward the center. The backing window keeps
	// its real position, size and input region throughout.
	int32 dx = (int32)roundf(source.Width() * 0.03f * hidden);
	int32 dy = (int32)roundf(source.Height() * 0.03f * hidden);
	alpha = uint8(255 - 190 * hidden);
	return source.InsetByCopy(dx, dy);
}


bool
DesktopTransition::_PrepareRestores(Desktop* desktop, bigtime_t now,
	ScaledLayers& scaled)
{
	if (!IsRestoring(desktop->FocusWindow()))
		return false;

	// The decorator can mark a buffer ready while the client is still
	// filling it. Give that first paint up to half a zoom. Show All
	// can deliver siblings a frame apart, so continue to allow a whole
	// zoom for missing buffers. Never stall a group already in motion.
	bool painting = fKind == kRestore && now - fStart < kZoomTime / 2;
	bool group = fRestores.size() > 1 && now - fStart < kZoomTime;
	if ((painting || group)
		&& std::none_of(fRestores.begin(), fRestores.end(),
			[](const Restore& r) { return r.start != 0; })) {
		for (Window* w = desktop->CurrentWindows().FirstWindow(); w != NULL;
				w = w->NextWindow(fWorkspace)) {
			if (!w->IsHidden() && IsRestoring(w)
				&& (!w->IsBufferReady() || (painting && w->NeedsUpdate()))) {
				fFrame = BRect(fAnchor, fAnchor);
				return true;
			}
		}
	}

	// Resolve tokens in stacking order, not in the order requests arrived.
	// Keep finished members in this pass until the last one lands, so they
	// never slip behind a sibling that is still growing.
	bool moving = false;
	fFrame = BRect();
	for (Window* w = desktop->CurrentWindows().FirstWindow(); w != NULL;
			w = w->NextWindow(fWorkspace)) {
		if (w->IsHidden() || w->TopLayerStackWindow() != w)
			continue;
		int32 token = w->ServerWindow()->ServerToken();
		auto it = std::find_if(fRestores.begin(), fRestores.end(),
			[token](const Restore& r) { return r.token == token; });
		if (it == fRestores.end())
			continue;

		// Hidden windows release their buffers. Start each clock when
		// its pixels arrive, but don't poll an unresponsive app forever.
		if (!w->IsBufferReady()) {
			moving |= now - it->requested < kZoomTime;
			continue;
		}
		BRect source = w->CompositeRegion().Frame()
			& w->BufferInterface()->Buffer().Frame() & fBounds;
		if (!source.IsValid())
			continue;
		if (!it->start) {
			it->start = now;
			// Join a recent group at the same scale. Late arrivals
			// still get at least the second half of their own zoom.
			for (const Restore& other : fRestores) {
				if (other.start && other.start < now && now - other.start < kZoomTime) {
					it->start = std::max(other.start, now - kZoomTime / 2);
					break;
				}
			}
		}
		bigtime_t duration = fKind == kOpen ? kLifecycleTime : kZoomTime;
		bigtime_t elapsed = now - it->start;
		if (fKind == kRestore) {
			// A half-duration jump from the fade can land at almost
			// full size on a slow display. Keep a visible step in the
			// middle. From the anchor we can go straight to halfway.
			int steps = it->elapsed > 0 && it->elapsed < duration / 2 ? 3 : 2;
			elapsed = advance(elapsed, duration, steps, it->elapsed);
		}
		float t = std::min(1.0f, float(elapsed) / duration);
		moving |= t < 1;
		uint8 alpha;
		BRect frame = fKind == kOpen ? lifecycle_frame(source, 1 - ease(t), alpha)
			: zoom_frame(source, fAnchor, 1 - ease(t), alpha);
		fFrame = fFrame.IsValid() ? fFrame | frame : frame;
		// The first restore frame at the anchor is transparent. Keep
		// the next tick scheduled without locking or uploading a buffer
		// that may still be in its first paint.
		if (alpha != 0)
			scaled.push_back({w, source, frame, alpha});
	}
	// While waiting for buffers we only need a wakeup. The initial
	// invalidation and each new buffer bring their own real damage.
	if (!fFrame.IsValid())
		fFrame = BRect(fAnchor, fAnchor);
	return moving;
}


void
DesktopTransition::Prepare(Desktop* desktop, RenderingBuffer* target, BRegion& damage,
	ScaledLayers& scaled)
{
	if (!Active())
		return;
	bigtime_t now = system_time();
	if (fStart == 0)
		fStart = now;
	bigtime_t elapsed = now - fStart;
	bigtime_t duration = fKind == kWorkspace ? kSlideTime
		: (fKind == kClose ? kLifecycleTime : kZoomTime);
	if (fRetrySlide) {
		// A busy incoming window prevented submission. Retry the same
		// position without extending the animation or replaying a stall.
		fRetrySlide = false;
		if (elapsed < duration + duration / 2)
			elapsed = fElapsed;
	} else if (fKind == kWorkspace || fKind == kMinimize) {
		// A newly visible workspace may still be allocating its buffers.
		// Keep the outgoing desktop visible through the first step while
		// the focused window paints. Never hold up a switch indefinitely.
		if (fKind == kWorkspace && fElapsed <= duration / 3 && elapsed < duration) {
			Window* focus = desktop->FocusWindow();
			if (focus && !focus->IsBufferReady())
				elapsed = std::min(elapsed, duration / 3);
		}
		bool first = fElapsed == 0;
		// Setup on a large desktop can consume the entire animation.
		// Show a visible intermediate frame, then catch up. A genuinely
		// stalled switch still goes straight to the destination.
		if (first && elapsed >= duration && elapsed < 2 * duration)
			elapsed = fElapsed = duration / (fKind == kWorkspace ? 2 : 3);
		else {
			// Minimize also fades during the final third of the zoom.
			// Leave a visible scaled frame before the fade, even if
			// hiding the window took most of the animation budget.
			bigtime_t previous = fElapsed;
			elapsed = advance(elapsed, duration, fKind == kWorkspace ? 3 : 4, fElapsed);
			// Near the end of a slide the easing curve barely moves.
			// If less than a quarter of the last step remains, draw
			// the destination now, including its normal decorations.
			if (fKind == kWorkspace && duration - elapsed < (elapsed - previous) / 4)
				elapsed = duration;
		}
		// Charge at most one step for setup. Leave time for incoming
		// windows to paint before the animation finishes.
		if (first)
			fStart = now - elapsed;
	}
	bool live = fKind == kRestore || fKind == kOpen;
	if (fBounds != (BRect)target->Bounds() || fWorkspace != desktop->CurrentWorkspace()
		|| !can_animate(desktop)) {
		Cancel();
		damage.Set((BRect)target->Bounds());
		return;
	}

	if (fFrame.IsValid())
		damage.Include(fFrame);
	// The previous frame covers everything left to erase at the end
	// of a minimize or close. A workspace frame covers the desktop.
	if (!live && elapsed >= duration) {
		Cancel();
		return;
	}
	if (live) {
		if (!_PrepareRestores(desktop, now, scaled)) {
			// Redraw the windows at their final positions, including
			// shadows which are absent from the scaled content.
			if (scaled.size() != fRestores.size())
				damage.Set(fBounds);
			else {
				for (const ScaledLayer& layer : scaled)
					damage.Include(layer.window->Shape().Bounds() & fBounds);
			}
			scaled.clear();
			Cancel();
			return;
		}
	} else {
		float progress = ease(float(elapsed) / duration);
		if (fKind == kWorkspace) {
			fOffset.Set(roundf(fTravel.x * (1 - progress)),
				roundf(fTravel.y * (1 - progress)));
		} else if (fKind == kClose)
			fFrame = lifecycle_frame(fSource, progress, fAlpha);
		else
			fFrame = zoom_frame(fSource, fAnchor, progress, fAlpha);
	}
	damage.Include(fFrame);
}


uint64
DesktopTransition::SourcePixels(const ScaledLayers& scaled, VulkanSourcePlan* plan) const
{
	uint64 pixels = 0;
	if (fSnapshot) {
		BRect source = ScalingSnapshot() ? fSource : fBounds;
		uint32 width = source.IntegerWidth() + 1;
		uint32 height = source.IntegerHeight() + 1;
		pixels = uint64(width) * height;
		if (plan)
			plan->Add(kSnapshotKey, width, height);
	}
	for (const ScaledLayer& layer : scaled) {
		const WindowBuffer& buffer = layer.window->BufferInterface()->Buffer();
		BRect frame = buffer.Frame();
		if (plan)
			plan->Add(buffer.Area(), frame.IntegerWidth() + 1, frame.IntegerHeight() + 1);
		pixels += uint64(frame.IntegerWidth() + 1) * (frame.IntegerHeight() + 1);
	}
	return pixels;
}


// Give the new workspace a chance to paint before uploading a whole
// frame of empty background. Keep the previous desktop visible and let
// the compositor release its locks between attempts.
bool
DesktopTransition::WaitingForWorkspace(Desktop* desktop)
{
	if (!Sliding() || fElapsed)
		return false;
	Window* focus = desktop->FocusWindow();
	if (!focus || (focus->IsBufferReady() && !focus->NeedsUpdate()))
		return false;
	// Composing the empty desktop holds the locks the painter needs.
	// This also applies on a slow CPU and during synchronous capture.
	// Give a missing buffer longer than a pending edit to a usable one.
	bool large = uint64(fSnapshot->Width()) * fSnapshot->Height() > 1920 * 1080;
	bool missing = !focus->IsBufferReady();
	bigtime_t budget = missing ? kSlideTime * 3 / 2 : kSlideTime;
	if (system_time() - fStart >= budget || (fWaitFrames >= 2 && !missing && !large))
		return false;
	fWaitFrames++;
	return true;
}


bool
DesktopTransition::PreloadSlide(GLESCompositor& gpu, uint32 generation, bigtime_t until) const
{
	if (!Sliding() || fWaitFrames < 1 || fWaitFrames > 2
		|| uint64(fSnapshot->Width()) * fSnapshot->Height() <= 1920 * 1080
		|| !gpu.Begin(fSnapshot->Width(), fSnapshot->Height(), generation))
		return false;

	// The first step normally reaches a third of the slide time. A
	// different offset or an interrupted preload is harmless. DrawSlide
	// checks every tile and fills in anything missing at the actual offset.
	float progress = ease(1.0f / 3);
	BPoint origin(-roundf(fTravel.x * progress), -roundf(fTravel.y * progress));
	return gpu.Slide(fSnapshot->Bits(), fSnapshot->BytesPerRow(), fRevision, origin, until);
}


bool
DesktopTransition::DeferRestoreAtAnchor()
{
	if (fKind != kRestore || fWaitFrames >= 5 || system_time() - fStart >= kZoomTime / 2)
		return false;
	fWaitFrames++;
	return true;
}


bool
DesktopTransition::DrawSlide(GLESCompositor& gpu) const
{
	return Sliding() && gpu.Slide(fSnapshot->Bits(), fSnapshot->BytesPerRow(),
		fRevision, fOffset - fTravel);
}


// Both renderers draw the incoming workspace at its final position for
// this frame. The outgoing strip comes from the immutable snapshot. While
// capturing that snapshot, the band target is the snapshot itself.
void
DesktopTransition::DrawSlideBand(RenderingBuffer* target, BRect band) const
{
	if (fKind != kWorkspace || target == fSnapshot)
		return;
	BPoint origin = fOffset - fTravel;
	BRect strip = band & fBounds.OffsetByCopy(origin);
	if (!strip.IsValid())
		return;

	size_t bytes = (strip.IntegerWidth() + 1) * 4;
	const uint8* src = (const uint8*)fSnapshot->Bits()
		+ int32(strip.top - origin.y) * fSnapshot->BytesPerRow()
		+ int32(strip.left - origin.x) * 4;
	uint8* dst = (uint8*)target->Bits() + int32(strip.top) * target->BytesPerRow()
		+ int32(strip.left) * 4;
	for (int32 y = strip.top; y <= strip.bottom; y++) {
		memcpy(dst, src, bytes);
		src += fSnapshot->BytesPerRow();
		dst += target->BytesPerRow();
	}
}


bool
DesktopTransition::_Slide(GPU* gpu, uint32& commands) const
{
	BPoint origin = fOffset - fTravel;
	BRect strip = fBounds & fBounds.OffsetByCopy(origin);
	if (!strip.IsValid())
		return true;

	GPU::Draw draw = {};
	draw.op = GPU::WINDOW;
	draw.alpha = 255;
	draw.x = strip.left;
	draw.y = strip.top;
	draw.width = strip.IntegerWidth() + 1;
	draw.height = strip.IntegerHeight() + 1;
	draw.pitch = fSnapshot->Width();
	if (!gpu->Surface(kSnapshotKey, fRevision, fSnapshot->Bits(), fSnapshot->Width(),
			fSnapshot->Height(), fSnapshot->BytesPerRow(), draw.offset))
		return false;
	draw.offset += int32(strip.top - origin.y) * draw.pitch + int32(strip.left - origin.x);
	commands++;
	return gpu->Dispatch(draw);
}


// Map all edges on the same half-open pixel grid. The tab and body can be
// separate rectangles and must share the same seam at fractional scales.
static BRect
scaled_rect(BRect r, BRect source, BRect destination)
{
	auto mapX = [&](float x) {
		return roundf(destination.left + (x - source.left) * (destination.Width() + 1)
			/ (source.Width() + 1));
	};
	auto mapY = [&](float y) {
		return roundf(destination.top + (y - source.top) * (destination.Height() + 1)
			/ (source.Height() + 1));
	};
	return BRect(mapX(r.left), mapY(r.top), mapX(r.right + 1) - 1, mapY(r.bottom + 1) - 1);
}


// A full-opacity zoom replaces the pixels it covers. Skip the largest
// solid rectangle under each layer without fragmenting the damage around
// rounded corners. Use the identical edge rounding as draw_scaled().
void
DesktopTransition::ExcludeCovered(BRegion& remaining, const ScaledLayers& scaled) const
{
	auto exclude = [&](const BRegion& region, BRect source, BRect destination) {
		BRect largest;
		int64 area = 0;
		for (int32 i = 0; i < region.CountRects(); i++) {
			BRect r = region.RectAt(i) & source;
			if (!r.IsValid())
				continue;
			int64 size = int64(r.IntegerWidth() + 1) * (r.IntegerHeight() + 1);
			if (size > area) {
				largest = r;
				area = size;
			}
		}
		if (area) {
			BRect to = scaled_rect(largest, source, destination);
			if (to.IsValid())
				remaining.Exclude(to);
		}
	};
	if (ScalingSnapshot() && fAlpha == 255)
		exclude(fRegion, fSource, fFrame);
	for (const ScaledLayer& layer : scaled) {
		if (layer.alpha == 255)
			exclude(layer.window->CompositeRegion(), layer.source, layer.frame);
	}
}


static bool
draw_scaled(RenderingBuffer* target, const void* bits, uint32 stride, BRect frame,
	uint64 key, uint64 revision, const BRegion& region, BRect source, BRect destination,
	uint8 alpha, GPU* gpu, uint32& commands, const BRect* band, GLESCompositor* gl,
	const std::vector<ColorRegion>& filters)
{
	uint32_t offset = 0;
	int32 pitch = frame.IntegerWidth() + 1;
	if (gpu && !gpu->Surface(key, revision, bits, pitch, frame.IntegerHeight() + 1,
			stride, offset))
		return false;
	std::vector<int32> columns;
	auto paint = [&](const BRegion& part, const ColorTransform& color) {
		for (int32 i = 0; i < part.CountRects(); i++) {
			BRect r = part.RectAt(i) & source;
			if (!r.IsValid())
				continue;
			BRect to = scaled_rect(r, source, destination);
			if (!to.IsValid() || (band && !band->Intersects(to)))
				continue;
			if (gl) {
				if (!gl->Scale(r, to, alpha, &color))
					return false;
				continue;
			}
			int32 sx = r.left - frame.left;
			int32 sy = r.top - frame.top;
			int32 width = to.IntegerWidth() + 1;
			int32 height = to.IntegerHeight() + 1;
			int32 sw = r.IntegerWidth() + 1;
			int32 sh = r.IntegerHeight() + 1;
			if (gpu) {
				GPU::Draw draw = {};
				draw.op = GPU::SCALE;
				draw.transform = color;
				draw.x = to.left;
				draw.y = to.top;
				draw.width = width;
				draw.height = height;
				draw.alpha = alpha;
				draw.pitch = pitch;
				draw.offset = offset + sy * pitch + sx;
				draw.table = sw;
				draw.count = sh;
				if (++commands > 2048 || !gpu->Dispatch(draw))
					return false;
				continue;
			}

			// A large CPU zoom otherwise does a 64-bit division per pixel.
			// Keep the exact center sampling used by the compute shader.
			if (width != sw) {
				columns.resize(width);
				for (int32 x = 0; x < width; x++)
					columns[x] = int64(2 * x + 1) * sw / (2 * width);
			}
			// Clip the destination loop, not the mapping. Adjacent workers
			// must sample the same rows as a single pass over the whole zoom.
			int32 first = band ? std::max(0, int32(band->top - to.top)) : 0;
			int32 last = band ? std::min(height, int32(band->bottom - to.top) + 1) : height;
			for (int32 y = first; y < last; y++) {
				int32 row = sy + int64(2 * y + 1) * sh / (2 * height);
				const uint32* src = (const uint32*)((const uint8*)bits + row * stride) + sx;
				uint32* dst = (uint32*)((uint8*)target->Bits()
					+ (int32(to.top) + y) * target->BytesPerRow()) + int32(to.left);
				if (alpha == 255 && width == sw && !color.enabled) {
					memcpy(dst, src, width * sizeof(uint32));
					continue;
				}
				for (int32 x = 0; x < width; x++) {
					uint32 pixel = src[width == sw ? x : columns[x]];
					if (color.enabled)
						pixel = color.Apply(pixel);
					if (alpha == 255) {
						dst[x] = pixel;
						continue;
					}
					const uint32 mask = 0x00ff00ff;
					uint32 rb = (pixel & mask) * alpha + (dst[x] & mask) * (256 - alpha);
					uint32 g = (pixel & 0xff00) * alpha + (dst[x] & 0xff00) * (256 - alpha);
					dst[x] = 0xff000000 | ((rb >> 8) & mask) | ((g >> 8) & 0xff00);
				}
			}
		}
		return true;
	};
	BRegion plain;
	if (!filters.empty()) {
		plain = region;
		for (const ColorRegion& filter : filters) {
			plain.Exclude(&filter.region);
			if (!paint(filter.region, filter.color))
				return false;
		}
	}
	if (!paint(filters.empty() ? region : plain, ColorTransform{}))
		return false;
	if (gpu)
		gpu->Barrier();
	return true;
}


bool
DesktopTransition::DrawWindow(RenderingBuffer* target, Window* window, BRect source,
	BRect destination, uint8 alpha, GPU* gpu, uint32& commands, const BRect* band,
	GLESCompositor* gl)
{
	WindowBufferHWInterface* interface = window->BufferInterface();
	const WindowBuffer& buffer = interface->Buffer();
	BRect frame = buffer.Frame();
	if (gl) {
		// Use the same key as an ordinary window, including across retained
		// resizes. Only the upload needs to exclude the painter.
		if (!interface->TryLockExclusiveAccess())
			return false;
		bool ready = buffer.InitCheck() == B_OK && gl->Surface(interface->TextureKey(),
			frame, buffer.PixelAt(frame.left, frame.top), buffer.BytesPerRow(),
			buffer.HasScreenLayout() ? 0 : interface->Revision(), 0, BRect(),
			source.OffsetByCopy(-frame.left, -frame.top));
		interface->UnlockExclusiveAccess();
		if (!ready)
			return false;
	}
	// Live previews use the settled values. CPU bands must all sample
	// the same rectangles, and idle previews don't drive animation ticks.
	std::vector<ColorRegion> colors;
	window->GetColorRegions(window->CompositeRegion(), colors);
	return draw_scaled(target, buffer.PixelAt(frame.left, frame.top), buffer.BytesPerRow(),
		frame, buffer.Area(), buffer.HasScreenLayout() ? 0 : interface->Revision(),
		window->CompositeRegion(), source, destination, alpha, gpu, commands, band, gl, colors);
}


bool
DesktopTransition::Draw(RenderingBuffer* target, const ScaledLayers& scaled,
	GPU* gpu, uint32& commands, const BRect* band, GLESCompositor* gl) const
{
	if (fKind == kWorkspace)
		return gpu == NULL || _Slide(gpu, commands);
	for (const ScaledLayer& layer : scaled) {
		if (!DrawWindow(target, layer.window, layer.source, layer.frame, layer.alpha,
				gpu, commands, band, gl))
			return false;
	}
	if (ScalingSnapshot()) {
		if (gl && !gl->Surface(fSnapshotTexture, fSource, fSnapshot->Bits(),
				fSnapshot->BytesPerRow(), fTextureRevision, 0, BRect()))
			return false;
		return draw_scaled(target, fSnapshot->Bits(), fSnapshot->BytesPerRow(), fSource,
			kSnapshotKey, fRevision, fRegion, fSource, fFrame, fAlpha, gpu, commands, band, gl,
			fSnapshotColors);
	}
	return true;
}
