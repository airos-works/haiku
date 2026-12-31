/*
 * Copyright 2026, Ian Dumych, idumych@gmail.com.
 * SPDX-License-Identifier: MIT
 */


#include "Compositor.h"

#include <algorithm>
#include <new>
#include <stdio.h>
#include <string.h>

#include <Autolock.h>
#include <ByteOrder.h>
#include <DeskbarPrivate.h>
#include <String.h>
#include <WindowPrivate.h>

#include "BlendRows.h"
#include "CompositorScale.h"
#include "Desktop.h"
#include "DesktopSettings.h"
#include "HWInterface.h"
#include "RenderingBuffer.h"
#include "ServerApp.h"
#include "ServerBitmap.h"
#include "ServerWindow.h"
#include "Window.h"
#include "WindowBuffer.h"
#include "WindowShape.h"
#include "compositor/BackdropBlur.h"
#include "compositor/DirectScan.h"
#include "compositor/GLESCompositor.h"
#include "compositor/TransitionLimits.h"
#include "compositor/VulkanCompositor.h"


// 60 Hz, for screens where the driver can't tell
static const bigtime_t kFrameInterval = 16667;
static const bigtime_t kActivePollDuration = 250000;
static const bigtime_t kIdlePollInterval = 50000;
static const bigtime_t kQuietPollInterval = 100000;
static const bigtime_t kQuietAfter = 2000000;
static const bigtime_t kIdleTrimDelay = 5000000;

// Drawing is shared out between at most this many threads, in about twice as
// many bands, so that one that takes longer doesn't hold the others up. Waking
// them up costs more than drawing less than kMinBandedPixels.
static const int32 kMaxDrawThreads = 8;
static const int32 kBandsPerThread = 2;
static const int32 kMinBandHeight = 16;
static const int64 kMinBandedPixels = 256 * 256;


Compositor::Compositor(Desktop* desktop, bool useGPU)
	:
	fDesktop(desktop),
	fLock("compositor"),
	fDamageLock("compositor damage"),
	fWakePending(false),
	fWakeSem(create_sem(0, "compositor wake")),
	fThread(-1),
	fQuit(false),
	fNextFrame(0),
	fUseGPU(useGPU),
	fGPU(NULL),
	fGPUFrames(0),
	fHelpSem(create_sem(0, "compositor help")),
	fHelpDoneSem(create_sem(0, "compositor help done")),
	fBandTarget(NULL),
	fBandBackground(NULL),
	fBandLayerCount(0),
	fBandCount(0),
	fNextBand(0),
	fSceneBits(NULL),
	fSceneWidth(0),
	fSceneHeight(0)
{
	// The helpers can't build this at the same time.
	WindowShape::ShadowProfile();

	system_info info;
	if (fHelpSem >= 0 && fHelpDoneSem >= 0 && get_system_info(&info) == B_OK) {
		int32 count = min_c((int32)info.cpu_count, kMaxDrawThreads) - 1;
		for (int32 i = 0; i < count; i++) {
			thread_id helper = spawn_thread(&_HelperEntry, "compositor helper",
				B_DISPLAY_PRIORITY, this);
			if (helper < 0)
				break;
			fHelpers.push_back(helper);
			resume_thread(helper);
		}
	}

	fThread = spawn_thread(&_ThreadEntry, "compositor", B_DISPLAY_PRIORITY, this);
	if (fThread >= 0)
		resume_thread(fThread);
}


Compositor::~Compositor()
{
	fQuit = true;
	delete_sem(fWakeSem);
	if (fThread >= 0) {
		status_t result;
		wait_for_thread(fThread, &result);
	}

	if (fRecoveryThread >= 0) {
		release_sem(fRecoverySem);
		status_t result;
		wait_for_thread(fRecoveryThread, &result);
	}
	if (fRecoverySem >= 0)
		delete_sem(fRecoverySem);
	delete fRetiredGPU;
	delete fGPU;
	if (fSpareArea >= 0)
		delete_area(fSpareArea);

	// Without their semaphore, the helpers quit.
	delete_sem(fHelpSem);
	delete_sem(fHelpDoneSem);
	for (size_t i = 0; i < fHelpers.size(); i++) {
		status_t result;
		wait_for_thread(fHelpers[i], &result);
	}

	for (size_t i = 0; i < fLayers.size(); i++)
		delete fLayers[i];
}


status_t
Compositor::InitCheck() const
{
	if (fWakeSem < 0)
		return fWakeSem;
	return fThread >= 0 ? B_OK : fThread;
}


bool
Compositor::HasGPU(bool* direct, bool* gles, CompositorStats* stats, CompositorEffectStats* effects)
{
	BAutolock locker(fLock);
	if (direct != NULL)
		*direct = fLastDirect;
	bool glesBackend = fGLES && !fGLES->Failed();
	if (gles)
		*gles = glesBackend;
	if (stats) {
		*stats = fStats;
		stats->resident = fGLES ? fGLES->ResidentBytes() : fGPU ? fGPU->ResidentBytes() : 0;
	}
	if (effects)
		*effects = fEffects;
	return fGPU != NULL || glesBackend;
}


