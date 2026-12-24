/*
 * Copyright 2005-2012, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Stephan Aßmus <superstippi@gmx.de>
 */
#ifndef HW_INTERFACE_H
#define HW_INTERFACE_H


#include <AutoDeleter.h>
#include <Accelerant.h>
#include <GraphicsCard.h>
#include <List.h>
#include <Locker.h>
#include <OS.h>
#include <Region.h>
#include <Screen.h>

#include <video_overlay.h>

#include <new>

#include "IntRect.h"
#include "MultiLocker.h"
#include "ServerCursor.h"


class BString;
class DrawingEngine;
class EventStream;
class Overlay;
class RenderingBuffer;
class ServerBitmap;


// Collects the parts of the screen that changed, for a client that
// copies the screen, such as a remote desktop server. HWInterface adds to it
// from Invalidate(). It is only touched with HWInterface's observer lock
// held.
class ScreenObserver {
public:
								ScreenObserver() : fAll(true) {}

			void				Include(const BRect& frame)
									{
										if (fAll)
											return;
										fDirty.Include(frame);
										// A reader that falls behind gets
										// one larger rectangle instead of
										// an ever longer list.
										if (fDirty.CountRects() > 256)
											fDirty.Set(fDirty.Frame());
									}
			void				IncludeAll()
									{ fAll = true; fDirty.MakeEmpty(); }

private:
	friend class HWInterface;

			BRegion				fDirty;
			bool				fAll;
};


class HWInterfaceListener {
public:
								HWInterfaceListener();
	virtual						~HWInterfaceListener();

	virtual	void				FrameBufferChanged() {};
		// Informs a downstream DrawingEngine of a changed framebuffer.

	virtual	void				ScreenChanged(HWInterface* interface) {};
		// Informs an upstream client of a changed screen configuration.
};


class HWInterface : protected MultiLocker {
public:
								HWInterface();
	virtual						~HWInterface();

	// locking
			bool				LockParallelAccess() { return ReadLock(); }
#if DEBUG
			bool				IsParallelAccessLocked() const
									{ return IsReadLocked(); }
#endif
			void				UnlockParallelAccess() { ReadUnlock(); }

			bool				TryLockExclusiveAccess() { return TryWriteLock(); }
			bool				LockExclusiveAccess() { return WriteLock(); }
			bool				IsExclusiveAccessLocked()
									{ return IsWriteLocked(); }
			void				UnlockExclusiveAccess() { WriteUnlock(); }

	// You need to WriteLock
	virtual	status_t			Initialize();
	virtual	status_t			Shutdown() = 0;

	// allocating a DrawingEngine attached to this HWInterface
	virtual	DrawingEngine*		CreateDrawingEngine();

	// creating an event stream specific for this HWInterface
	// returns NULL when there is no specific event stream necessary
	virtual	EventStream*		CreateEventStream();

	// screen mode stuff
	virtual	status_t			SetMode(const display_mode& mode) = 0;
	virtual	void				GetMode(display_mode* mode) = 0;

	virtual status_t			GetDeviceInfo(accelerant_device_info* info) = 0;
	virtual status_t			GetModeList(display_mode** _modeList,
									uint32* _count) = 0;
	virtual status_t			GetPixelClockLimits(display_mode* mode,
									uint32* _low, uint32* _high) = 0;
	virtual status_t			GetTimingConstraints(display_timing_constraints*
									constraints) = 0;
	virtual status_t			ProposeMode(display_mode* candidate,
									const display_mode* low,
									const display_mode* high) = 0;
	virtual	status_t			GetPreferredMode(display_mode* mode);
	virtual status_t			GetMonitorInfo(monitor_info* info);

	// display outputs: the monitors behind this interface and where each
	// one sits in the frame buffer. An interface without layout support
	// has one output covering the whole frame buffer.
	virtual	bool				HasDisplayLayout() const { return false; }

