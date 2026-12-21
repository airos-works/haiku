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
#include "compositor/VulkanCompositor.h"


typedef VulkanCompositor GPU;
static const uint64 kSnapshotKey = UINT64_MAX - 1;
static const bigtime_t kSlideTime = 210000;
static const bigtime_t kZoomTime = 180000;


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
	Cancel();
}


void
DesktopTransition::Cancel()
{
	delete fSnapshot;
	fSnapshot = NULL;
	fKind = kNone;
	fStart = 0;
	fFrame = BRect();
	fOffset = BPoint(0, 0);
	fRegion.MakeEmpty();
}


bool
DesktopTransition::_Allocate(BRect frame)
{
	if (!frame.IsValid())
		return false;
	uint32 width = frame.IntegerWidth() + 1;
	uint32 height = frame.IntegerHeight() + 1;
	// Bound the temporary allocation to one 4K image, even on a wall of displays.
	if (uint64(width) * height > 8 * 1024 * 1024)
		return false;
	fSnapshot = new(std::nothrow) MallocBuffer(width, height);
	if (!fSnapshot || fSnapshot->InitCheck() != B_OK) {
		Cancel();
		return false;
	}
	fRevision++;
	return true;
}


RenderingBuffer*
DesktopTransition::StartWorkspace(Desktop* desktop, int32 destination)
{
	Cancel();
	RenderingBuffer* target = desktop->HWInterface()->DrawingBuffer();
	if (!target || !can_animate(desktop))
		return NULL;
	fBounds = target->Bounds();
	if (!_Allocate(fBounds))
		return NULL;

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
	return fSnapshot;
}


void
DesktopTransition::StartWindow(Desktop* desktop, Window* window, bool restoring)
{
	if (!window->IsVisible() || window->Feel() != B_NORMAL_WINDOW_FEEL
		|| (window->Flags() & (B_AVOID_FOCUS | B_AVOID_FRONT))
		|| window->TopLayerStackWindow() != window || window->Sheet() != NULL
		|| !can_animate(desktop))
		return;

	Cancel();
	RenderingBuffer* target = desktop->HWInterface()->DrawingBuffer();
	if (!target)
		return;
	fBounds = target->Bounds();
	fWorkspace = desktop->CurrentWorkspace();
	fToken = window->ServerWindow()->ServerToken();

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
		fKind = kRestore;
		return;
	}

	// The buffer is released by HideWindow. Take only the on-screen crop
	// and keep the clip so pixels outside the decorator are never sampled.
	if (!window->IsBufferReady())
		return;
	const WindowBuffer& buffer = window->BufferInterface()->Buffer();
	fSource = window->CompositeRegion().Frame() & buffer.Frame() & fBounds;
	if (buffer.InitCheck() != B_OK || !_Allocate(fSource))
		return;
	fRegion = window->CompositeRegion();
	for (uint32 y = 0; y < fSnapshot->Height(); y++) {
		memcpy((uint8*)fSnapshot->Bits() + y * fSnapshot->BytesPerRow(),
			buffer.PixelAt(fSource.left, fSource.top + y), fSnapshot->Width() * 4);
	}
	fKind = kMinimize;
}


// Return the live window to omit from the ordinary layers during restore.
Window*
DesktopTransition::Prepare(Desktop* desktop, RenderingBuffer* target, BRegion& damage)
{
	if (!Active())
		return NULL;
	if (fStart == 0)
		fStart = system_time();
	bigtime_t elapsed = system_time() - fStart;
	bigtime_t duration = fKind == kWorkspace ? kSlideTime : kZoomTime;
	if (elapsed >= duration || fBounds != (BRect)target->Bounds()
		|| fWorkspace != desktop->CurrentWorkspace() || !can_animate(desktop)) {
		Cancel();
		damage.Set((BRect)target->Bounds());
		return NULL;
	}

	float t = float(elapsed) / duration;
	float progress = t * t * (3 - 2 * t);
	if (fKind == kWorkspace) {
		fOffset.Set(roundf(fTravel.x * (1 - progress)), roundf(fTravel.y * (1 - progress)));
		damage.Set(fBounds);
		return NULL;
	}

	Window* restored = NULL;
	if (fKind == kRestore) {
		restored = desktop->CurrentWindows().LastWindow();
		while (restored && restored->ServerWindow()->ServerToken() != fToken)
			restored = restored->PreviousWindow(fWorkspace);
		if (!restored || restored->IsHidden() || restored->TopLayerStackWindow() != restored
			|| desktop->FocusWindow() != restored) {
			Cancel();
			damage.Set(fBounds);
			return NULL;
		}
		if (!restored->IsBufferReady()) {
			fFrame = fBounds;
			return NULL;
		}
		fSource = restored->CompositeRegion().Frame()
			& restored->BufferInterface()->Buffer().Frame() & fBounds;
		if (!fSource.IsValid()) {
			Cancel();
			damage.Set(fBounds);
			return NULL;
		}
		progress = 1 - progress;
	}

	if (fFrame.IsValid())
		damage.Include(fFrame);
	auto toward = [progress](float pixel, float anchor) {
		return roundf(pixel + (anchor - pixel) * progress);
	};
	fFrame.Set(toward(fSource.left, fAnchor.x), toward(fSource.top, fAnchor.y),
		toward(fSource.right, fAnchor.x), toward(fSource.bottom, fAnchor.y));
	fAlpha = uint8(255 * std::min(1.0f, (1 - progress) * 3));
	damage.Include(fFrame);
	return restored;
}


uint64
DesktopTransition::SourcePixels(Window* restored) const
{
	if (restored) {
		BRect frame = restored->BufferInterface()->Buffer().Frame();
		return uint64(frame.IntegerWidth() + 1) * (frame.IntegerHeight() + 1);
	}
	return fSnapshot ? uint64(fSnapshot->Width()) * fSnapshot->Height() : 0;
}