bool
Compositor::CopyBitmap(WindowBuffer& window, const ServerBitmap& bitmap,
	BPoint source, BRect destination)
{
	const size_t spareSize = 32 * 1024 * 1024;
	const uint32 width = destination.IntegerWidth() + 1;
	const uint32 height = destination.IntegerHeight() + 1;
	if (!fUseGPU || uint64(width) * height < 1024 * 768 || window.Capacity() > spareSize
		|| bitmap.AreaOffset() || bitmap.Area() < 0 || bitmap.BytesPerRow() <= 0
		|| bitmap.BytesPerRow() % 4 || bitmap.Width() > bitmap.BytesPerRow() / 4
		|| !(source.x >= 0 && source.x + width <= bitmap.Width()
			&& source.y >= 0 && source.y + height <= bitmap.Height())
		|| fLock.LockWithTimeout(0) != B_OK)
		return false;

	struct Unlocker {
		BLocker& lock;
		~Unlocker() { lock.Unlock(); }
	} unlocker = {fLock};
	if (!fGPU || !fGPU->SupportsBitmapCopy() || fGPU->Failed() || fGPU->Pending())
		return false;

	// Reserve once per desktop, before the first submission. The pages
	// remain untouched unless a fence times out. Never wait for a stalled
	// GPU before letting the window draw again.
	if (fSpareArea < 0) {
		fSpareArea = create_area("bitmap copy recovery", (void**)&fSparePixels,
			B_ANY_ADDRESS, spareSize, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
		if (fSpareArea < 0)
			return false;
	}
	BRect frame = window.Frame();
	bool copied = fGPU->CopyBitmap(
		{bitmap.Area(), bitmap.Bits(), uint32(bitmap.BytesPerRow() / 4), uint32(bitmap.Height())},
		{uint32(source.x), uint32(source.y), width, height},
		{window.Area(), window.PixelAt(frame.left, frame.top),
			window.BytesPerRow() / 4, uint32(frame.IntegerHeight() + 1)},
		uint32(destination.left - frame.left), uint32(destination.top - frame.top));
	if (copied) {
		fTrimAt = system_time() + kIdleTrimDelay;
		if (++fBitmapCopies == 1 || fBitmapCopies % 600 == 0)
			debug_printf("app_server: Vulkan bitmap copy %u, %ux%u\n",
				(unsigned)fBitmapCopies, (unsigned)width, (unsigned)height);
	} else if (fGPU->Pending()) {
		window.Retire(fSpareArea, fSparePixels, destination);
		fSpareArea = -1;
		fSparePixels = NULL;
	}
	return copied;
}


// The desktop schedules this with all windows locked. Let the compositor
// release unused allocations outside that lock, before the first retry.
void
Compositor::RequestCacheTrim()
{
	if (fUseGPU) {
		fTrimAt = 0;
		release_sem(fWakeSem);
	}
}


void
Compositor::Composite(const BRegion& damage, area_id paintSource)
{
	if (damage.CountRects() == 0)
		return;

	BAutolock _(fDamageLock);
	// Only a series of paints in the same window can reuse pixels
	// from the last presentation. A scene change or repair must draw
	// everything, even if the source texture hasn't changed.
	if (!fDamage.CountRects())
		fPaintSource = paintSource;
	else if (fPaintSource != paintSource)
		fPaintSource = -1;
	fDamage.Include(&damage);
	if (!fWakePending) {
		fWakePending = true;
		release_sem(fWakeSem);
	}
}


void
Compositor::Flush()
{
	// Capture must not force an unfinished resize onto the display.
	for (int retries = 0; fDesktop->LockSingleWindow(); retries++) {
		bool retry = false;
		_CompositeDamage(NULL, NULL, NULL, &retry, retries);
		fDesktop->UnlockSingleWindow();
		if (!retry)
			break;
		snooze(250 << retries);
	}
}


void
Compositor::ScreenTaken()
{
	// Discard a frame awaiting retrace. ScreenReleased redraws everything.
	BAutolock _(fLock);
	_DiscardPending();
	fBlurredPanel = BRect();
	fOverview.Cancel();
	fTransition.Cancel();
}


// The desktop holds the window write lock. Even a rearrangement that
// reuses the same framebuffer can change the output owning each pixel.
void
Compositor::DisplaysChanged()
{
	BAutolock locker(fLock);
	_DiscardPending();
	fPendingRetrace = -1;
	fSmallUpdate = fCheckDirect = fLastDirect = false;
	fNextDirectPoll = 0;
	if (fGPU)
		fGPU->DiscardScanout();

	fTransition.Cancel();
	fTransition.Trim();
	fSnapshotTrimAt = B_INFINITE_TIMEOUT;
	fOverview.DisplaysChanged();
	fSnapPreview = BRect();
	fSwitcherFrame = BRect();
	fBlurredPanel = BRect();
	fSceneBits = NULL;
		// SceneChanged will repaint the entire new drawing buffer.
}


void
Compositor::ScreenReleased()
{
	BRegion all((BRect)fDesktop->HWInterface()->DrawingBuffer()->Bounds());
	Composite(all);
}


/*static*/ status_t
Compositor::_ThreadEntry(void* data)
{
	((Compositor*)data)->_Run();
	return B_OK;
}


void
Compositor::_Run()
{
	// The ICD may compile a pipeline or probe hardware. Do it here without
	// any desktop locks, and never in the thread that accepts applications.
	bool buffered = false;
	bigtime_t retryAt = B_INFINITE_TIMEOUT;
	int attempts = 0;
	uint64 firstFrame = 0;
	auto retryGLES = [&]() {
		const bigtime_t delays[] = {1000000, 5000000, 30000000};
		if (attempts < 3)
			retryAt = system_time() + delays[attempts++];
	};
	auto startGLES = [&]() {
		retryAt = B_INFINITE_TIMEOUT;
		GLESCompositor* gpu = new(std::nothrow) GLESCompositor;
		if (gpu && gpu->Init(buffered)) {
			BAutolock locker(fLock);
			fGLES = gpu;
			firstFrame = fStats.gpuFrames;
			if (attempts > 0)
				fEffects.recoveredGLES++;
			debug_printf("app_server: %s GLES compositor ready\n",
				buffered ? "buffered" : "V3D");
		} else {
			if (gpu && gpu->CanRecover())
				retryGLES();
			delete gpu;
		}
	};
	if (fUseGPU) {
		BString path;
		fDesktop->HWInterface()->GetAccelerantPath(path);
		buffered = path.EndsWith("/rk3588_display.accelerant");
		if (buffered || path.EndsWith("/rpi_display.accelerant"))
			startGLES();
	}
	if (fUseGPU && !fGLES) {
		VulkanCompositor* gpu = new(std::nothrow) VulkanCompositor;
		if (gpu != NULL && gpu->Init()) {
			retryAt = B_INFINITE_TIMEOUT;
			_InstallGPU(gpu);
		} else if (gpu != NULL && (gpu->CanRecover() || gpu->CanPollFence())) {
			retryAt = B_INFINITE_TIMEOUT;
			BAutolock locker(fLock);
			_RetireGPU(gpu);
		} else
			delete gpu;
	}
	if (!HasGPU())
		debug_printf("app_server: CPU compositor\n");

	bigtime_t pollInterval = B_INFINITE_TIMEOUT;
	int retries = 0;
	while (!fQuit) {
		// Reuse the damage semaphore for one idle wake. A visible direct
		// client already wakes us more frequently and keeps its own cadence.
		bigtime_t wait = pollInterval;
		if (fGLES && fGLES->Pending()) {
			BAutolock locker(fLock);
			BRegion repaint;
			if (fGLES->CompletedLate(repaint)) {
				fEffects.lateGLES++;
				if (fTrimAt == B_INFINITE_TIMEOUT)
					fTrimAt = system_time() + kIdleTrimDelay;
				Composite(repaint);
			} else
				wait = std::min<bigtime_t>(wait, 100000);
		}
		if (fGLES && !fGLES->Pending() && fGLES->Failed()) {
			GLESCompositor* retired;
			{
				BAutolock locker(fLock);
				// Independent outages on a working device get a new
				// retry budget. Keep backing off on repeated early loss.
				if (fStats.gpuFrames - firstFrame >= 60)
					attempts = 0;
				retired = fGLES;
				fGLES = NULL;
				fLastDirect = false;
			}
			delete retired;
			debug_printf("app_server: GLES context failed, using CPU\n");
			retryGLES();
		}
		if (retryAt != B_INFINITE_TIMEOUT) {
			if (system_time() >= retryAt) {
				startGLES();
				continue;
			}
			wait = std::min(wait, std::max<bigtime_t>(0, retryAt - system_time()));
		}
		bigtime_t trimAt = std::min(fTrimAt.load(), fSnapshotTrimAt.load());
		if (trimAt != B_INFINITE_TIMEOUT)
			wait = std::min(wait, std::max<bigtime_t>(0, trimAt - system_time()));
		status_t status = acquire_sem_etc(fWakeSem, 1, B_RELATIVE_TIMEOUT, wait);
		if (status == B_INTERRUPTED)
			continue;
		if (status != B_OK && status != B_TIMED_OUT && status != B_WOULD_BLOCK)
			break;

		// The desktop may have requested immediate cleanup while we
		// slept. Ordinary CPU draws leave the idle deadline unchanged.
		trimAt = std::min(fTrimAt.load(), fSnapshotTrimAt.load());
		if (trimAt != B_INFINITE_TIMEOUT && system_time() >= trimAt) {
			BAutolock locker(fLock);
			// Continued GPU use should not retain a workspace snapshot.
			if (fSnapshotTrimAt <= trimAt || fTrimAt == 0) {
				fTransition.Trim();
				fSnapshotTrimAt = B_INFINITE_TIMEOUT;
			}
			// A synchronous capture or bitmap copy may have reset the
			// deadline while we slept. Both update it under this lock.
			if (fTrimAt == trimAt) {
				fTrimAt = B_INFINITE_TIMEOUT;
				if (fGPU && !fPendingPresent.CountRects())
					fGPU->TrimIdle(pollInterval != B_INFINITE_TIMEOUT);
				if (fGLES && !fGLES->Failed() && !fPendingPresent.CountRects())
					fGLES->Trim();
			}
			if (status != B_OK && pollInterval == B_INFINITE_TIMEOUT)
				continue;
		}

		sem_id retrace = -1;
		bool pending = false;
		bool pace = false;
		bool retry = false;
		if (fDesktop->LockSingleWindow()) {
			pending = _CompositeDamage(&pollInterval, &pace, &retrace, &retry, retries);
			fDesktop->UnlockSingleWindow();
		}
		if (retry) {
			// Give the painter a chance to finish outside all desktop
			// locks. Four delays total 3.75 ms, six total 15.75 ms.
			snooze(250 << retries);
			retries++;
			continue;
		}
		retries = 0;
		// Wait for the next poll on the wake semaphore so ordinary
		// damage can interrupt the wait. A pending direct frame always
		// needs its own retrace.
		if (!pending && !pace) {
			if (pollInterval == 0)
				pollInterval = kFrameInterval;
			continue;
		}
		// CPU frames are already queued for the display flush. A direct
		// frame waits in VRAM. Hold no desktop locks across the blank.
		if (pending)
			fDesktop->HWInterface()->WaitForPendingFlush(kFrameInterval);
		_WaitForFrame(retrace);
		if (pending && fDesktop->LockSingleWindow()) {
			{
				BAutolock locker(fLock);
				_PresentPending();
			}
			fDesktop->UnlockSingleWindow();
		}
	}
	// Tear down EGL on the same thread that made it current.
	GLESCompositor* glesBackend;
	{
		BAutolock locker(fLock);
		glesBackend = fGLES;
		fGLES = NULL;
	}
	delete glesBackend;
}


// The driver and pipeline are initialized without desktop locks.
void
Compositor::_InstallGPU(VulkanCompositor* gpu)
{
	BString path;
	fDesktop->HWInterface()->GetAccelerantPath(path);
	accelerant_device_info device = {};
	bool kms = path.EndsWith("/amdgpu_kms.accelerant")
		&& fDesktop->HWInterface()->GetDeviceInfo(&device) == B_OK;
	bool intel = kms && gpu->SupportsIntelScanout() && !strcmp(device.chipset, "i915");
	bool amd = kms && gpu->SupportsAMDScanout() && !strcmp(device.chipset, "amdgpu");
	BAutolock locker(fLock);
	fTryScanout = intel || amd || path.EndsWith("/nvidia_rm.accelerant");
	fGPUFrames = fDirectFrames = 0;
	fGPU = gpu;
	debug_printf("app_server: Vulkan compositor on %s\n", gpu->Name());
}


// Called under the desktop read lock and fLock, with the display unlocked.
// A failed submission can invalidate the entire imported display, including
// pixels outside the damage. Rebuild it from window buffers immediately.
void
Compositor::_FallbackToCPU()
{
	_RetireGPU(fGPU);
	fGPU = NULL;
	fTransition.Trim();
	fSnapshotTrimAt = B_INFINITE_TIMEOUT;
	fTrimAt = B_INFINITE_TIMEOUT;
	_DiscardPending();
	fPendingRetrace = -1;
	fSmallUpdate = fCheckDirect = fLastDirect = fTryScanout = false;
	fBlurredPanel = BRect();

	RenderingBuffer* target = fDesktop->HWInterface()->DrawingBuffer();
	if (target)
		_Composite(BRegion((BRect)target->Bounds()), false);
}


// Called under fLock, including when the initial warm-up fails. CPU
// rendering can continue while the worker releases the old allocations.
void
Compositor::_RetireGPU(VulkanCompositor* gpu)
{
	fRetiredGPU = gpu;
	const char* reason = gpu->CanPollFence() ? "fence timed out" : gpu->DeviceLost() ? "device lost"
		: gpu->OutOfMemory() ? "out of memory" : "compositor failed";
	debug_printf("app_server: Vulkan %s, using CPU\n", reason);

	// Even destroying a failed device can take time. Hand it off without
	// holding up drawing or screen capture. At most one device is retired
	// at once, since only this worker can install its replacement.
	if (fRecoveryThread < 0) {
		fRecoverySem = create_sem(0, "compositor recovery");
		if (fRecoverySem >= 0) {
			fRecoveryThread = spawn_thread(&_RecoveryEntry, "compositor recovery",
				B_NORMAL_PRIORITY, this);
			if (fRecoveryThread >= 0)
				resume_thread(fRecoveryThread);
		}
	}
	if (fRecoveryThread >= 0)
		release_sem(fRecoverySem);
}


/*static*/ status_t
Compositor::_RecoveryEntry(void* data)
{
	((Compositor*)data)->_RecoverGPU();
	return B_OK;
}


void
Compositor::_RecoverGPU()
{
	// Do not restart a broken driver forever just because it passes
	// warm-up. Only a sustained run of real frames renews the budget.
	const bigtime_t delays[] = { 250000, 1000000, 4000000 };
	size_t attempt = 0;
	auto retireFence = [&](VulkanCompositor* gpu) {
		bigtime_t delay = 100000;
		while (gpu->CanPollFence() && !fQuit) {
			if (gpu->PollFence()) {
				debug_printf("app_server: late Vulkan fence retired\n");
				// A late display copy could overwrite the CPU repaint,
				// even if no replacement device can be started.
				if (fDesktop->LockSingleWindow()) {
					_RedrawScreen();
					fDesktop->UnlockSingleWindow();
				}
				return;
			}
			if (!gpu->CanPollFence())
				return;
			status_t status = acquire_sem_etc(fRecoverySem, 1, B_RELATIVE_TIMEOUT, delay);
			if (status != B_TIMED_OUT && status != B_INTERRUPTED)
				return;
			delay = std::min<bigtime_t>(delay * 2, 1000000);
		}
	};
	while (!fQuit) {
		status_t status = acquire_sem(fRecoverySem);
		if (status == B_INTERRUPTED)
			continue;
		if (status != B_OK || fQuit)
			return;

		VulkanCompositor* retired;
		{
			BAutolock locker(fLock);
			retired = fRetiredGPU;
			fRetiredGPU = NULL;
			if (uint64(fGPUFrames) + fDirectFrames >= 60)
				attempt = 0;
		}
		// Release scarce memory before the first delay. A failed wait
		// can also report OOM, but leaves the submission unconfirmed.
		retireFence(retired);
		bool retry = retired->CanRecover();
		delete retired;
		if (!retry)
			return;

		while (attempt < B_COUNT_OF(delays) && !fQuit) {
			bigtime_t deadline = system_time() + delays[attempt++];
			do {
				status = acquire_sem_etc(fRecoverySem, 1, B_ABSOLUTE_TIMEOUT,
					deadline);
			} while (status == B_INTERRUPTED);
			if (status != B_TIMED_OUT || fQuit)
				return;

			VulkanCompositor* gpu = new(std::nothrow) VulkanCompositor;
			if (gpu != NULL && gpu->Init()) {
				_InstallGPU(gpu);
				if (fDesktop->LockSingleWindow()) {
					_RedrawScreen();
					fDesktop->UnlockSingleWindow();
				}
				break;
			}
			if (gpu != NULL)
				retireFence(gpu);
			bool pending = gpu != NULL && gpu->Pending();
			delete gpu;
			if (pending)
				return;
		}
	}
}


void
Compositor::_WaitForFrame(sem_id retrace)
{
	status_t status = retrace >= 0
		? acquire_sem_etc(retrace, 1, B_RELATIVE_TIMEOUT, kFrameInterval)
		: fDesktop->HWInterface()->WaitForRetrace(kFrameInterval);
	if (status == B_OK || status == B_TIMED_OUT)
		return;
	if (system_time() < fNextFrame)
		snooze_until(fNextFrame, B_SYSTEM_TIMEBASE);
	fNextFrame = system_time() + kFrameInterval;
}


// On a buffered desktop the drawing buffer itself is a baseline for
// unobstructed, opaque pixels. No snapshot or GPU upload is needed.
// Leave shadows, overlapping layers and transformed pixels to the normal
// damage path. Never consume damage explicitly queued by a client.
// Return true when a change was observed or we have no usable baseline.
bool
Compositor::_TrimDirectDamage(Window* window, int32 workspace, BRegion& pixels)
{
	HWInterface* interface = fDesktop->HWInterface();
	const WindowBuffer& buffer = window->BufferInterface()->Buffer();
	if (!buffer.HasScreenLayout() || !interface->LockParallelAccess())
		return true;
	RenderingBuffer* target = interface->IsDoubleBuffered() ? interface->BackBuffer() : NULL;
	if (!target || !target->Bits()
		|| (target->ColorSpace() != B_RGB32 && target->ColorSpace() != B_RGBA32)) {
		interface->UnlockParallelAccess();
		return true;
	}

	BRegion visible(pixels);
	visible.IntersectWith(&window->Shape().OpaqueRegion());
	BRegion bounds(buffer.Frame() & (BRect)target->Bounds());
	visible.IntersectWith(&bounds);
	bool changed = false;
	for (Window* above = window->NextWindow(workspace); above && visible.CountRects();
			above = above->NextWindow(workspace)) {
		if (above->IsHidden())
			continue;
		// The mirror cannot identify writes through a translucent layer.
		// Keep checking those clients at the active rate.
		if ((above->CompositeAlpha() != 255 || above->IsTransparent())
			&& visible.Intersects(above->CompositeRegion().Frame()))
			changed = true;
		visible.Exclude(above->Shape().Bounds());
	}
	// A previously covered window may have been presented directly.
	// Compare against those pixels only after refreshing the CPU mirror.
	interface->RefreshStale(visible);
	// A direct client can write the exact RGB value of its previous
	// filtered output. Compare in presentation space, including under a
	// sheet. Keep an entire filtered rectangle on its first difference.
	bigtime_t now = system_time();
	if (window->HasEffects(now)) {
		std::vector<ColorRegion> regions;
		window->GetColorRegions(visible, regions, now);
		for (const ColorRegion& part : regions) {
			visible.Exclude(&part.region);
			for (int32 i = 0; i < part.region.CountRects(); i++) {
				clipping_rect r = part.region.RectAtInt(i);
				bool dirty = false;
				uint64 compared = 0;
				for (int32 y = r.top; y <= r.bottom && !dirty; y++) {
					const uint32* src = (const uint32*)buffer.PixelAt(r.left, y);
					const uint32* dst = (const uint32*)((const uint8*)target->Bits()
						+ y * target->BytesPerRow()) + r.left;
					for (int32 x = r.left; x <= r.right; x++) {
						compared += 4;
						if ((part.color.Apply(*src++) ^ *dst++) & 0xffffff) {
							dirty = true;
							break;
						}
					}
				}
				fStats.compared += compared;
				if (dirty)
					changed = true;
				else
					pixels.Exclude(part.region.RectAt(i));
			}
		}
	}
	// On the Pi 4 a single reader already saturates the memory
	// bandwidth available to the mirror scan (see --mirror-bench).
	for (int32 i = 0; i < visible.CountRects(); i++) {
		clipping_rect r = visible.RectAtInt(i);
		DirectScan::Rect clip = {uint32(r.left), uint32(r.top),
			uint32(r.right - r.left + 1), uint32(r.bottom - r.top + 1)};
		fStats.compared += uint64(clip.width) * clip.height * 4;
		DirectScan::Rect dirty = VulkanCompositor::CompareRows(target->Bits(),
			target->BytesPerRow(), buffer.Bits(), buffer.BytesPerRow(), clip);
		pixels.Exclude(visible.RectAt(i));
		if (dirty.width) {
			pixels.Include(BRect(dirty.x, dirty.y, dirty.x + dirty.width - 1,
				dirty.y + dirty.height - 1));
			changed = true;
		}
	}
	interface->UnlockParallelAccess();
	return changed;
}


bool
Compositor::_CompositeDamage(bigtime_t* pollInterval, bool* pace, sem_id* retrace,
	bool* retry, int retries)
{
	// A synchronous capture must also wait for damage already being drawn.
	BAutolock locker(fLock);
	BRegion damage;
	{
		BAutolock _(fDamageLock);
		if (fPaintSource != fOpaquePaint.key || !pollInterval)
			fOpaquePaint.key = -1;
		damage = fDamage;
		fDamage.MakeEmpty();
		fWakePending = false;
	}

	// An application can update a direct buffer without notifying us. Poll
	// while it is visible, but do not turn polling into permanent damage.
	// Keep queued damage separate while polling. A small view update
	// must not pull an unchanged direct client on another output into
	// the frame and force a buffered copy across both displays.
	_PresentPending();
	fPolled.clear();
	// Animating a shadow leaves occlusion and direct-client polling intact.
	bool simple = !fTransition.Active() && !fDesktopStart && fSwitcherToken < 0;
	// Large V3D frames use CPU bands, so an old upload may no longer
	// describe the displayed pixels even after a small Vulkan frame.
	bool buffered = !fGPU || fGPU->IsV3D();
	bool check = fCheckDirect && !buffered && (simple || !damage.CountRects());
	// Additional readers helped on the Framework APU, but cost more
	// aggregate CPU on Iris Xe. Keep quiet polling on one core too.
	unsigned scanHelpers = 0;
#if defined(__x86_64__)
	if (check && fGPU->SupportsAMDScanout() && !fGPU->IsDiscrete()
		&& __builtin_cpu_supports("avx2")
		&& (damage.CountRects() || system_time() - fLastDirectChange <= kActivePollDuration))
		scanHelpers = fHelpers.size();
#endif
	BRegion edits;
	BRegion direct;
	BRegion covered;
	bool skippedDirect = false;
	bool polling = false;
	bool changed = false;
	// A quiet direct client has its own deadline. Give a queued update
	// priority for at most one extra refresh, even if more updates arrive.
	// Synchronous captures always check for unannounced writes.
	bool defer = (buffered || check) && simple && pollInterval && fNextDirectPoll != 0
		&& system_time() < fNextDirectPoll + (buffered && damage.CountRects()
			? kFrameInterval : 0);
	// Stagger large idle mirror comparisons. Never limit a synchronous
	// capture, an active writer, or the damage already queued by a view.
	bool stagger = buffered && simple && !defer && pollInterval
		&& system_time() - fLastDirectChange > kActivePollDuration;
	if (stagger)
		fLowerHalf = !fLowerHalf;
	WindowList& windows = fDesktop->CurrentWindows();
	int32 workspace = fDesktop->CurrentWorkspace();
	for (Window* window = windows.LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		if (fOverview.Active())
			break;
		if (fDesktopShown && !Revealed(window))
			continue;
		if (window->IsHidden() || !window->IsBufferReady()
			|| window->TopLayerStackWindow() != window)
			continue;

		// Don't sample a new window size between the server's background
		// clear and the client's EndUpdate. Retry outside the desktop
		// locks, including for a simultaneous capture. Limit the wait to
		// one refresh, even if the client stops responding.
		bigtime_t resize = window->ResizeStarted();
		if (resize && simple && retry && retries < 6
			&& system_time() - resize < kFrameInterval
			&& damage.Intersects(window->Shape().Bounds())) {
			Composite(damage);
			*retry = true;
			return false;
		}

		// A direct window owns its whole buffer even behind other windows.
		// Only opaque pixels can hide changes. Keep the backdrop live under
		// transparent windows, menus, rounded edges and animated layers.
		BRegion pixels;
		if (window->ServerWindow()->IsDirectlyAccessing()) {
			pixels = window->DirectRegion();
			pixels.Exclude(&covered);
		}
		if (simple && window->CompositeAlpha() == 255 && !window->IsTransparent()
			&& window->Feel() != kMenuWindowFeel)
			covered.Include(&window->Shape().OpaqueRegion());
		if (!pixels.CountRects())
			continue;
		// A direct client outside the live cards cannot change the frozen
		// backdrop. Avoid comparing or uploading its full buffer each frame.
		if (fBlurredPanel.IsValid() && fSwitcherToken >= 0
			&& fBlurredBounds.Contains(pixels.Frame())
			&& std::none_of(fSwitcherSlots.begin(), fSwitcherSlots.end(),
				[window](const SwitcherSlot& slot) {
					return slot.token == window->ServerWindow()->ServerToken();
				})) {
			skippedDirect = true;
			continue;
		}
		polling = true;
		if (buffered && simple && !fSnapPreview.IsValid() && !fDesktopShown
			&& window->CompositeAlpha() == 255 && !window->IsTransparent()
			&& window->Feel() != kMenuWindowFeel) {
			if (defer)
				continue;
			// A move exposes stale pixels in the mirror. They will be
			// repainted anyway and do not imply the client is active.
			pixels.Exclude(&damage);
			if (stagger) {
				BRect half = window->DirectRegion().Frame();
				int32 height = half.IntegerHeight() + 1;
				if (int64(half.IntegerWidth() + 1) * height >= 1024 * 1024 && height >= 2) {
					if (fLowerHalf)
						half.top += height / 2;
					else
						half.bottom = half.top + height / 2 - 1;
					BRegion band(half);
					pixels.IntersectWith(&band);
				}
			}
			if (!pixels.CountRects())
				continue;
			changed |= _TrimDirectDamage(window, workspace, pixels);
			if (!pixels.CountRects())
				continue;
		} else if (buffered)
			changed = true;
		direct.Include(&pixels);
		if (!check)
			continue;
		const WindowBuffer& buffer = window->BufferInterface()->Buffer();
		BRect frame = buffer.Frame();
		BRect dirty;
		if (!buffer.HasScreenLayout() || !frame.IsValid()) {
			check = false;
			continue;
		}
		// Until the next quiet poll, only compare source pixels requested
		// by this frame. Keep the empty entry for an unrelated window:
		// Surface() must not consume a concurrent write outside the damage.
		if (defer)
			pixels.MakeEmpty();
		// The same buffer holds decorations outside DirectRegion().
		// Compare requested updates there too, without acknowledging
		// any unpresented writes elsewhere in the buffer.
		if (damage.Intersects(frame)) {
			BRegion requested(frame);
			requested.IntersectWith(&damage);
			pixels.Include(&requested);
		}
		for (int32 i = 0; i < pixels.CountRects(); i++) {
			BRect r = pixels.RectAt(i) & frame;
			if (!r.IsValid())
				continue;
			VulkanCompositor::PresentRect clip = {uint32(r.left - frame.left),
				uint32(r.top - frame.top), uint32(r.IntegerWidth() + 1),
				uint32(r.IntegerHeight() + 1)};
			VulkanCompositor::PresentRect diff;
			DirectScan scan(*fGPU, buffer.Area(), buffer.PixelAt(frame.left, frame.top),
				frame.IntegerWidth() + 1, frame.IntegerHeight() + 1,
				buffer.BytesPerRow(), clip, scanHelpers);
			_RunDirectScan(scan);
			if (!scan.Result(diff)) {
				check = false;
				break;
			}
			if (diff.width) {
				BRect part(diff.x, diff.y, diff.x + diff.width - 1,
					diff.y + diff.height - 1);
				dirty = dirty.IsValid() ? dirty | part : part;
			}
		}
		fPolled.push_back({window, dirty});
		if (dirty.IsValid())
			edits.Include(dirty.OffsetByCopy(frame.LeftTop()));
	}

	// Transitions and live previews sample transformed coordinates.
	// Detect idle frames as usual, then refresh the complete source.
	if (!check || (!simple && edits.CountRects())) {
		fPolled.clear();
		edits = direct;
	}
	bool pollOnly = !damage.CountRects();
	if (edits.CountRects()) {
		damage.Include(&edits);
		// Shadows and rounded edges still need repainting on a poll,
		// but are not themselves evidence of a new direct write.
		if (!buffered || changed)
			fLastDirectChange = system_time();
	}
	if (pollInterval != NULL) {
		// Active clients run at retrace. After a quiet quarter second,
		// sample less often. Real damage always wakes the semaphore.
		bigtime_t now = system_time();
		if (!polling) {
			fNextDirectPoll = 0;
			*pollInterval = skippedDirect ? kIdlePollInterval : B_INFINITE_TIMEOUT;
		} else if (now - fLastDirectChange <= kActivePollDuration) {
			fNextDirectPoll = 0;
			*pollInterval = 0;
		} else {
			// Back off only after sustained inactivity. Repaints still
			// wake immediately and captures always inspect the buffer.
			if (!defer) {
				bool quiet = now - fLastDirectChange > kQuietAfter;
				fNextDirectPoll = now + (quiet ? kQuietPollInterval : kIdlePollInterval);
			}
			*pollInterval = std::max<bigtime_t>(0, fNextDirectPoll - now);
		}
	}
	if (damage.CountRects()) {
		bool bufferedOnly = fGLES ? !fLastDirect : !fGPU || fDirectFrames == 0;
		bool previousSmall = fSmallUpdate;
		fSmallUpdate = false;
		fCheckDirect = false;
		bool ordinaryGLES = fGLES && simple && !pollOnly && !changed
			&& !fDesktopShown && !fOverview.Active();
		if (!ordinaryGLES || polling)
			fOpaquePaint.key = -1;
		// A newly visible V3D window can still be painting after
		// the four short retries. A slide has the previous frame
		// on screen and can afford up to one refresh in delays.
		bool slide = fGLES && !fGLES->Buffered() && fTransition.Sliding();
		bool canRetry = slide ? retries < 6 : ordinaryGLES && retries < 4;
		_Composite(damage, true, pollInterval && canRetry ? retry : NULL);
		if (pace) {
			// A buffered desktop already coalesces view updates in
			// the display flush at retrace. Direct presentation can
			// alternate with CPU repair during a resize. Keep pacing
			// the first CPU frame, then let small updates join that
			// flush if the direct clients were checked and quiet.
			bool small = previousSmall && fSmallUpdate && (!polling || fCheckDirect);
			bool ordinary = (bufferedOnly || small) && !pollOnly && simple
				&& !fOverview.Active() && !changed;
			bool idlePoll = pollOnly && stagger && !changed;
			*pace = fFocusToken >= 0 || fAnimatingEffects || !(ordinary || idlePoll)
				|| !fDesktop->HWInterface()->IsFlushingAtRetrace();
		}
		fPolled.clear();
	}
	if (pollInterval == NULL)
		_PresentPending();
	if (retrace && fPendingPresent.CountRects())
		*retrace = fPendingRetrace;

	return fPendingPresent.CountRects() != 0;
}


void
Compositor::_RecordFrame(bigtime_t start, bool gpu)
{
	uint64 elapsed = system_time() - start;
	fStats.lastMicros = elapsed;
	fStats.totalMicros += elapsed;
	fStats.maxMicros = std::max(fStats.maxMicros, elapsed);
	if (elapsed > uint64(kFrameInterval))
		fStats.overBudget++;
	if (gpu) {
		fStats.gpuFrames++;
		fStats.uploaded += fGLES ? fGLES->Uploaded() : fGPU->Uploaded();
		if (fTransition.Sliding())
			fStats.gpuSlides++;
	} else {
		fOpaquePaint.key = -1;
		fStats.cpuFrames++;
		fStats.fallback[fReason]++;
	}
}


/*!	The window lock must be held at least for reading. */
void
Compositor::_Composite(const BRegion& damage, bool useGPU, bool* retry)
{
	if (damage.CountRects() == 0)
		return;

	if (fDesktop->IsDirectScreenLocked())
		return;

	::HWInterface* interface = fDesktop->HWInterface();
	if (!interface->LockParallelAccess())
		return;

	RenderingBuffer* target = interface->DrawingBuffer();

	if (target == NULL || target->Bits() == NULL
		|| (target->ColorSpace() != B_RGB32 && target->ColorSpace() != B_RGBA32)) {
		interface->UnlockParallelAccess();
		return;
	}

	bigtime_t start = system_time();
	bool accelerated = false;
	if (useGPU)
		fReason = fGPU || (fGLES && !fGLES->Failed())
			? CompositorStats::kEffects : CompositorStats::kUnavailable;
	BRegion remaining(damage);
	BRegion bounds((BRect)target->Bounds());
	remaining.IntersectWith(&bounds);

	BRegion screenDamage(remaining);
	if (fSnapPreview.IsValid())
		screenDamage.Include(fSnapPreview & bounds.Frame());

	if (fOverview.Active()) {
		fBlurredPanel = BRect();
		fTransition.Cancel();
		std::vector<Window*> windows;
		BRegion update;
		if (fOverview.Prepare(fDesktop, target, windows, update, !useGPU)) {
			if (!update.CountRects()) {
				interface->UnlockParallelAccess();
				return;
			}
			fBandTarget = target;
			uint32 commands = 0;
			if (useGPU && fGLES && !fGLES->Failed())
				accelerated = _DrawGLES(update, {}, &windows);
			if (useGPU && fGPU)
				accelerated = fOverview.Draw(target, windows, update, fGPU, commands)
					&& _FinishVulkan(update, commands);
			if (!accelerated) {
				if (fGPU && fGPU->Failed()) {
					interface->UnlockParallelAccess();
					_FallbackToCPU();
					return;
				}
				fOverview.Draw(target, windows, update, NULL, commands);
			}
			fEffects.overview.Count(accelerated);
			_RecordFrame(start, accelerated);
			if (!fPendingPresent.CountRects())
				interface->InvalidateRegion(update);
			interface->UnlockParallelAccess();
			if (fOverview.Animating())
				Composite(bounds);
			return;
		}
		fOverview.Close();
		Composite(bounds); // Resume direct-client polling on the next frame.
		remaining = screenDamage = bounds;
	}

	if (useGPU && fTransition.WaitingForWorkspace(fDesktop)) {
		// Prepare outgoing tiles during the first two paint waits.
		// Leave window buffers and display pixels alone. The next
		// frame rechecks the generation.
		uint32 generation;
		bool preload = fGLES && find_thread(NULL) == fThread && !fGLES->Buffered()
			&& !fPendingPresent.CountRects() && !fGLES->Pending()
			&& interface->CanPresentDirect(generation, false, bounds, NULL);
		interface->UnlockParallelAccess();
		if (preload && fTransition.PreloadSlide(*fGLES, generation, start + kFrameInterval)) {
			fStats.uploaded += fGLES->Uploaded();
			fTrimAt = system_time() + kIdleTrimDelay;
		}
		Composite(bounds);
		return;
	}
	DesktopTransition::ScaledLayers scaled;
	fTransition.Prepare(fDesktop, target, screenDamage, scaled);
	// Until a restore has visible pixels, a GLES round trip for just
	// the background can cost several refreshes and stall the painter.
	// Carry all damage forward, except during synchronous capture.
	if (useGPU && fGLES && !fGLES->Failed() && scaled.empty() && find_thread(NULL) == fThread
		&& fTransition.DeferRestoreAtAnchor()) {
		interface->UnlockParallelAccess();
		Composite(screenDamage);
		return;
	}
	_PrepareDesktop(screenDamage, (BRect)target->Bounds(), scaled);
	Window* focus = fDesktop->FocusWindow();
	fFocusShadow = 255;
	if (fFocusToken >= 0 && focus && focus->ServerWindow()->ServerToken() == fFocusToken
		&& focus->Shape().HasShadow()) {
		// Keep opaque client pixels opaque, even on the first frame after
		// raising a window. Only the shadow changes during the focus cue.
		BRegion shadow(focus->Shape().ShadowFrame() & bounds.Frame());
		shadow.Exclude(&focus->Shape().OpaqueRegion());
		screenDamage.Include(&shadow);
		float t = (system_time() - fFocusStart) / 100000.0f;
		if (t < 1 && !fTransition.Active() && !fDesktopStart && !fDesktopShown
			&& shadow.CountRects()) {
			fFocusShadow = uint8(255 - 64 * (1 - t) * (1 - t));
			Composite(shadow);
		}
	}
	if (fFocusShadow == 255)
		fFocusToken = -1;

	BRect backdrop;
	Window* panel = _PrepareSwitcher(target, screenDamage, scaled, !useGPU, backdrop);

	// Freeze just the monitor behind the switcher. Edits on other
	// displays must keep reaching the screen, including direct writes.
	bool blur = panel && (!useGPU || fBlurredPanel != fSwitcherFrame
		|| fBlurredBounds != backdrop);
	if (blur || (!panel && fBlurredPanel.IsValid())) {
		if (fBlurredPanel.IsValid())
			screenDamage.Include(fBlurredBounds & bounds.Frame());
		if (blur)
			screenDamage.Include(backdrop);
	} else if (panel) {
		BRegion outside(screenDamage);
		outside.Exclude(backdrop);
		screenDamage.IntersectWith(&panel->Shape().OpaqueRegion());
		screenDamage.Include(&outside);
	}
	fBlurredPanel = panel ? fSwitcherFrame : BRect();
	fBlurredBounds = backdrop;
	if (!screenDamage.CountRects()) {
		interface->UnlockParallelAccess();
		return;
	}
	std::vector<Glass> glass;
	BRect original = screenDamage.Frame();
	if (blur)
		glass.push_back({panel, backdrop, true});
	if ((!panel || backdrop != bounds.Frame()) && !fTransition.Active() && !fDesktopStart)
		_PrepareGlass(screenDamage, bounds.Frame(), glass);

	// For a small edit in one frosted surface, present only affected
	// pixels. The five-tap filter plus bilinear reconstruction can reach
	// three 8-pixel tiles on each side. Render another three for sampling
	// and align them to the original grid, so the result never shimmers.
	BRegion publish;
	Glass* cropped = NULL;
	BRect full;
	if (useGPU && (fGPU || fGLES) && !panel && original.IsValid() && !fSnapPreview.IsValid()) {
		for (Glass& entry : glass) {
			if (!entry.active)
				continue;
			if (cropped || !entry.frame.Contains(original)) {
				cropped = NULL;
				break;
			}
			cropped = &entry;
		}
		if (cropped) {
			full = cropped->frame;
			auto snap = [](float value, float origin) {
				return origin + 8 * floorf((value - origin) / 8);
			};
			BRect aligned(snap(original.left, full.left), snap(original.top, full.top),
				snap(original.right, full.left) + 7, snap(original.bottom, full.top) + 7);
			publish.Set(aligned.InsetByCopy(-24, -24) & full);
			cropped->frame = aligned.InsetByCopy(-48, -48) & full;
			screenDamage.Set(cropped->frame);
		}
	}
	remaining = screenDamage;
	BPoint offset = fTransition.Offset();
	if (offset.x != 0 || offset.y != 0) {
		BRegion visible(bounds);
		visible.OffsetBy(-offset.x, -offset.y);
		remaining.IntersectWith(&visible);
	} else if (glass.empty() && fTransition.Active())
		fTransition.ExcludeCovered(remaining, scaled);
	_BuildLayers(target, remaining, glass.empty() ? NULL : &glass);
	const BRegion& damageToPresent = cropped ? publish : screenDamage;
	if (useGPU && ((fGLES && !fGLES->Failed() && !fSnapPreview.IsValid()
			&& _DrawGLES(damageToPresent, scaled))
		|| (fGPU && _DrawVulkan(damageToPresent, scaled)))) {
		accelerated = true;
		if (cropped)
			screenDamage = publish;
	} else {
		if (fGPU && fGPU->Failed()) {
			interface->UnlockParallelAccess();
			_FallbackToCPU();
			return;
		}
		// Taking the CPU path mid-paint can expose an erased background
		// until the painter invalidates the finished content. Retry only
		// before uploading any window, never for a synchronous capture.
		// Slides acquire all incoming buffers before Begin(), so the
		// upload count still belongs to the previous frame or preload.
		if (retry && fGLES && fReason == CompositorStats::kBusy && !fBandHasBlur
			&& (fTransition.Sliding() || fGLES->Uploaded() == 0)) {
			if (fTransition.Sliding())
				fTransition.RetrySlide();
			interface->UnlockParallelAccess();
			Composite(screenDamage, fOpaquePaint.key);
			*retry = true;
			return;
		}
		// The CPU path draws into the live mirror. Never leave temporary
		// filter margins there if the GPU was unable to submit the frame.
		if (cropped) {
			cropped->frame = full;
			remaining = screenDamage = full;
			_BuildLayers(target, remaining, &glass);
		}
		_DrawGlassBands(screenDamage, remaining, scaled);
		_DrawSnapPreview(target, NULL);
	}
	if (fTransition.Sliding())
		fEffects.slide.Count(accelerated);
	else if (fTransition.ScalingSnapshot() || !scaled.empty())
		fEffects.scale.Count(accelerated);
	if (fBandHasBlur)
		fEffects.blur.Count(accelerated);
	if (fBandHasColor)
		fEffects.color.Count(accelerated);
	_RecordFrame(start, accelerated);
	if (!fPendingPresent.CountRects())
		interface->InvalidateRegion(screenDamage);

	interface->UnlockParallelAccess();
	if (fTransition.Active())
		Composite(BRegion(fTransition.Frame()));
}


void
Compositor::SetSnapPreview(BRect frame)
{
	if (frame == fSnapPreview)
		return;
	BRegion dirty;
	if (fSnapPreview.IsValid())
		dirty.Include(fSnapPreview);
	if (frame.IsValid())
		dirty.Include(frame);
	fSnapPreview = frame;
	Composite(dirty);
}


bool
Compositor::_DrawSnapPreview(RenderingBuffer* target, VulkanCompositor* gpu)
{
	BRect frame = fSnapPreview & (BRect)target->Bounds();
	if (!frame.IsValid())
		return true;
	const uint32 color = 0xffffce43;
	const uint32 alpha = 56;
	int32 edge = (int32)ceilf(2 * fDesktop->HWInterface()->RenderScaleFactor());
	if (gpu) {
		VulkanCompositor::Draw draw = {};
		draw.op = VulkanCompositor::SCALE;
		draw.alpha = alpha;
		draw.pitch = draw.table = draw.count = 1;
		if (!gpu->Surface(UINT64_MAX - 3, 1, &color, 1, 1, 4, draw.offset))
			return false;
		auto rect = [&](BRect r) {
			if (!r.IsValid())
				return true;
			draw.x = (int32)r.left;
			draw.y = (int32)r.top;
			draw.width = r.IntegerWidth() + 1;
			draw.height = r.IntegerHeight() + 1;
			return gpu->Dispatch(draw);
		};
		gpu->Barrier();
		if (!rect(frame))
			return false;
		gpu->Barrier();
		draw.op = VulkanCompositor::FILL;
		draw.color = color;
		BRegion border(frame);
		border.Exclude(frame.InsetByCopy(edge, edge));
		for (int32 i = 0; i < border.CountRects(); i++) {
			if (!rect(border.RectAt(i)))
				return false;
		}
		return true;
	}
	BRect inside = frame.InsetByCopy(edge, edge);
	for (int32 y = frame.top; y <= frame.bottom; y++) {
		uint32* row = (uint32*)((uint8*)target->Bits() + y * target->BytesPerRow());
		for (int32 x = frame.left; x <= frame.right; x++) {
			uint32 pixel = color;
			if (inside.Contains(BPoint(x, y))) {
				for (int shift = 0; shift < 24; shift += 8) {
					uint32 a = (color >> shift) & 255;
					uint32 b = (row[x] >> shift) & 255;
					uint32 channel = (a * alpha + b * (255 - alpha) + 127) / 255;
					pixel = (pixel & ~(255u << shift)) | (channel << shift);
				}
			}
			row[x] = pixel;
		}
	}
	return true;
}


void
Compositor::_RedrawScreen()
{
	RenderingBuffer* target = fDesktop->HWInterface()->DrawingBuffer();
	if (target)
		Composite(BRegion((BRect)target->Bounds()));
}


void
Compositor::EffectsChanged()
{
	uint32 effects = DesktopSettings(fDesktop).CompositorEffects();
	if (!(effects & kShowDesktop))
		EndDesktop();
	if (!(effects & kSnapWindows))
		SetSnapPreview(BRect());
	_RedrawScreen();
}


// Keep Deskbar and the real Tracker desktop interactive. No client is
// minimized, moved, resized or detached from its other workspaces.
bool
Compositor::Revealed(Window* window)
{
	return window->Feel() == kDesktopWindowFeel || window->Feel() == kMenuWindowFeel
		|| window->Feel() == kPasswordWindowFeel || window->Feel() == kWindowScreenFeel
		|| window->IsModal() || !strcmp(window->ServerWindow()->App()->Signature(), kDeskbarSignature);
}


bool
Compositor::ToggleDesktop()
{
	if (fOverview.Active() || fDesktop->IsDirectScreenLocked() || fDesktop->MouseEventWindow()
		|| !(DesktopSettings(fDesktop).CompositorEffects() & kShowDesktop))
		return false;

	int32 space = fDesktop->CurrentWorkspace();
	Window* desktop = NULL;
	Window* previous = NULL;
	for (Window* w = fDesktop->CurrentWindows().FirstWindow(); w; w = w->NextWindow(space)) {
		if (w->IsHidden())
			continue;
		if (w->IsModal() || w->Feel() == kPasswordWindowFeel || w->Feel() == kWindowScreenFeel
			|| w->Feel() == kMenuWindowFeel)
			return false;
		if (w->Feel() == kDesktopWindowFeel)
			desktop = w;
		if (w->ServerWindow()->ServerToken() == fDesktopFocus)
			previous = w;
	}
	bool showing = !fDesktopShown;
	if (!desktop && showing)
		return false;
	float from = fDesktopProgress;
	if (showing) {
		Window* focus = fDesktop->FocusWindow();
		fDesktopFocus = focus ? focus->ServerWindow()->ServerToken() : -1;
		fDesktop->SetFocusWindow(desktop);
		if (fDesktop->FocusWindow() != desktop)
			return false;
	} else {
		fDesktopShown = false;
		fDesktop->SetFocusWindow(previous);
		fDesktopFocus = -1;
	}
	fTransition.Cancel();
	fDesktopShown = showing;
	fDesktopFrom = from;
	fDesktopStart = system_time();
	_DiscardPending();
	_RedrawScreen();
	return true;
}


void
Compositor::EndDesktop()
{
	if (!fDesktopShown && !fDesktopStart)
		return;
	fDesktopShown = false;
	fDesktopStart = 0;
	fDesktopProgress = 0;
	fDesktopFocus = -1;
	_RedrawScreen();
}


void
Compositor::_PrepareDesktop(BRegion& damage, BRect bounds,
	DesktopTransition::ScaledLayers& layers)
{
	if (!fDesktopStart)
		return;
	float t = std::min(1.0f, (system_time() - fDesktopStart) / 200000.0f);
	if (!(DesktopSettings(fDesktop).CompositorEffects() & kAnimatePreviews))
		t = 1;
	damage.Set(bounds);
	float goal = fDesktopShown ? 1 : 0;
	fDesktopProgress = fDesktopFrom + (goal - fDesktopFrom) * t * t * (3 - 2 * t);
	if (t >= 1) {
		fDesktopStart = 0;
		fDesktopProgress = goal;
		return;
	}
	// Translate each window toward its nearest edge. Clip both source
	// and destination so partial windows cannot reach beyond the target.
	int32 space = fDesktop->CurrentWorkspace();
	for (Window* w = fDesktop->CurrentWindows().FirstWindow(); w; w = w->NextWindow(space)) {
		if (w->IsHidden() || Revealed(w) || !w->IsBufferReady() || w->TopLayerStackWindow() != w)
			continue;
		const WindowBuffer& buffer = w->BufferInterface()->Buffer();
		BRect src = w->CompositeRegion().Frame() & buffer.Frame() & bounds;
		if (buffer.InitCheck() != B_OK || !src.IsValid())
			continue;
		float dx = src.right - bounds.left + 1;
		float dy = src.bottom - bounds.top + 1;
		if (bounds.right - src.left + 1 < dx)
			dx = src.left - bounds.right - 1;
		if (bounds.bottom - src.top + 1 < dy)
			dy = src.top - bounds.bottom - 1;
		BPoint delta = fabsf(dx) < fabsf(dy) ? BPoint(-roundf(dx * fDesktopProgress), 0)
			: BPoint(0, -roundf(dy * fDesktopProgress));
		BRect dst = src.OffsetByCopy(delta) & bounds;
		if (dst.IsValid())
			layers.push_back({w, dst.OffsetByCopy(-delta.x, -delta.y), dst, 255});
	}
	Composite(damage);
}


// Deskbar owns the controls and their layout. Only the compositor reads
// the live surfaces. Requests and frames are serialized by the desktop lock.
void
Compositor::SetSwitcher(Window* panel, const SwitcherSlot* slots, int32 count)
{
	// Only animate newly displayed or newly selected previews. A title
	// change or a key press should not make every other card bounce.
	std::vector<SwitcherSlot> next(slots, slots + count);
	for (SwitcherSlot& slot : next) {
		for (const SwitcherSlot& old : fSwitcherSlots) {
			if (slot.token == old.token && (!slot.selected || old.selected)) {
				slot.start = old.start;
				break;
			}
		}
	}
	fSwitcherSlots.swap(next);
	fSwitcherToken = count ? panel->ServerWindow()->ServerToken() : -1;
	fSwitcherFrame = BRect();
	if (!panel->IsHidden())
		Composite(panel->CompositeRegion());
}


Window*
Compositor::_PrepareSwitcher(RenderingBuffer* target, BRegion& damage,
	DesktopTransition::ScaledLayers& layers, bool force, BRect& backdrop)
{
	if (fSwitcherToken < 0)
		return NULL;

	Window* panel = fDesktop->FocusWindow();
	int32 workspace = fDesktop->CurrentWorkspace();
	bool visible = panel && panel->ServerWindow()->ServerToken() == fSwitcherToken
		&& panel->IsBufferReady() && !panel->IsHidden() && !fTransition.Active();

	// These layers are drawn last. Never draw over another window, in
	// particular a menu, a dialog or the lock screen.
	bool topmost = true;
	BRect bounds = (BRect)target->Bounds();
	float scale = fDesktop->HWInterface()->RenderScaleFactor();
	if (visible) {
		BRect frame = compositor_pixels(panel->Frame(), scale);
		for (Window* w = panel->NextWindow(workspace); w; w = w->NextWindow(workspace)) {
			if (w->IsHidden())
				continue;
			topmost = false;
			if (w->Shape().Bounds().Intersects(frame)) {
				visible = false;
				break;
			}
		}
	}
	if (!visible) {
		if (fSwitcherFrame.IsValid()) {
			damage.Include(fSwitcherFrame & bounds);
			fSwitcherFrame = BRect();
		}
		return NULL;
	}

	BRect frame = compositor_pixels(panel->Frame(), scale);
	uint32 effects = DesktopSettings(fDesktop).CompositorEffects();
	bool blur = (effects & kBlurSwitcher) && topmost && panel->CompositeAlpha() == 255
		&& !panel->IsTransparent();
	if (blur) {
		backdrop = bounds;
		const DisplayLayout& layout = fDesktop->Displays();
		if (layout.SoleEnabledIndex() < 0) {
			const DisplayInfo* display = layout.DisplayFor(panel->Frame());
			if (display)
				backdrop = compositor_pixels(display->frame, scale) & bounds;
			// During a layout change Deskbar may still be centering the panel.
			if (!display || !backdrop.Contains(frame)) {
				blur = false;
				backdrop = BRect();
			}
		}
	}
	// Reissue even unchanged previews when rebuilding the backdrop.
	if (frame != fSwitcherFrame || blur != fBlurredPanel.IsValid()
		|| backdrop != fBlurredBounds)
		force = true;
	fSwitcherFrame = frame;
	bigtime_t now = system_time();
	bool animating = false;
	for (SwitcherSlot& slot : fSwitcherSlots) {
		if (slot.token < 0)
			continue;
		BRect box = compositor_pixels(slot.box.OffsetByCopy(panel->Frame().LeftTop()), scale);
		if (!frame.Contains(box) || !bounds.Contains(box) || !box.IsValid())
			continue;

		Window* window = panel->PreviousWindow(workspace);
		while (window && window->ServerWindow()->ServerToken() != slot.token)
			window = window->PreviousWindow(workspace);
		if (!window || window->IsHidden() || !window->IsBufferReady()
			|| window->Feel() != B_NORMAL_WINDOW_FEEL || window->TopLayerStackWindow() != window) {
			if (slot.visible)
				damage.Include(box);
			slot.visible = false;
			continue;
		}
		const WindowBuffer& buffer = window->BufferInterface()->Buffer();
		BRect source = window->CompositeRegion().Frame() & buffer.Frame();
		if (!source.IsValid() || buffer.InitCheck() != B_OK)
			continue;
		if (!slot.start)
			slot.start = now;
		float t = std::min(1.0f, (now - slot.start) / 140000.0f);
		if (!(effects & kAnimatePreviews))
			t = 1;
		animating |= t < 1;
		float ease = 1 - (1 - t) * (1 - t) * (1 - t);
		uint64 revision = window->BufferInterface()->Revision();
		if (!force && slot.visible && slot.revision == revision && slot.source == source
			&& slot.effects == window->EffectsRevision()
			&& !buffer.HasScreenLayout() && t >= 1 && !damage.Intersects(box))
			continue;
		slot.visible = true;
		slot.revision = revision;
		slot.effects = window->EffectsRevision();
		slot.source = source;
		damage.Include(box);
		int32 w = source.IntegerWidth() + 1;
		int32 h = source.IntegerHeight() + 1;
		float zoom = std::min(1.0f, std::min((box.Width() + 1) / w, (box.Height() + 1) / h))
			* (0.86f + 0.14f * ease);
		w = std::max(1, int32(w * zoom));
		h = std::max(1, int32(h * zoom));
		int32 x = int32(box.left) + (box.IntegerWidth() + 1 - w) / 2;
		int32 y = int32(box.top) + (box.IntegerHeight() + 1 - h) / 2;
		layers.push_back({window, source, BRect(x, y, x + w - 1, y + h - 1),
			uint8(128 + 127 * ease)});
	}
	if (animating)
		Composite(BRegion(frame & bounds));

	// A notification or other window above the panel must remain live.
	return blur ? panel : NULL;
}


// Rebuild the background from window buffers. Never filter a previous
// frame: repeated composition would progressively soften the same pixels.
void
Compositor::_PrepareGlass(BRegion& damage, BRect bounds, std::vector<Glass>& glass)
{
	uint32 effects = DesktopSettings(fDesktop).CompositorEffects();
	if (!(effects & (kBlurTransparent | kBlurMenus)))
		return;

	int32 space = fDesktop->CurrentWorkspace();
	float scale = fDesktop->HWInterface()->RenderScaleFactor();
	for (Window* w = fDesktop->CurrentWindows().LastWindow(); w; w = w->PreviousWindow(space)) {
		if (w->IsHidden() || !w->IsBufferReady() || w->IsModal()
			|| w->TopLayerStackWindow() != w || (fDesktopShown && !Revealed(w)))
			continue;
		BRect area;
		if (w->IsTransparent()) {
			// The resize grip can split the content region into several
			// rectangles. Its opaque pixels will be drawn over the filter.
			if (!(effects & kBlurTransparent) || w->TransparentRegion().CountRects() == 0
				|| w->Feel() != B_NORMAL_WINDOW_FEEL)
				continue;
			area = w->TransparentRegion().Frame();
		} else {
			if (w->Feel() != kMenuWindowFeel || !(effects & kBlurMenus))
				continue;
			area = compositor_pixels(w->Frame(), scale);
		}
		area = area & bounds & w->BufferInterface()->Buffer().Frame();
		if (area.IsValid() && !area.Intersects(fBlurredBounds))
			glass.push_back({w, area, false});
	}

	// Overlapping glass must be composed in stacking order. Expand only
	// connected regions so unrelated damage never triggers a blur pass.
	bool changed;
	do {
		changed = false;
		for (Glass& layer : glass) {
			if (!layer.active && damage.Intersects(layer.frame)) {
				damage.Include(layer.frame);
				changed = layer.active = true;
			}
		}
	} while (changed);
}


// Join all workers before filtering, then continue with the next span of
// layers. Each filter sees the fully assembled image below its own window.
void
Compositor::_DrawGlassBands(const BRegion& damage, BRegion& background,
	const DesktopTransition::ScaledLayers& scaled)
{
	for (size_t i = fBandLayerCount; i-- > 0;) {
		BRect area = fLayers[i]->blur;
		if (!area.IsValid())
			continue;
		fBandFirstLayer = i + 1;
		_DrawBands(damage);
		background.MakeEmpty();
		fBandLayerCount = i + 1;
		int32 pitch = fBandTarget->BytesPerRow();
		uint8* bits = (uint8*)fBandTarget->Bits() + (int32)area.top * pitch
			+ (int32)area.left * 4;
		BackdropBlur::Apply(bits, area.IntegerWidth() + 1, area.IntegerHeight() + 1, pitch);
	}
	fBandFirstLayer = 0;
	// Apply zooms only on the last pass, after all backdrop filters.
	// The workers finish before this frame's window references expire.
	fBandScaled = &scaled;
	_DrawBands(damage);
	fBandScaled = NULL;
}


void
Compositor::_FilterLayer(Layer& layer, bigtime_t now)
{
	BRegion animation;
	std::vector<ColorRegion> regions;
	layer.window->GetColorRegions(layer.region, regions, now, &animation);
	if (animation.CountRects()) {
		fAnimatingEffects = true;
		Composite(animation);
	}
	for (const ColorRegion& filter : regions) {
		SurfaceParts part;
		part.color = filter.color;
		const BRegion& region = filter.region;
		auto split = [&](BRegion& from, BRegion& to) {
			to = from;
			to.IntersectWith(&region);
			from.Exclude(&region);
		};
		split(layer.opaque, part.opaque);
		split(layer.clear, part.clear);
		split(layer.edge, part.edge);
		layer.filtered.push_back(part);
		fBandHasColor = true;
	}
}


void
Compositor::_BuildLayers(RenderingBuffer* target, BRegion& remaining,
	const std::vector<Glass>* glass)
{
	fBandFirstLayer = 0;
	fBandHasBlur = false;
	fBandHasColor = false;
	// Going from the front to the back, find out which part of which window
	// can be seen.
	WindowList& windows = fDesktop->CurrentWindows();
	int32 workspace = fDesktop->CurrentWorkspace();
	size_t layerCount = 0;
	for (Window* window = windows.LastWindow();
			window != NULL && remaining.CountRects() > 0;
			window = window->PreviousWindow(workspace)) {
		if (window->IsHidden() || !window->IsBufferReady()
			|| ((fDesktopShown || fDesktopStart) && !Revealed(window))
			|| fTransition.IsRestoring(window))
			continue;

		// The others in a stack are behind it, with the same outline. They
		// would only make its shadow and corners darker.
		if (window->TopLayerStackWindow() != window)
			continue;

		const WindowShape& shape = window->Shape();
		if (!remaining.Intersects(shape.Bounds()))
			continue;

		if (layerCount == fLayers.size()) {
			Layer* layer = new(std::nothrow) Layer;
			if (layer == NULL)
				break;
			fLayers.push_back(layer);
		}

		Layer* layer = fLayers[layerCount];
		layer->region = remaining;
		layer->region.IntersectWith(&window->CompositeRegion());

		layer->shadow.MakeEmpty();
		if (shape.HasShadow() && remaining.Intersects(shape.ShadowFrame())) {
			layer->shadow = remaining;
			BRegion shadowFrame(shape.ShadowFrame());
			layer->shadow.IntersectWith(&shadowFrame);
			layer->shadow.Exclude(&shape.OpaqueRegion());
		}

		if (layer->region.CountRects() == 0
			&& layer->shadow.CountRects() == 0) {
			continue;
		}

		layer->window = window;
		layer->alpha = window->CompositeAlpha();
		layer->shadowAlpha = shape.IsGlow() ? WindowShape::GlowAlpha()
			: WindowShape::ShadowAlpha();
		if (fFocusToken >= 0 && window->ServerWindow()->ServerToken() == fFocusToken)
			layer->shadowAlpha = layer->shadowAlpha * fFocusShadow / 255;
		layerCount++;

		layer->blur = BRect();
		if (glass) {
			for (const Glass& entry : *glass) {
				if (entry.window != window || !entry.active || !remaining.Intersects(entry.frame))
					continue;
				// Count only visible filters. The list also contains
				// surfaces outside this frame's damage or fully covered.
				fBandHasBlur = true;
				layer->blur = entry.frame;
				if (window->Feel() == kMenuWindowFeel)
					layer->alpha = std::min<uint8>(layer->alpha, 214);
				break;
			}
		}

		// Only what hides everything behind it ends the search here.
		if (layer->alpha == 255) {
			if (window->IsTransparent()) {
				BRegion opaque(shape.OpaqueRegion());
				opaque.Exclude(&window->TransparentRegion());
				remaining.Exclude(&opaque);
			} else
				remaining.Exclude(&shape.OpaqueRegion());
		}
		if (layer->blur.IsValid())
			remaining.Include(layer->blur);
	}

	// What each window is drawn with
	const bigtime_t now = system_time();
	fAnimatingEffects = false;
	for (size_t i = 0; i < layerCount; i++) {
		Layer* layer = fLayers[i];
		layer->opaque = layer->region;
		layer->clear.MakeEmpty();
		layer->edge.MakeEmpty();

		Window* window = layer->window;
		const WindowShape& shape = window->Shape();
		if (window->IsTransparent()) {
			layer->clear = layer->region;
			layer->clear.IntersectWith(&window->TransparentRegion());
			layer->opaque.Exclude(&layer->clear);
		}
		if (shape.EdgeRegion().CountRects() > 0) {
			layer->opaque.Exclude(&shape.EdgeRegion());
			layer->edge = layer->region;
			layer->edge.IntersectWith(&shape.EdgeRegion());

			// The helpers can't build these at the same time.
			const std::vector<WindowShape::Corner>& corners = shape.Corners();
			for (size_t c = 0; c < corners.size(); c++)
				WindowShape::CoverageFor(corners[c].radius);
		}
		layer->filtered.clear();
		if (window->HasEffects(now))
			_FilterLayer(*layer, now);
	}

	// Then draw them from the back to the front.
	fBandTarget = target;
	fBandBackground = &remaining;
	fBandColor = fDesktop->CurrentBackgroundColor();
	fBandLayerCount = layerCount;
}


void
Compositor::_DiscardPending()
{
	fOpaquePaint.key = -1;
	if (fPendingPresent.CountRects()) {
		fStats.discarded++;
		fPendingPresent.MakeEmpty();
	}
}


/*!	The window lock and fLock are held. The scene can change while we
	wait for retrace. New damage is queued separately for the next frame.
	Only publish to the very same framebuffer we imported before the wait.
*/
void
Compositor::_PresentPending()
{
	if (fPendingPresent.CountRects() == 0)
		return;
	if (fDesktop->IsDirectScreenLocked()) {
		_DiscardPending();
		return;
	}
	BRegion damage(fPendingPresent);
	fPendingPresent.MakeEmpty();

	HWInterface* interface = fDesktop->HWInterface();
	bool presented = false;
	if (interface->LockExclusiveAccess()) {
		RenderingBuffer* front = interface->FrontBuffer();
		uint32 generation;
		sem_id retrace = -1;
		if (fGLES && front && find_thread(NULL) == fThread
			&& interface->CanPresentDirect(generation, true, damage, NULL)
			&& fGLES->Present(damage, generation, front->BytesPerRow())) {
			presented = true;
			interface->PresentedDirect(damage);
			if (++fDirectFrames == 1 || fDirectFrames % 600 == 0)
				debug_printf("app_server: direct V3D GLES frame %u\n", (unsigned)fDirectFrames);
		} else if (fGPU != NULL && front && damage.CountRects() <= 256
			&& interface->CanPresentDirect(generation, true, damage,
				fGPU->SupportsOutputRetrace() ? &retrace : NULL)
			&& retrace == fPendingRetrace
			&& fGPU->MatchesScanout(front->Bits(), front->Width(), front->Height(),
				front->BytesPerRow(), generation)) {
			VulkanCompositor::PresentRect rects[256];
			for (int32 i = 0; i < damage.CountRects(); i++) {
				clipping_rect r = damage.RectAtInt(i);
				rects[i] = {uint32_t(r.left), uint32_t(r.top),
					uint32_t(r.right - r.left + 1), uint32_t(r.bottom - r.top + 1)};
			}
			presented = fGPU->Present(rects, damage.CountRects());
			if (presented) {
				interface->PresentedDirect(damage);
				if (++fDirectFrames == 1 || fDirectFrames % 600 == 0)
					debug_printf("app_server: direct Vulkan frame %u, %u shared, %llu bytes uploaded\n",
						(unsigned)fDirectFrames, (unsigned)fGPU->SharedCount(),
						(unsigned long long)fGPU->Uploaded());
			}
		}
		interface->UnlockExclusiveAccess();
	}

	// The mode, cursor, or output ownership changed, or the device failed.
	// Rebuild the affected area from the windows, never from a stale mirror.
	fLastDirect = presented;
	if (!presented) {
		fOpaquePaint.key = -1;
		fStats.discarded++;
		fReason = CompositorStats::kPresent;
		if (fGPU && fGPU->Failed()) {
			_FallbackToCPU();
			return;
		}
		fCheckDirect = false;
		_Composite(damage, false);
	}
}


// The display and CPU drawing paths share the helper pool under fLock.
// Wait for every dispatched worker before releasing this stack object.
void
Compositor::_RunDirectScan(DirectScan& scan)
{
	int32 helpers = scan.Helpers();
	if (helpers == 0) {
		scan.Run();
		return;
	}
	fDirectScan = &scan;
	release_sem_etc(fHelpSem, helpers, 0);
	scan.Run();
	while (acquire_sem_etc(fHelpDoneSem, helpers, 0, 0) == B_INTERRUPTED)
		;
	fDirectScan = NULL;
}


/*static*/ status_t
Compositor::_HelperEntry(void* data)
{
	((Compositor*)data)->_Help();
	return B_OK;
}


void
Compositor::_Help()
{
	std::vector<uint8> shadowColumns;

	while (true) {
		status_t status = acquire_sem(fHelpSem);
		if (status == B_INTERRUPTED)
			continue;
		if (status != B_OK)
			break;

		if (fDirectScan)
			fDirectScan->Run();
		else
			_DrawNextBands(shadowColumns);
		release_sem(fHelpDoneSem);
	}
}


/*!	Draws the layers found by _Composite() where they are damaged: in bands,
	together with the helpers, where it is worth it.
*/
void
Compositor::_DrawBands(const BRegion& damage)
{
	BRect bounds = damage.Frame();
	int32 height = bounds.IntegerHeight() + 1;

	int64 pixels = 0;
	int32 count = damage.CountRects();
	for (int32 i = 0; i < count; i++) {
		clipping_rect rect = damage.RectAtInt(i);
		pixels += (int64)(rect.right - rect.left + 1)
			* (rect.bottom - rect.top + 1);
	}

	int32 bandCount = min_c((int32)(fHelpers.size() + 1) * kBandsPerThread,
		height / kMinBandHeight);
	if (bandCount < 2 || pixels < kMinBandedPixels) {
		_DrawBand(bounds, fShadowColumns);
		return;
	}

	fBandBounds = bounds;
	fBandCount = bandCount;
	fNextBand = 0;

	int32 helperCount = (int32)fHelpers.size();
	release_sem_etc(fHelpSem, helperCount, 0);
	_DrawNextBands(fShadowColumns);
	while (acquire_sem_etc(fHelpDoneSem, helperCount, 0, 0) == B_INTERRUPTED)
		;
}


void
Compositor::_DrawNextBands(std::vector<uint8>& shadowColumns)
{
	const int32 top = (int32)fBandBounds.top;
	const int32 height = fBandBounds.IntegerHeight() + 1;

	while (true) {
		int32 band = atomic_add(&fNextBand, 1);
		if (band >= fBandCount)
			return;

		BRect rect(fBandBounds.left, top + height * band / fBandCount,
			fBandBounds.right, top + height * (band + 1) / fBandCount - 1);
		_DrawBand(rect, shadowColumns);
	}
}


/*!	Draws the layers from the back to the front, within \a band. Each thread
	only writes to the pixels of its own band.
*/
void
Compositor::_DrawBand(const BRect& band, std::vector<uint8>& shadowColumns)
{
	// The incoming layers were clipped to the visible strip before
	// _BuildLayers(). Write directly at their translated positions, so
	// no worker needs to move another band's pixels after drawing.
	BPoint offset = fTransition.Offset();
	BandTarget target = {(uint8*)fBandTarget->Bits(), fBandTarget->BytesPerRow(),
		int32(offset.x), int32(offset.y)};
	fTransition.DrawSlideBand(fBandTarget, band);
	const BRegion clip(band.OffsetByCopy(0, -offset.y));

	BRegion part(clip);
	part.IntersectWith(fBandBackground);
	_Fill(target, part, fBandColor);

	for (size_t i = fBandLayerCount; i-- > fBandFirstLayer;) {
		const Layer* layer = fLayers[i];
		Window* window = layer->window;

		part = clip;
		part.IntersectWith(&layer->shadow);
		if (part.CountRects() > 0)
			_DrawShadow(target, window, part, layer->shadowAlpha, shadowColumns);

		for (size_t j = 0; j <= layer->filtered.size(); j++) {
			const SurfaceParts& surface = layer->Part(j);
			part = clip;
			part.IntersectWith(&surface.clear);
			if (part.CountRects() > 0) {
				if (surface.color.enabled)
					_Filter(target, window, part, layer->alpha, true, surface.color);
				else
					_BlendPixels(target, window, part, layer->alpha);
			}

			part = clip;
			part.IntersectWith(&surface.edge);
			if (part.CountRects() > 0)
				_BlendEdges(target, window, part, layer->alpha, surface.color);

			part = clip;
			part.IntersectWith(&surface.opaque);
			if (part.CountRects() == 0)
				continue;
			if (surface.color.enabled)
				_Filter(target, window, part, layer->alpha, false, surface.color);
			else if (layer->alpha == 255)
				_Copy(target, window, part);
			else
				_Blend(target, window, part, layer->alpha);
		}
	}

	if (fBandScaled != NULL) {
		uint32 commands = 0;
		fTransition.Draw(fBandTarget, *fBandScaled, NULL, commands, &band);
	}
}


void
Compositor::SwitchWorkspace(int32 destination)
{
	BAutolock locker(fLock);
	if (fOverview.Active()
		|| !(DesktopSettings(fDesktop).CompositorEffects() & kAnimateWorkspaces))
		return;
	// A second switch can arrive while the intermediate workspace
	// is still painting. Do not snapshot its incomplete buffers or
	// publish another frame from the previous switch. The desktop
	// holds the window write lock until the destination is active.
	if (fTransition.Sliding()) {
		fTransition.Cancel();
		_DiscardPending();
		_RedrawScreen();
		return;
	}
	// The old workspace releases its buffers during the switch. Assemble
	// it once from the backing stores, never from a stale display mirror.
	RenderingBuffer* snapshot = fTransition.StartWorkspace(fDesktop, destination,
		fGLES != NULL);
	if (snapshot == NULL)
		return;
	if (fGLES)
		fSnapshotTrimAt = system_time() + kIdleTrimDelay;
	BRegion bounds((BRect)snapshot->Bounds());
	BRegion remaining(bounds);
	_BuildLayers(snapshot, remaining);
	_DrawBands(bounds);
	_DiscardPending();
	Composite(bounds);
}


void
Compositor::FocusChanged(Window* window)
{
	fFocusToken = -1;
	if (!window || fDesktopShown || fOverview.Active() || !window->Shape().HasShadow()
		|| window->Feel() != B_NORMAL_WINDOW_FEEL || window->IsTransparent()
		|| !(DesktopSettings(fDesktop).CompositorEffects() & kAnimateNewWindows))
		return;
	fFocusStart = system_time();
	fFocusToken = window->ServerWindow()->ServerToken();
	BRegion shadow(window->Shape().ShadowFrame());
	shadow.Exclude(&window->Shape().OpaqueRegion());
	Composite(shadow);
}


void
Compositor::AnimateWindow(Window* window, bool restoring, bool lifecycle)
{
	BAutolock locker(fLock);
	uint32 effect = lifecycle ? kAnimateNewWindows : kAnimateWindows;
	uint32 enabled = DesktopSettings(fDesktop).CompositorEffects();
	if (fOverview.Active() || fDesktopShown
		|| !(enabled & effect))
		return;
	bool previous = fTransition.Active();
	bool reuse = fGLES && !fGLES->Buffered() && (enabled & kAnimateWorkspaces);
	fTransition.StartWindow(fDesktop, window, restoring, lifecycle, reuse);
	if (reuse && fTransition.ScalingSnapshot())
		fSnapshotTrimAt = system_time() + kIdleTrimDelay;
	RenderingBuffer* target = fDesktop->HWInterface()->DrawingBuffer();
	if (target != NULL && (previous || fTransition.Active())) {
		// The window and its shadow are the only old pixels to repair
		// on a fresh zoom. Keep any other work queued for presentation.
		// An interrupted animation may have drawn anywhere on screen.
		BRegion damage(fPendingPresent);
		BRect frame = window->Shape().Bounds() & (BRect)target->Bounds();
		if (previous || !frame.IsValid())
			damage.Set((BRect)target->Bounds());
		else
			damage.Include(frame);
		_DiscardPending();
		Composite(damage);
	}
}


//!	Adds the shadows of the \a rects that aren't among the \a others.
static void
include_changed_shadows(BRegion& damage, const std::vector<BRect>& rects,
	const std::vector<BRect>& others)
{
	for (size_t i = 0; i < rects.size(); i++) {
		if (std::find(others.begin(), others.end(), rects[i]) != others.end())
			continue;

		const float margin = WindowShape::ShadowMargin();
		damage.Include(rects[i].InsetByCopy(-margin, -margin));
	}
}


void
Compositor::SceneChanged()
{
	std::vector<SceneEntry> scene;

	WindowList& windows = fDesktop->CurrentWindows();
	int32 workspace = fDesktop->CurrentWorkspace();
	float scale = fDesktop->HWInterface()->RenderScaleFactor();
	for (Window* window = windows.LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		if (window->IsHidden())
			continue;

		const WindowShape& shape = window->Shape();
		SceneEntry entry = { window, shape.Bounds(), shape.ShadowRects() };
		// A normal buffer retains its upper-left intersection on resize.
		// Keep one opaque rectangle in content coordinates, clear of the
		// border, corners and shadow. Direct clients may change any pixel.
		WindowBufferHWInterface* interface = window->BufferInterface();
		if (interface && window->IsBufferReady() && !interface->Buffer().HasScreenLayout()
			&& window->CompositeAlpha() == 255 && !window->IsTransparent()
			&& window->TopLayerStackWindow() == window && window->Feel() != kMenuWindowFeel) {
			entry.key = interface->TextureKey();
			BRect buffer = interface->Buffer().Frame();
			entry.origin = buffer.LeftTop();
			BRect content = compositor_pixels(window->Frame(), scale) & buffer;
			const BRegion& opaque = shape.OpaqueRegion();
			int64 most = 0;
			for (int32 i = 0; i < opaque.CountRects(); i++) {
				BRect part = opaque.RectAt(i) & content;
				if (!part.IsValid())
					continue;
				int64 area = int64(part.IntegerWidth() + 1) * (part.IntegerHeight() + 1);
				if (area > most) {
					entry.interior = part;
					most = area;
				}
			}
		}
		scene.push_back(entry);
	}

	BRegion damage;

	// The screen mode has changed, nothing can be kept.
	RenderingBuffer* target = fDesktop->HWInterface()->DrawingBuffer();
	if (target == NULL)
		return;
	if (target->Bits() != fSceneBits || target->Width() != fSceneWidth
		|| target->Height() != fSceneHeight) {
		fBlurredPanel = BRect();
		fSceneBits = target->Bits();
		fSceneWidth = target->Width();
		fSceneHeight = target->Height();
		damage.Include((BRect)target->Bounds());
	}

	// Find the windows that have appeared, have moved or changed size, or
	// have gone away. The index of each window in the previous scene is kept
	// to compare the order of the windows.
	std::vector<int32> previousIndex(scene.size(), -1);
	std::vector<bool> stillThere(fScene.size(), false);

	for (size_t i = 0; i < scene.size(); i++) {
		for (size_t k = 0; k < fScene.size(); k++) {
			if (fScene[k].window == scene[i].window) {
				previousIndex[i] = k;
				stillThere[k] = true;
				break;
			}
		}

		if (previousIndex[i] < 0) {
			damage.Include(scene[i].frame);
		} else if (fScene[previousIndex[i]].frame != scene[i].frame) {
			const SceneEntry& before = fScene[previousIndex[i]];
			const SceneEntry& after = scene[i];
			BRegion changed(before.frame);
			changed.Include(after.frame);
			if (after.key >= 0 && before.key == after.key && before.origin == after.origin) {
				// Exclude only from this window's geometry change. Repaints
				// in the overlap and damage from other layers still apply.
				BRect kept = before.interior & after.interior;
				if (kept.IsValid())
					changed.Exclude(kept);
			}
			damage.Include(&changed);
		} else {
			// A tab that got shorter with the window's title takes its shadow
			// with it, which lies outside of what the window draws.
			const std::vector<BRect>& before
				= fScene[previousIndex[i]].shadowRects;
			include_changed_shadows(damage, before, scene[i].shadowRects);
			include_changed_shadows(damage, scene[i].shadowRects, before);
		}
	}

	for (size_t k = 0; k < fScene.size(); k++) {
		if (!stillThere[k])
			damage.Include(fScene[k].frame);
	}

	// Two windows have changed places: only what they have in common can look
	// different.
	for (size_t i = 0; i < scene.size(); i++) {
		if (previousIndex[i] < 0)
			continue;

		for (size_t k = i + 1; k < scene.size(); k++) {
			if (previousIndex[k] >= 0 && previousIndex[i] > previousIndex[k]
				&& scene[i].frame.Intersects(scene[k].frame)) {
				damage.Include(scene[i].frame & scene[k].frame);
			}
		}
	}

	fScene.swap(scene);

	Composite(damage);
}


void
Compositor::_Fill(const BandTarget& target, const BRegion& region,
	const rgb_color& color)
{
	uint32 pixel = (uint32)color.blue | ((uint32)color.green << 8)
		| ((uint32)color.red << 16) | (255UL << 24);

	int32 count = region.CountRects();
	for (int32 i = 0; i < count; i++) {
		clipping_rect rect = region.RectAtInt(i);
		for (int32 y = rect.top; y <= rect.bottom; y++) {
			uint32* dst = (uint32*)target.PixelAt(rect.left, y);
			for (int32 x = rect.left; x <= rect.right; x++)
				*dst++ = pixel;
		}
	}
}


void
Compositor::_Copy(const BandTarget& target, Window* window,
	const BRegion& region)
{
	const WindowBuffer& buffer = window->BufferInterface()->Buffer();
	if (buffer.InitCheck() != B_OK)
		return;

	BRect bufferFrame = buffer.Frame();

	int32 count = region.CountRects();
	for (int32 i = 0; i < count; i++) {
		clipping_rect rect = region.RectAtInt(i);
		rect.left = max_c(rect.left, (int32)bufferFrame.left);
		rect.top = max_c(rect.top, (int32)bufferFrame.top);
		rect.right = min_c(rect.right, (int32)bufferFrame.right);
		rect.bottom = min_c(rect.bottom, (int32)bufferFrame.bottom);
		if (rect.left > rect.right || rect.top > rect.bottom)
			continue;

		size_t bytes = (size_t)(rect.right - rect.left + 1) * 4;
		const uint8* src = buffer.PixelAt(rect.left, rect.top);
		uint8* dst = target.PixelAt(rect.left, rect.top);
		for (int32 y = rect.top; y <= rect.bottom; y++) {
			memcpy(dst, src, bytes);
			src += buffer.BytesPerRow();
			dst += target.pitch;
		}
	}
}


/*!	Mixes a window that can be seen through with what has been drawn behind
	it.
*/
void
Compositor::_Blend(const BandTarget& target, Window* window,
	const BRegion& region, uint8 alpha)
{
	const WindowBuffer& buffer = window->BufferInterface()->Buffer();
	if (buffer.InitCheck() != B_OK)
		return;

	BRect bufferFrame = buffer.Frame();

	int32 count = region.CountRects();
	for (int32 i = 0; i < count; i++) {
		clipping_rect rect = region.RectAtInt(i);
		rect.left = max_c(rect.left, (int32)bufferFrame.left);
		rect.top = max_c(rect.top, (int32)bufferFrame.top);
		rect.right = min_c(rect.right, (int32)bufferFrame.right);
		rect.bottom = min_c(rect.bottom, (int32)bufferFrame.bottom);

		for (int32 y = rect.top; y <= rect.bottom; y++) {
			BlendRows::BlendConstant(target.PixelAt(rect.left, y),
				buffer.PixelAt(rect.left, y), alpha,
				rect.right - rect.left + 1);
		}
	}
}


/*!	Mixes a transparent window's contents with what has been drawn behind it,
	by the alpha of each pixel, and the window's own \a alpha on top.
*/
void
Compositor::_BlendPixels(const BandTarget& target, Window* window,
	const BRegion& region, uint8 alpha)
{
	const WindowBuffer& buffer = window->BufferInterface()->Buffer();
	if (buffer.InitCheck() != B_OK)
		return;

	BRect bufferFrame = buffer.Frame();

	int32 count = region.CountRects();
	for (int32 i = 0; i < count; i++) {
		clipping_rect rect = region.RectAtInt(i);
		rect.left = max_c(rect.left, (int32)bufferFrame.left);
		rect.top = max_c(rect.top, (int32)bufferFrame.top);
		rect.right = min_c(rect.right, (int32)bufferFrame.right);
		rect.bottom = min_c(rect.bottom, (int32)bufferFrame.bottom);

		for (int32 y = rect.top; y <= rect.bottom; y++) {
			BlendRows::BlendPixels(target.PixelAt(rect.left, y),
				buffer.PixelAt(rect.left, y), alpha,
				rect.right - rect.left + 1);
		}
	}
}


void
Compositor::_Filter(const BandTarget& target, Window* window, const BRegion& region,
	uint8 alpha, bool perPixel, const ColorTransform& color)
{
	const WindowBuffer& buffer = window->BufferInterface()->Buffer();
	if (buffer.InitCheck() != B_OK)
		return;

	for (int32 i = 0; i < region.CountRects(); i++) {
		BRect r = region.RectAt(i) & buffer.Frame();
		if (!r.IsValid())
			continue;
		for (int32 y = r.top; y <= r.bottom; y++) {
			const uint32* src = (const uint32*)buffer.PixelAt(r.left, y);
			uint32* dst = (uint32*)target.PixelAt(r.left, y);
			for (int32 x = r.left; x <= r.right; x++, dst++) {
				uint32 pixel = color.Apply(*src++);
				if (!perPixel && alpha == 255) {
					*dst = pixel;
					continue;
				}
				uint32 a = perPixel ? (pixel >> 24) * alpha / 255 : alpha;
				uint8* out = (uint8*)dst;
				for (int j = 0; j < 3; j++)
					out[j] = (((pixel >> (8 * j)) & 255) * a + out[j] * (255 - a) + 127) / 255;
			}
		}
	}
}


/*!	Mixes a window's corner pixels with what has been drawn behind them. The
	window's own \a alpha is applied on top of the coverage of the corners.
*/
void
Compositor::_BlendEdges(const BandTarget& target, Window* window,
	const BRegion& region, uint8 alpha, const ColorTransform& color)
{
	const WindowBuffer& buffer = window->BufferInterface()->Buffer();
	if (buffer.InitCheck() != B_OK)
		return;

	BRect bufferFrame = buffer.Frame();

	const std::vector<WindowShape::Corner>& corners = window->Shape().Corners();
	for (size_t c = 0; c < corners.size(); c++) {
		const WindowShape::Corner& corner = corners[c];
		const uint8* coverage = WindowShape::CoverageFor(corner.radius);
		if (coverage == NULL)
			continue;

		BRegion clip(corner.frame & bufferFrame);
		clip.IntersectWith(&region);

		int32 count = clip.CountRects();
		for (int32 i = 0; i < count; i++) {
			clipping_rect rect = clip.RectAtInt(i);
			for (int32 y = rect.top; y <= rect.bottom; y++) {
				int32 row = y - (int32)corner.frame.top;
				if (corner.kind == WindowShape::LEFT_BOTTOM
					|| corner.kind == WindowShape::RIGHT_BOTTOM) {
					row = corner.radius - 1 - row;
				}

				const uint8* src = buffer.PixelAt(rect.left, y);
				uint8* dst = target.PixelAt(rect.left, y);
				for (int32 x = rect.left; x <= rect.right; x++) {
					int32 column = x - (int32)corner.frame.left;
					if (corner.kind == WindowShape::RIGHT_TOP
						|| corner.kind == WindowShape::RIGHT_BOTTOM) {
						column = corner.radius - 1 - column;
					}

					uint32 cover = coverage[row * corner.radius + column]
						* alpha / 255;
					uint32 inverse = 255 - cover;
					uint32 pixel = *(const uint32*)src;
					if (color.enabled)
						pixel = color.Apply(pixel);
					for (int j = 0; j < 3; j++) {
						dst[j] = (((pixel >> (8 * j)) & 255) * cover
							+ dst[j] * inverse + 127) / 255;
					}
					src += 4;
					dst += 4;
				}
			}
		}
	}
}


/*!	Darkens what has been drawn behind a window. Each rectangle of the window's
	shape casts a shadow, and each pixel gets the darkest one of them.
*/
void
Compositor::_DrawShadow(const BandTarget& target, Window* window,
	const BRegion& region, uint8 strength, std::vector<uint8>& columns)
{
	const WindowShape& shape = window->Shape();
	const std::vector<BRect>& rects = shape.ShadowRects();
	const uint8* profile = WindowShape::ShadowProfile();
	const int32 margin = WindowShape::ShadowMargin();
	const bool isGlow = shape.IsGlow();
	const rgb_color glow = shape.GlowColor();

	// The blurred edge at a distance from a rectangle's side
	#define EDGE(distance) ((distance) < -margin ? 0 : (distance) > margin \
		? 255 : profile[(distance) + margin])

	int32 count = region.CountRects();
	for (int32 i = 0; i < count; i++) {
		clipping_rect rect = region.RectAtInt(i);
		int32 width = rect.right - rect.left + 1;

		// Columns only need to be worked out once for the whole rectangle
		columns.resize((size_t)width * rects.size());
		for (size_t k = 0; k < rects.size(); k++) {
			int32 left = (int32)rects[k].left;
			int32 right = (int32)rects[k].right;
			uint8* column = &columns[k * width];
			for (int32 x = 0; x < width; x++) {
				int32 position = rect.left + x;
				column[x] = EDGE(position - left) * EDGE(right - position) / 255;
			}
		}

		for (int32 y = rect.top; y <= rect.bottom; y++) {
			uint8* dst = target.PixelAt(rect.left, y);
			for (int32 x = 0; x < width; x++) {
				uint32 alpha = 0;
				for (size_t k = 0; k < rects.size(); k++) {
					int32 top = (int32)rects[k].top;
					int32 bottom = (int32)rects[k].bottom;
					uint32 rowValue = EDGE(y - top) * EDGE(bottom - y) / 255;
					uint32 value = columns[k * width + x] * rowValue;
					if (value > alpha)
						alpha = value;
				}

				uint32 keep = 255 - (alpha / 255) * strength / 255;
				if (isGlow) {
					// Rounded, or the faint end of it comes out darker than
					// what is behind it.
					const uint32 give = 255 - keep;
					dst[0] = (dst[0] * keep + glow.blue * give + 127) / 255;
					dst[1] = (dst[1] * keep + glow.green * give + 127) / 255;
					dst[2] = (dst[2] * keep + glow.red * give + 127) / 255;
				} else {
					dst[0] = dst[0] * keep / 255;
					dst[1] = dst[1] * keep / 255;
					dst[2] = dst[2] * keep / 255;
				}
				dst += 4;
			}
		}
	}

	#undef EDGE
}