	// Two sizes: the logical one windows and the cursor are measured in,
	// and the buffers', which is the logical one times the render scale
	// (in percent; 200 for a HiDPI screen, 150 for one at 150 percent).
	// Drawing happens at that density straight into the back buffer, which
	// has the front buffer's size. The software scale is a leftover for
	// hardware that cannot scale and draws smaller than its frame buffer:
	// then the back buffer is the logical size times the render scale and
	// the copy to the front enlarges it.
			uint16				SoftwareScale() const
									{ return fSoftwareScale; }
	virtual	status_t			SetSoftwareScale(uint16 percent);
			uint16				RenderScale() const
									{ return fRenderScale; }
			float				RenderScaleFactor() const
									{ return fRenderScale / 100.0f; }
	virtual	status_t			SetRenderScale(uint16 percent);
			void				SetLogicalSize(int32 width, int32 height);
									// what the layout says; 0 derives it
									// from the front buffer
			uint16				SoftwareRotation() const { return fSoftwareRotation; }
	virtual	bool				CanRotateInSoftware() const { return false; }
	virtual	status_t			SetSoftwareRotation(uint16 degrees)
									{ return degrees == 0 ? B_OK : B_UNSUPPORTED; }
			int32				LogicalWidth() const;
			int32				LogicalHeight() const;
			int32				BackBufferWidth() const;
			int32				BackBufferHeight() const;
	virtual	status_t			GetDisplayOutputs(display_output** _outputs,
									uint32* _count);
									// the array is malloc()ed
	virtual	status_t			GetDisplayOutputModes(uint32 id,
									display_mode** _modes, uint32* _count);
	virtual	status_t			SetDisplayOutputRotation(uint32 id,
									uint32 degrees);
									// shows that output's region turned by
									// 0 or 180 degrees
	virtual	status_t			SetDisplayLayout(
									const display_output_config* configs,
									uint32 count, bool switchMode = true);
									// arranges the outputs and, with
									// switchMode, switches to the resulting
									// mode; without, the next mode set does

	virtual sem_id				RetraceSemaphore() = 0;
	virtual status_t			WaitForRetrace(
									bigtime_t timeout = B_INFINITE_TIMEOUT) = 0;
			void				WaitForRetraceBeforeCopy();
									// B_WAIT_FOR_RETRACE: drawing that is
									// in the back buffer goes to the screen
									// after this (read locked)

	virtual status_t			SetDPMSMode(uint32 state) = 0;
	virtual uint32				DPMSMode() = 0;
	virtual uint32				DPMSCapabilities() = 0;

	virtual status_t			SetBrightness(float) = 0;
	virtual status_t			GetBrightness(float*) = 0;

	virtual status_t			GetAccelerantPath(BString& path);
	virtual status_t			GetDriverPath(BString& path);

	// cursor handling (these do their own Read/Write locking)
			ServerCursorReference Cursor() const;
			ServerCursorReference CursorAndDragBitmap() const;
	virtual	void				SetCursor(ServerCursor* cursor);
	virtual	void				SetCursorVisible(bool visible);
			bool				IsCursorVisible();
	virtual	void				ObscureCursor();
	virtual	void				MoveCursorTo(float x, float y);
			BPoint				CursorPosition();

	virtual	void				SetDragBitmap(const ServerBitmap* bitmap,
									const BPoint& offsetFromCursor);

	// overlay support
	virtual overlay_token		AcquireOverlayChannel();
	virtual void				ReleaseOverlayChannel(overlay_token token);

	virtual status_t			GetOverlayRestrictions(const Overlay* overlay,
									overlay_restrictions* restrictions);
	virtual bool				CheckOverlayRestrictions(int32 width,
									int32 height, color_space colorSpace);
	virtual const overlay_buffer* AllocateOverlayBuffer(int32 width,
									int32 height, color_space space);
	virtual void				FreeOverlayBuffer(const overlay_buffer* buffer);

	virtual void				ConfigureOverlay(Overlay* overlay);
	virtual void				HideOverlay(Overlay* overlay);

	// frame buffer access (you need to ReadLock!)
			RenderingBuffer*	DrawingBuffer() const;
	virtual	RenderingBuffer*	FrontBuffer() const = 0;
	virtual	RenderingBuffer*	BackBuffer() const = 0;
	virtual	bool				IsDoubleBuffered() const = 0;
	// The front buffer is not all the monitors show (several GPUs, each with
	// a copy of its part): direct windows must not draw into it.
	virtual	bool				FrontBufferIsPartial() const { return false; }