// The GPU has already drawn the incoming layers at their translated
// coordinates. The CPU fallback moves only the visible strip, in place.
bool
DesktopTransition::_Slide(RenderingBuffer* target, GPU* gpu, uint32& commands) const
{
	int32 width = target->Width();
	int32 height = target->Height();
	int32 x = fOffset.x;
	int32 y = fOffset.y;
	int32 outX = x - int32(fTravel.x);
	int32 outY = y - int32(fTravel.y);
	int32 outWidth = width - abs(outX);
	int32 outHeight = height - abs(outY);
	if (outWidth == 0 || outHeight == 0)
		return true;

	if (gpu) {
		GPU::Draw draw = {};
		draw.op = GPU::WINDOW;
		draw.alpha = 255;
		draw.x = std::max(0, outX);
		draw.y = std::max(0, outY);
		draw.width = outWidth;
		draw.height = outHeight;
		draw.pitch = width;
		if (!gpu->Surface(kSnapshotKey, fRevision, fSnapshot->Bits(), width, height,
				fSnapshot->BytesPerRow(), draw.offset))
			return false;
		draw.offset += std::max(0, -outY) * width + std::max(0, -outX);
		commands++;
		return gpu->Dispatch(draw);
	}

	uint8* dst = (uint8*)target->Bits();
	int32 pitch = target->BytesPerRow();
	int32 rows = height - abs(y);
	for (int32 i = 0; i < rows && abs(x) < width; i++) {
		int32 row = y > 0 ? rows - 1 - i : i - std::min(y, 0);
		memmove(dst + (row + y) * pitch + std::max(0, x) * 4,
			dst + row * pitch + std::max(0, -x) * 4, (width - abs(x)) * 4);
	}
	const uint8* src = (const uint8*)fSnapshot->Bits();
	for (int32 i = 0; i < outHeight; i++) {
		memcpy(dst + (i + std::max(0, outY)) * pitch + std::max(0, outX) * 4,
			src + (i + std::max(0, -outY)) * fSnapshot->BytesPerRow()
				+ std::max(0, -outX) * 4, outWidth * 4);
	}
	return true;
}


// Map all edges on the same half-open pixel grid. The tab and body can be
// separate rectangles and must share the same seam at fractional scales.
static bool
draw_scaled(RenderingBuffer* target, const void* bits, uint32 stride, BRect frame,
	uint64 key, uint64 revision, const BRegion& region, BRect source, BRect destination,
	uint8 alpha, GPU* gpu, uint32& commands)
{
	uint32_t offset = 0;
	int32 pitch = frame.IntegerWidth() + 1;
	if (gpu && !gpu->Surface(key, revision, bits, pitch, frame.IntegerHeight() + 1,
			stride, offset))
		return false;
	auto mapX = [&](float x) {
		return roundf(destination.left + (x - source.left) * (destination.Width() + 1)
			/ (source.Width() + 1));
	};
	auto mapY = [&](float y) {
		return roundf(destination.top + (y - source.top) * (destination.Height() + 1)
			/ (source.Height() + 1));
	};
	for (int32 i = 0; i < region.CountRects(); i++) {
		BRect r = region.RectAt(i) & source;
		if (!r.IsValid())
			continue;
		BRect to(mapX(r.left), mapY(r.top), mapX(r.right + 1) - 1, mapY(r.bottom + 1) - 1);
		if (!to.IsValid())
			continue;
		int32 sx = r.left - frame.left;
		int32 sy = r.top - frame.top;
		int32 width = to.IntegerWidth() + 1;
		int32 height = to.IntegerHeight() + 1;
		int32 sw = r.IntegerWidth() + 1;
		int32 sh = r.IntegerHeight() + 1;
		if (gpu) {
			GPU::Draw draw = {};
			draw.op = GPU::SCALE;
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

		for (int32 y = 0; y < height; y++) {
			int32 row = sy + int64(2 * y + 1) * sh / (2 * height);
			const uint32* src = (const uint32*)((const uint8*)bits + row * stride) + sx;
			uint32* dst = (uint32*)((uint8*)target->Bits()
				+ (int32(to.top) + y) * target->BytesPerRow()) + int32(to.left);
			for (int32 x = 0; x < width; x++) {
				uint32 pixel = src[int64(2 * x + 1) * sw / (2 * width)];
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
	if (gpu)
		gpu->Barrier();
	return true;
}


bool
DesktopTransition::DrawWindow(RenderingBuffer* target, Window* window, BRect source,
	BRect destination, uint8 alpha, GPU* gpu, uint32& commands)
{
	const WindowBufferHWInterface* interface = window->BufferInterface();
	const WindowBuffer& buffer = interface->Buffer();
	BRect frame = buffer.Frame();
	return draw_scaled(target, buffer.PixelAt(frame.left, frame.top), buffer.BytesPerRow(),
		frame, buffer.Area(), buffer.HasScreenLayout() ? 0 : interface->Revision(),
		window->CompositeRegion(), source, destination, alpha, gpu, commands);
}


bool
DesktopTransition::Draw(RenderingBuffer* target, Window* restored, GPU* gpu,
	uint32& commands) const
{
	if (fKind == kWorkspace)
		return _Slide(target, gpu, commands);
	if (restored)
		return DrawWindow(target, restored, fSource, fFrame, fAlpha, gpu, commands);
	if (fKind == kMinimize) {
		return draw_scaled(target, fSnapshot->Bits(), fSnapshot->BytesPerRow(), fSource,
			kSnapshotKey, fRevision, fRegion, fSource, fFrame, fAlpha, gpu, commands);
	}
	return true;
}