// Keep GL on its context thread. In particular, a synchronous airShot
// capture can force a CPU redraw while a frame is waiting for retrace.
bool
Compositor::_DrawGLES(const BRegion& damage, const DesktopTransition::ScaledLayers& scaled,
	const std::vector<Window*>* overview)
{
	area_id previous = fOpaquePaint.key;
	fOpaquePaint.key = -1;
	fReason = find_thread(NULL) != fThread
		? CompositorStats::kSynchronous : CompositorStats::kDisplay;
	if (find_thread(NULL) != fThread || damage.CountRects() > 256
		|| WindowShape::ShadowMargin() != 15)
		return false;
	GLESCompositor& gpu = *fGLES;
	uint32 generation = 0;
	// If an idle direct client's edge repaint is still queued, let a
	// new view update join its CPU flush. Submitting to GLES here can
	// cost a second blank after waiting for the first copy to finish.
	bool joinFlush = fNextDirectPoll != 0 && !fTransition.Active() && !overview;
	bool buffered = gpu.Buffered();
	HWInterface* interface = fDesktop->HWInterface();
	if (!buffered && !interface->CanPresentDirect(generation, joinFlush, damage, NULL)) {
		// No usable direct target (e.g. software cursor, screen observer
		// or no active output). Keep rendering on GLES, and let the
		// ordinary flush publish the drawing buffer. A temporarily busy
		// direct target still takes the short CPU path above.
		if (!gpu.SupportsReadback()
			|| (joinFlush && interface->CanPresentDirect(generation, false, damage, NULL)))
			return false;
		buffered = true;
	}

	uint64 pixels = 0;
	for (int32 i = 0; i < damage.CountRects(); i++) {
		clipping_rect r = damage.RectAtInt(i);
		pixels += uint64(r.right - r.left + 1) * (r.bottom - r.top + 1);
	}
	// Keep ordinary redraws and multi-pass filters bounded. A transition
	// can reuse its textures across several frames on a large display.
	const uint64 maxPixels = 1920 * 1080;
	fReason = CompositorStats::kSize;
	bool slide = fTransition.Sliding();
	bool blur = !overview && fBandHasBlur;
	bool zoom = fTransition.Active() || !scaled.empty();
	bool transformed = overview || zoom || blur;
	uint64 budget = overview || (zoom && !blur) ? kMaxTransitionPixels : maxPixels;
	// A larger direct V3D update is useful for moving a normal window
	// at 200% scale. Bound the combined source area as well as the
	// damage. Full 4K repaints and multi-pass effects keep their limits.
	bool largeUpdate = !buffered && !transformed && pixels > maxPixels;
	if (largeUpdate)
		budget = 2560 * 1440;
	// Buffered GLES must read the result back as well. Keep short
	// ordinary redraws on the same path as buffered Vulkan, including
	// both halves of a small resize while the client repaints.
	uint64 minimum = buffered ? 256 * 256 : 128 * 128;
	if ((!transformed && !fBandHasColor && pixels < minimum) || (!slide && pixels > budget))
		return false;
	uint32 commands = 0;
	if (overview) {
		fReason = CompositorStats::kRender;
		return gpu.Begin(fBandTarget->Width(), fBandTarget->Height(), generation)
			&& fOverview.Draw(fBandTarget, *overview, damage, NULL, commands, &gpu)
			&& _FinishGLES(damage, generation, buffered);
	}
	if (!slide && zoom && fTransition.SourcePixels(scaled) > kMaxTransitionPixels)
		return false;
	for (size_t i = 0; !slide && i < fBandLayerCount; i++) {
		const Layer& layer = *fLayers[i];
		if (!layer.region.CountRects())
			continue;
		const WindowBuffer& buffer = layer.window->BufferInterface()->Buffer();
		BRect crop = layer.region.Frame();
		if (!transformed && buffer.HasScreenLayout()) {
			fReason = CompositorStats::kDirectClient;
			return false;
		}
		uint64 area = uint64(crop.IntegerWidth() + 1) * (crop.IntegerHeight() + 1);
		if (area > budget)
			return false;
		if (largeUpdate)
			budget -= area;
	}

	// A slide can upload a large outgoing snapshot. Check the incoming
	// buffers first so a busy painter never wastes that transfer. Never
	// wait for a second window while holding the first window's lock.
	struct SlideLocks {
		std::vector<WindowBufferHWInterface*> held;
		~SlideLocks()
		{
			for (WindowBufferHWInterface* interface : held)
				interface->UnlockExclusiveAccess();
		}
	} locks;
	if (slide) {
		locks.held.reserve(fBandLayerCount);
		for (size_t i = 0; i < fBandLayerCount; i++) {
			const Layer& layer = *fLayers[i];
			if (!layer.region.CountRects())
				continue;
			WindowBufferHWInterface* interface = layer.window->BufferInterface();
			if (!interface->TryLockExclusiveAccess()) {
				fReason = CompositorStats::kBusy;
				return false;
			}
			locks.held.push_back(interface);
		}
	}

	fReason = CompositorStats::kRender;
	// A slide covers the entire desktop. Ordinary V3D updates rebuild
	// every damaged pixel and present only those rectangles. Skip the
	// load of the previous target even when the update is partial.
	GLESCompositor::LoadAction load = slide ? GLESCompositor::kClear
		: !buffered && !transformed ? GLESCompositor::kDiscard : GLESCompositor::kPreserve;
	if (!gpu.Begin(fBandTarget->Width(), fBandTarget->Height(), generation, load))
		return false;
	if (slide && !fTransition.DrawSlide(gpu))
		return false;
	gpu.SetOffset(fTransition.Offset());
	if (!gpu.Fill(*fBandBackground, fBandColor))
		return false;
	BRegion reduced;
	for (size_t i = fBandLayerCount; i-- > 0;) {
		const Layer& layer = *fLayers[i];
		if (layer.blur.IsValid() && !gpu.Blur(layer.blur))
			return false;
		const WindowShape& shape = layer.window->Shape();
		if (layer.shadow.CountRects()) {
			bool glow = shape.IsGlow();
			const std::vector<BRect>& boxes = shape.ShadowRects();
			if (!gpu.Shadow(layer.shadow, WindowShape::ShadowProfile(), boxes.data(),
					boxes.size(), layer.shadowAlpha,
					glow ? shape.GlowColor() : rgb_color{}, glow))
				return false;
		}
		if (!layer.region.CountRects())
			continue;

		WindowBufferHWInterface* interface = layer.window->BufferInterface();
		if (!slide && !interface->TryLockExclusiveAccess()) {
			// No surface was touched if the only painter is busy. On
			// retry the same opaque pixels may still be on display.
			// Intervening damage must still pass the source check.
			if (fBandLayerCount == 1)
				fOpaquePaint.key = previous;
			fReason = CompositorStats::kBusy;
			return false;
		}
		// Layers are consumed in reverse lock order. Release each as
		// soon as its pixels have been copied into the GL command stream.
		if (slide)
			locks.held.pop_back();
		const WindowBuffer& buffer = interface->Buffer();
		BRect frame = buffer.Frame();
		struct Unlock {
			WindowBufferHWInterface* interface;
			~Unlock() { interface->UnlockExclusiveAccess(); }
		} unlock = {interface};
		if (buffer.InitCheck() != B_OK || !frame.IsValid())
			return false;
		BRect changed, retained;
		uint64 base = 0;
		uint64 revision = buffer.HasScreenLayout() ? 0
			: interface->TakeChanges(base, changed, &retained);
		const void* bits = buffer.PixelAt(frame.left, frame.top);
		BRect visible = layer.region.Frame() & frame;
		if (!visible.IsValid())
			return false;
		visible.OffsetBy(-frame.left, -frame.top);
		bool large = uint64(frame.IntegerWidth() + 1) * (frame.IntegerHeight() + 1) > maxPixels;

		auto draw = [&](int64 key, BRect crop) {
			BRegion clip(crop.IsValid() ? crop.OffsetByCopy(frame.LeftTop()) : frame);
			BRegion part(layer.region);
			part.IntersectWith(&clip);
			if (!part.CountRects())
				return true;
			// A single narrow strip of wallpaper or a window border
			// should not force a full tile transfer on the first frame.
			if (slide && large) {
				crop = part.Frame().OffsetByCopy(-frame.left, -frame.top);
				if (layer.filtered.empty() && !buffer.HasScreenLayout()
					&& part.CountRects() == 1 && layer.alpha == 255
					&& !layer.edge.Intersects(part.Frame()) && !layer.clear.Intersects(part.Frame())) {
					return gpu.OpaqueTile(key, frame, bits, buffer.BytesPerRow(), revision, crop);
				}
			}
			// For two consecutive direct paints of the same opaque
			// pixels, a verified unchanged band in the texture also
			// remains correct on screen. Never infer this after a move,
			// overlay, failed presentation, capture or mode change.
			bool opaque = layer.filtered.empty() && !buffered && !transformed
				&& fBandLayerCount == 1
				&& pixels >= 512 * 512 && layer.alpha == 255 && revision
				&& !layer.shadow.CountRects() && part == damage && layer.opaque == damage;
			bool reuse = opaque && fLastDirect && previous == key
				&& fOpaquePaint.generation == generation && fOpaquePaint.revision == base
				&& fOpaquePaint.frame == frame
				&& (fOpaquePaint.visible == damage || (fOpaquePaint.visible.CountRects() == 1
					&& fOpaquePaint.visible.Frame().Contains(damage.Frame())));
			if (reuse)
				reduced = damage;
			if (!gpu.Surface(key, frame, bits, buffer.BytesPerRow(), revision,
					base, changed, crop, &retained, reuse ? &reduced : NULL))
				return false;
			if (opaque) {
				fOpaquePaint.key = key;
				fOpaquePaint.generation = generation;
				fOpaquePaint.revision = revision;
				fOpaquePaint.frame = frame;
				fOpaquePaint.visible = damage;
				return gpu.Window(reuse ? reduced : part, 255);
			}
			for (size_t j = 0; j <= layer.filtered.size(); j++) {
				const SurfaceParts& surface = layer.Part(j);
				part = surface.clear;
				part.IntersectWith(&clip);
				if (!gpu.Window(part, layer.alpha, true, &surface.color))
					return false;
				if (surface.edge.CountRects()) {
					for (const WindowShape::Corner& corner : shape.Corners()) {
						part.Set(corner.frame);
						part.IntersectWith(&surface.edge);
						part.IntersectWith(&clip);
						if (part.CountRects() && !gpu.Corner(part, layer.alpha, corner.frame,
								corner.kind, WindowShape::CoverageFor(corner.radius),
								&surface.color))
							return false;
					}
				}
				part = surface.opaque;
				part.IntersectWith(&clip);
				if (!gpu.Window(part, layer.alpha, false, &surface.color))
					return false;
			}
			return true;
		};
		if (slide && large) {
			// Separate these tiles from normal windows and outgoing snapshots.
			// Screen-layout clients can write concurrently, so revision zero
			// always refreshes their visible tiles.
			const int32 tile = GLESCompositor::kSlideTile;
			for (int32 y = int32(visible.top) / tile; y * tile <= visible.bottom; y++) {
				for (int32 x = int32(visible.left) / tile; x * tile <= visible.right; x++) {
					int64 key = (int64(1) << 61) | (int64(buffer.Area()) << 24)
						| (y << 12) | x;
					BRect crop(x * tile, y * tile, (x + 1) * tile - 1, (y + 1) * tile - 1);
					if (!draw(key, crop & frame.OffsetToCopy(0, 0)))
						return false;
				}
			}
		} else if (!draw(interface->TextureKey(), large ? visible : BRect()))
			return false;
	}
	return fTransition.Draw(fBandTarget, scaled, NULL, commands, NULL, &gpu)
		&& _FinishGLES(reduced.CountRects() ? reduced : damage, generation, buffered);
}