	// Parts of the drawing buffer a direct window left out of date: it wrote
	// only the frame buffer there (BDirectWindow::MarkDrawingBitsStale()).
	// Drawing there makes them current again; reading the drawing buffer as
	// the screen's contents takes them from the frame buffer first.
			void				MarkStale(const BRegion& region);
			void				MarkCurrent(const BRegion& region);
			void				RefreshStale(const BRegion& region);
			void				ForgetStale();

	// Called under the interface lock. The display generation also changes
	// when the driver replaces the framebuffer with one of the same size.
			bool				CanPresentDirect(uint32& generation, bool requireIdle,
									const BRegion& damage, sem_id* outputRetrace);
			void				PresentedDirect(const BRegion& damage);

	// Invalidate is used for scheduling an area for updating
	// Optional synchronous, clipped, one-to-one 32-bit bitmap copy.
	virtual	bool				CopyBitmap(const ServerBitmap&, BPoint, BRect)
									{ return false; }
	virtual	status_t			InvalidateRegion(const BRegion& region);
	virtual	status_t			Invalidate(const BRect& frame);
	// while CopyBackToFront() actually performs the operation
	virtual	status_t			CopyBackToFront(const BRect& frame);

			bool				IsFlushingAtRetrace() const
									{ return fFlushing; }
	virtual	sem_id				OutputRetraceSemaphore(uint32 id);
									// released at that display output's
									// blanks; B_UNSUPPORTED without
	virtual	status_t			OutputScanLine(uint32 id, int32* _line,
									int32* _lines, bigtime_t* _scanStart,
									bigtime_t* _period);
									// where that output's scan is now, as
									// a row of its frame buffer region,
									// when its frame's scan began and how
									// long a frame takes
			void				WaitForPendingFlush(bigtime_t timeout);
									// until what was queued so far is on
									// the screen (not locked)
			bool				NextFlip(BRect screenFrame, bigtime_t now,
									bigtime_t& _flipAt, bigtime_t& _period);
			status_t			GetScanTiming(BRect screenFrame,
									display_scan_timing& timing);
									// for the output that shows most of
									// screenFrame (not locked)


protected:
			uint16				fSoftwareRotation = 0;
	virtual	void				_CopyBackToFront(/*const*/ BRegion& region);

	// The copies to the front buffer are gathered, and made once per frame
	// right after the vertical blank, ahead of the scan, by a flush thread
	// per display output (one for the whole frame buffer without the
	// outputs' own blanks).
			status_t			_StartFlushing();
			void				_StopFlushing();
			void				_UpdateFlushTargets();
			status_t			_AddFlushTarget(uint32 outputID,
									const char* name);
			void				_AbandonFlushing();
			void				_ReleaseFlushShadows();

	// The flush's shadows can be memory the graphics device reads, which it
	// then copies to the screen itself; the CPU only draws. Without that,
	// shadows are ordinary memory and the CPU copies.
	virtual	RenderingBuffer*	_CreateFlushShadow(uint32 width,
									uint32 height);
	virtual	bool				_DeviceCopiesShadows() const
									{ return false; }
	virtual	bool				_CopyShadowByDevice(RenderingBuffer* shadow,
									const BRegion& region)
									{ return false; }
	// A shadow the CPU cannot reach (Bits() is NULL) is in the device's own
	// memory: the device copies what was drawn into it as well. When it
	// cannot, the flush copies from the back buffer until the device is
	// taken up again (_TakeUpDeviceCopies()).
	virtual	bool				_CopyBackToShadowByDevice(
									RenderingBuffer* shadow,
									const BRegion& region)
									{ return false; }

	// When the device's copies fail (its driver lost the engine, say), the
	// CPU copies; the device is tried again a while later (10 s, twice as
	// long after every try that failed, up to 5 min) and at every mode set
	// (_TakeUpDeviceCopies()). A try while the device still fails costs
	// one call that fails.
			bool				_DeviceCopiesLost() const
									{ return fDeviceCopyLost; }
			void				_DeviceCopyFailed(const char* what);
			void				_DeviceCopyWorked();
			bool				_TakeUpDeviceCopies();
			void				_SetDeviceCopyRetryDelay(bigtime_t delay);
			bool				_RefreshDeviceShadows();

private:
			struct FlushWorker;
			struct FlushTarget;
			FlushTarget*		_FlushTargetFor(const IntRect& area) const;
			status_t			_CopyRegionToFront(const BRegion& region);
			status_t			_CopyAreaToFront(const BRegion& region);
			bool				_QueueForFlush(const BRegion& region,
									int32 shadowSlot, int32 shadow);
	static	status_t			_FlushThreadEntry(void* data);
			void				_FlushThread(FlushTarget& target);
			int32				_FlipShadow();
			void				_NoteShadowWrite(const BRegion& region,
									bigtime_t duration);
			bigtime_t			_FlipMargin();
			void				_FlipSafely();
			void				_FlushPending(FlushTarget& target,
									bigtime_t blank, int32 which);
			float				_FlushScanRow(FlushTarget& target,
									bigtime_t blank);
			void				_CopyShadowToFront(BRegion& region,
									int32 shadow);
	static	status_t			_FlushKnobEntry(void* data);
			void				_FlushKnobThread();
			void				_DumpFlushState();
			void				_SetFlushing(bool flushing);
	static	status_t			_FlushWorkerEntry(void* data);
			void				_StartFlushWorkers(FlushTarget& target);
			void				_StopFlushWorkers(FlushTarget& target);

public:
	// TODO: Just a quick and primitive way to get single buffered mode working.
	// Later, the implementation should be smarter, right now, it will
	// draw the cursor for almost every drawing operation.
	// It seems to me BeOS hides the cursor (in laymans words) before
	// BView::Draw() is called (if the cursor is within that views clipping region),
	// then, after all drawing commands that triggered have been carried out,
	// it shows the cursor again. This approach would have the advantage of
	// the code not cluttering/slowing down DrawingEngine.
	// For now, we hide the cursor for any drawing operation that has
	// a bounding box containing the cursor (in DrawingEngine) so
	// the cursor hiding is completely transparent from code using DrawingEngine.
	// ---
	// NOTE: Investigate locking for these! The client code should already hold a
	// ReadLock, but maybe these functions should acquire a WriteLock!
			bool				HideFloatingOverlays(const BRect& area);
			bool				HideFloatingOverlays();
			void				ShowFloatingOverlays();

	// Listener support
			bool				AddListener(HWInterfaceListener* listener);
			void				RemoveListener(HWInterfaceListener* listener);

	// Screen observers (from RenkuOS, for remote desktop servers).
	// TakeScreenChanges() moves what changed since the last call into
	// region, or sets all when the whole screen has to be read again.
			bool				AddScreenObserver(ScreenObserver* observer);
			void				RemoveScreenObserver(ScreenObserver* observer);
			void				TakeScreenChanges(ScreenObserver* observer,
									BRegion& region, bool& all);
			void				IncludeAllScreenChanges(
									ScreenObserver* observer);
			// Changes whenever the cursor shape changes.
			int32				CursorGeneration() const
									{ return atomic_get(
										(int32*)&fCursorGeneration); }

protected:
	// implement this in derived classes
	virtual	void				_DrawCursor(IntRect area) const;

	// does the actual transfer and handles color space conversion
			void				_CopyToFrontRotated(uint8* src, uint32 stride, int32 x,
									int32 y, int32 right, int32 bottom) const;
			void				_CopyToFrontScaled(uint8* src, uint32 srcBPR,
									int32 x, int32 y, int32 right,
									int32 bottom) const;
			void				_CopyRowToFront(const uint8* row, int32 x,
									int32 y, int32 count) const;
			void				_CopyToFront(uint8* src, uint32 srcBPR, int32 x,
									int32 y, int32 right, int32 bottom) const;

			IntRect				_CursorFrame() const;
			ServerCursor*		_CursorAtRenderScale(ServerCursor* cursor);
			void				_RestoreCursorArea() const;
			void				_AdoptDragBitmap();

			void				_NotifyFrameBufferChanged();
			void				_NotifyScreenChanged();

	static	bool				_IsValidMode(const display_mode& mode);

			// If we draw the cursor somewhere in the drawing buffer,
			// we need to backup its contents before drawing, so that
			// we can restore that area when the cursor needs to be
			// drawn somewhere else.
			struct buffer_clip {
				buffer_clip(int32 width, int32 height)
				{
					bpr = width * 4;
					if (bpr > 0 && height > 0)
						buffer = new(std::nothrow) uint8[bpr * height];
					else
						buffer = NULL;
					left = 0;
					top = 0;
					right = -1;
					bottom = -1;
					cursor_hidden = true;
				}