bool
Compositor::_FinishGLES(const BRegion& damage, uint32 generation, bool buffered)
{
	if (!fGLES->Finish())
		return false;
	if (buffered) {
		if (!fGLES->Present(damage, generation, fBandTarget->BytesPerRow(),
				fBandTarget->Bits(), true))
			return false;
		fLastDirect = false;
	} else {
		fPendingPresent = damage;
		fPendingRetrace = -1;
	}
	fTrimAt = system_time() + kIdleTrimDelay;
	return true;
}


// The source is a packed cache of window pixels. Position changes only alter
// dispatch coordinates. Draw non-overlapping rectangles together, placing a
// compute barrier between groups that can read each other's results.
bool
Compositor::_DrawVulkan(const BRegion& damage,
	const DesktopTransition::ScaledLayers& scaled)
{
	fReason = CompositorStats::kSize;
	typedef VulkanCompositor GPU;
	GPU& gpu = *fGPU;
	uint64 pixels = 0;
	for (int32 i = 0; i < damage.CountRects(); i++) {
		clipping_rect r = damage.RectAtInt(i);
		pixels += uint64(r.right - r.left + 1) * (r.bottom - r.top + 1);
	}
	// A trip to the queue isn't worthwhile for a typing caret or a menu.
	if (damage.CountRects() > 256)
		return false;

	// Keep the poll baseline when a small edit neither changes nor
	// samples a direct buffer. A repaint of an opaque Deskbar can
	// overlap the window's bounds without reading any of its pixels.
	if (pixels < 256 * 256 && !fBandHasBlur && !fBandHasColor
		&& std::none_of(fPolled.begin(), fPolled.end(),
			[](const SceneEntry& entry) { return entry.frame.IsValid(); })
		&& (fPolled.empty() || std::none_of(fLayers.begin(), fLayers.begin() + fBandLayerCount,
			[](const Layer* layer) {
				return layer->region.CountRects()
					&& layer->window->BufferInterface()->Buffer().HasScreenLayout();
			}))) {
		fCheckDirect = !fPolled.empty();
		fSmallUpdate = !gpu.IsV3D();
		return false;
	}

	fReason = CompositorStats::kRender;
	// DrawingEngine takes parallel access when painting. Keep the window
	// stable until the queue fence, including early returns on a failed draw.
	struct SampledWindows {
		WindowBufferHWInterface* windows[GPU::kMaxShared];
		uint32 count = 0;

		~SampledWindows()
		{
			while (count > 0)
				windows[--count]->UnlockExclusiveAccess();
		}
	} sampled;

	VulkanSourcePlan plan(gpu);
	uint64 padding = 0;
	uint64 sources = fTransition.SourcePixels(scaled, &plan);
	if (fSnapPreview.IsValid()) {
		plan.Add(UINT64_MAX - 3, 1, 1);
		sources++;
	}
	BPoint offset = fTransition.Offset();
	for (size_t i = 0; i < fBandLayerCount; i++) {
		Layer& layer = *fLayers[i];
		layer.sharedSlot = 0;
		layer.padded = false;
		if (layer.region.CountRects() == 0)
			continue;
		WindowBufferHWInterface* interface = layer.window->BufferInterface();
		const WindowBuffer& buffer = interface->Buffer();
		BRect frame = buffer.Frame();
		if (buffer.InitCheck() != B_OK || !frame.IsValid())
			return false;
		uint32 height = frame.IntegerHeight() + 1;
		uint64 size = uint64(frame.IntegerWidth() + 1) * height;
		if (gpu.SupportsShared() && !buffer.HasScreenLayout() && size >= 256 * 256
			&& !layer.window->ServerWindow()->IsDirectlyAccessing()
			&& sampled.count < GPU::kMaxShared && interface->TryLockExclusiveAccess()) {
			layer.sharedSlot = gpu.Share(buffer.Area(), buffer.PixelAt(frame.left, frame.top),
				buffer.BytesPerRow() / 4, height);
			if (layer.sharedSlot != 0) {
				sampled.windows[sampled.count++] = interface;
				continue;
			}
			interface->UnlockExclusiveAccess();
		}
		sources += size;
		if (!buffer.HasScreenLayout() && size >= 256 * 256)
			padding += uint64(GPU::Extent(frame.IntegerWidth() + 1)) * GPU::Extent(height) - size;
	}

	bool reserve = !gpu.IsV3D() && gpu.FitsSources(sources + padding);
	if (reserve)
		sources += padding;
	if (!gpu.FitsDesktopFrame(pixels, sources)) {
		fReason = CompositorStats::kSize;
		return false;
	}
	// Match the layout used by Surface, including resize slack. A polled
	// direct buffer needs its exact comparison baseline until submission.
	for (size_t i = 0; i < fBandLayerCount; i++) {
		Layer& layer = *fLayers[i];
		if (layer.sharedSlot || !layer.region.CountRects())
			continue;
		WindowBufferHWInterface* interface = layer.window->BufferInterface();
		const WindowBuffer& buffer = interface->Buffer();
		uint32 w = buffer.Frame().IntegerWidth() + 1;
		uint32 h = buffer.Frame().IntegerHeight() + 1;
		layer.padded = reserve && !buffer.HasScreenLayout() && uint64(w) * h >= 256 * 256;
		layer.sourceKey = layer.padded ? (uint64(1) << 60) | interface->TextureKey()
			: buffer.Area();
		if (fPolled.empty())
			plan.Add(layer.sourceKey, layer.padded ? GPU::Extent(w) : w,
				layer.padded ? GPU::Extent(h) : h);
	}
	if (!gpu.Begin(fBandTarget->Width(), fBandTarget->Height(), sources, fBandHasBlur,
			fPolled.empty() ? &plan : NULL))
		return false;

	auto pixel = [](rgb_color color) -> uint32 {
		return color.blue | (color.green << 8) | (color.red << 16) | 0xff000000u;
	};
	uint32_t profile;
	if (WindowShape::ShadowMargin() != 15
		|| !gpu.Table(WindowShape::ShadowProfile(), 31, profile))
		return false;

	uint32 commands = 0;
	uint32 slot = 0;
	auto draw = [&](const BRegion& region, GPU::Draw op, BRect frame) {
		for (int32 i = 0; i < region.CountRects(); i++) {
			BRect r = region.RectAt(i);
			GPU::Draw rect = op;
			if (op.op >= GPU::WINDOW && op.op <= GPU::CORNER) {
				r = r & frame;
				if (!r.IsValid())
					continue;
				rect.offset += uint32(r.top - frame.top) * op.pitch
					+ uint32(r.left - frame.left);
			}
			rect.x = int32(r.left + offset.x);
			rect.y = int32(r.top + offset.y);
			if (rect.op == GPU::CORNER) {
				rect.cornerX += int32(offset.x);
				rect.cornerY += int32(offset.y);
			}
			rect.width = r.IntegerWidth() + 1;
			rect.height = r.IntegerHeight() + 1;
			if (++commands > 2048 || !gpu.Dispatch(rect, slot))
				return false;
		}
		if (region.CountRects() > 0)
			gpu.Barrier();
		return true;
	};

	GPU::Draw fill = {};
	fill.op = GPU::FILL;
	fill.color = pixel(fBandColor);
	if (!draw(*fBandBackground, fill, BRect()))
		return false;

	for (size_t i = fBandLayerCount; i-- > 0;) {
		slot = 0;
		const Layer& layer = *fLayers[i];
		BRect r = layer.blur;
		if (r.IsValid() && !gpu.Blur({uint32_t(r.left), uint32_t(r.top),
				uint32_t(r.IntegerWidth() + 1), uint32_t(r.IntegerHeight() + 1)}))
			return false;
		Window* window = layer.window;
		const WindowShape& shape = window->Shape();
		if (layer.shadow.CountRects() > 0) {
			GPU::Draw shadow = {};
			shadow.op = shape.IsGlow() ? GPU::GLOW : GPU::SHADOW;
			shadow.alpha = layer.shadowAlpha;
			shadow.color = shape.IsGlow() ? pixel(shape.GlowColor()) : 0;
			shadow.profile = profile;
			for (const BRect& r : shape.ShadowRects()) {
				uint32_t entry;
				if (!gpu.Rect(r.left + offset.x, r.top + offset.y, r.right + offset.x,
						r.bottom + offset.y, entry))
					return false;
				if (shadow.count++ == 0)
					shadow.table = entry;
			}
			if (!draw(layer.shadow, shadow, BRect()))
				return false;
		}
		if (layer.region.CountRects() == 0)
			continue;

		WindowBufferHWInterface* interface = window->BufferInterface();
		const WindowBuffer& buffer = interface->Buffer();
		BRect frame = buffer.Frame();
		GPU::Draw surface = {};
		surface.alpha = layer.alpha;
		surface.pitch = frame.IntegerWidth() + 1;
		GPU::Changes changes = {};
		GPU::PresentRect clip = {};
		const GPU::PresentRect* polled = NULL;
		for (const SceneEntry& entry : fPolled) {
			if (entry.window != window)
				continue;
			const BRect& r = entry.frame;
			if (r.IsValid()) {
				clip = {uint32(r.left), uint32(r.top), uint32(r.IntegerWidth() + 1),
					uint32(r.IntegerHeight() + 1)};
			}
			polled = &clip;
			break;
		}
		uint64 revision = 0;
		uint32 height = frame.IntegerHeight() + 1;
		slot = layer.sharedSlot;
		bool padded = layer.padded;
		GPU::PresentRect retained = {};
		if (!buffer.HasScreenLayout()) {
			BRect dirty, keep;
			revision = interface->TakeChanges(changes.base, dirty, padded ? &keep : NULL);
			if (keep.IsValid()) {
				retained.width = keep.IntegerWidth() + 1;
				retained.height = keep.IntegerHeight() + 1;
			}
			if (dirty.IsValid()) {
				changes.area = {uint32_t(dirty.left), uint32_t(dirty.top),
					uint32_t(dirty.IntegerWidth() + 1), uint32_t(dirty.IntegerHeight() + 1)};
			}
		}
		if (slot)
			surface.pitch = buffer.BytesPerRow() / 4;
		else {
			if (!gpu.Surface(layer.sourceKey, revision, buffer.PixelAt(frame.left, frame.top),
					surface.pitch, height, buffer.BytesPerRow(), surface.offset,
					&changes, polled, padded ? &retained : NULL))
				return false;
			if (padded)
				surface.pitch = GPU::Extent(surface.pitch);
		}

		for (size_t j = 0; j <= layer.filtered.size(); j++) {
			const SurfaceParts& parts = layer.Part(j);
			surface.transform = parts.color;
			surface.op = GPU::PIXELS;
			if (!draw(parts.clear, surface, frame))
				return false;
			if (parts.edge.CountRects() != 0) {
				for (const WindowShape::Corner& corner : shape.Corners()) {
					BRegion part(corner.frame);
					part.IntersectWith(&parts.edge);
					if (part.CountRects() == 0)
						continue;
					GPU::Draw edge = surface;
					edge.op = GPU::CORNER;
					edge.cornerX = corner.frame.left;
					edge.cornerY = corner.frame.top;
					edge.flip = corner.kind;
					edge.count = corner.radius;
					if (!gpu.Table(WindowShape::CoverageFor(corner.radius),
							corner.radius * corner.radius, edge.table)
						|| !draw(part, edge, frame))
						return false;
				}
			}
			surface.op = GPU::WINDOW;
			if (!draw(parts.opaque, surface, frame))
				return false;
		}
	}

	if (!fTransition.Draw(fBandTarget, scaled, &gpu, commands)
		|| !_DrawSnapPreview(fBandTarget, &gpu))
		return false;
	return _FinishVulkan(damage, commands);
}