				~buffer_clip()
				{
					delete[] buffer;
				}

				uint8*			buffer;
				int32			left;
				int32			top;
				int32			right;
				int32			bottom;
				int32			bpr;
				bool			cursor_hidden;
			};

			ObjectDeleter<buffer_clip>
								fCursorAreaBackup;
	mutable	BLocker				fFloatingOverlaysLock;

			BLocker				fStaleLock;
			BRegion				fStaleRegion;
			int32				fHasStale;

			ServerCursorReference
								fSourceCursor;
									// as set, at whatever density
			ServerCursorReference
								fCursor;
									// at the buffer's density
			BReference<ServerBitmap>
								fDragBitmap;
			BPoint				fDragBitmapOffset;
			float				fDragBitmapScale;
			ServerCursorReference
								fCursorAndDragBitmap;
			bool				fCursorVisible;
			uint16				fSoftwareScale;
			uint16				fRenderScale;
			int32				fLogicalWidth;
			int32				fLogicalHeight;
			bool				fCursorObscured;
			bool				fHardwareCursorEnabled;
			BPoint				fCursorLocation;

			BRect				fTrackingRect;

			int					fVGADevice;

private:
			void				_ScreenChanged(const BRect& frame);
			void				_WholeScreenChanged();

			BList				fListeners;
			BLocker				fListenerLock;
				// ServerWindows add and remove listeners from their own
				// threads

			BLocker				fScreenObserverLock;
			BList				fScreenObservers;
			int32				fScreenObserverCount;
			int32				fCursorGeneration;

			int32				fRetraceTimeouts;
			bigtime_t			fRetraceIgnoredUntil;

			// the vertical blank flush
			BLocker				fFlushLock;
									// the targets' pending regions, and
									// the switch
			FlushTarget*		fFlushTargets;
			int32				fFlushTargetCount;
			bool				fFlushPerOutput;
			uint32				fFlushGeneration;
			bool				fSingleOutput = false;
									// the outputs' targets are in use
			sem_id				fFlushDoneSem;
			volatile bool		fQuitFlush;
			volatile bool		fFlushing;
									// copies go through the threads
			thread_id			fFlushKnobThread;
			port_id				fFlushKnobPort;
			bool				fFlushWanted;
			bool				fFlushHasBlanks;
									// a retrace semaphore to wait for:
									// without, no shadows, copies as drawn

			// What the flush copies from: two shadows of the back buffer.
			// Drawing ops copy their finished areas into the current one;
			// at a blank the flush makes the other one current and copies
			// from the one just left, which no drawing op writes any more
			// (fFlushLock): a drawing op under way never gets into a frame,
			// and neither side waits for the other.
			ObjectDeleter<RenderingBuffer>
								fFlushShadow[2];
			int32				fShadowCurrent;
			int32				fShadowReaders;
									// targets copying from the other
			struct ShadowWrite {
				int32			shadow;
				bool			used;
				bigtime_t		began;
			};
			ShadowWrite			fShadowWrites[32];

			// how long these take, to know when to flip the shadows
			// (_FlipMargin()), of this and of the previous few seconds
			struct WriteTimes {
				bigtime_t		since = 0;
				bigtime_t		longest = 0;
				bigtime_t		perMegapixel = 0;
									// of the slowest large one, 0: none
			};
			WriteTimes			fWriteTimes[2];
			int64				fFlipMargin;
			int32				fSafeFlips;
									// so many with the longest margin
			volatile bool		fDeviceCopyOff;
									// the no_device_copy file: the CPU
									// copies from the device's shadows
			volatile bool		fDeviceCopyLost;
									// its copies failed: the CPU copies,
									// the device's shadows go stale
			volatile bool		fDeviceCopyRetried;
									// taken up again, not proven yet
			bigtime_t			fDeviceCopyLostAt;
			bigtime_t			fDeviceCopyFirstDelay;
			bigtime_t			fDeviceCopyRetryDelay;
};

#endif // HW_INTERFACE_H