bool
Compositor::_FinishVulkan(const BRegion& damage, uint32 commands)
{
	VulkanCompositor& gpu = *fGPU;
	if (!gpu.FitsDesktopFrame())
		return false;
	bool direct = false;
	fPendingRetrace = -1;
	if (fTryScanout) {
		HWInterface* interface = fDesktop->HWInterface();
		uint32 generation;
		if (interface->CanPresentDirect(generation, false, damage,
				gpu.SupportsOutputRetrace() ? &fPendingRetrace : NULL)) {
			RenderingBuffer* front = interface->FrontBuffer();
			direct = gpu.ImportScanout(front->Bits(), front->BytesPerRow(), generation);
		}
	}
	if (!gpu.Finish(!direct))
		return false;
	fTrimAt = system_time() + kIdleTrimDelay;
	fCheckDirect = true;
	if (direct) {
		fPendingPresent = damage;
		return true;
	}

	fLastDirect = false;
	// Only publish after the fence. The existing per-output flush, capture
	// and software cursor paths all consume this same drawing buffer.
	for (int32 i = 0; i < damage.CountRects(); i++) {
		clipping_rect r = damage.RectAtInt(i);
		for (int32 y = r.top; y <= r.bottom; y++) {
			uint8* dst = (uint8*)fBandTarget->Bits() + y * fBandTarget->BytesPerRow();
			memcpy(dst + r.left * 4, gpu.Pixels() + y * fBandTarget->Width()
				+ r.left, (r.right - r.left + 1) * 4);
		}
	}
	if (++fGPUFrames == 1 || fGPUFrames % 600 == 0) {
		debug_printf("app_server: Vulkan frame %u, %u draws, %llu bytes uploaded\n",
			(unsigned)fGPUFrames, (unsigned)commands, (unsigned long long)gpu.Uploaded());
	}
	return true;
}
