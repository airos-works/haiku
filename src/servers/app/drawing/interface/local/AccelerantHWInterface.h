/*
 * Copyright 2005-2016, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Stephan Aßmus <superstippi@gmx.de>
 *		Axel Dörfler, axeld@pinc-software.de
 *		Michael Lotz <mmlr@mlotz.ch>
 */
#ifndef ACCELERANT_HW_INTERFACE_H
#define ACCELERANT_HW_INTERFACE_H


#include "HWInterface.h"

#include <AutoDeleter.h>
#include <Autolock.h>
#include <Locker.h>
#include <image.h>
#include <video_overlay.h>


class AccelerantBuffer;
class DeviceSourceBuffer;
class RenderingBuffer;


class AccelerantHWInterface : public HWInterface {
public:
								AccelerantHWInterface();
	virtual						~AccelerantHWInterface();

	virtual	status_t			Initialize();
	virtual	status_t			Shutdown();

	virtual	status_t			SetMode(const display_mode& mode);
	virtual	void				GetMode(display_mode* mode);

	virtual status_t			GetDeviceInfo(accelerant_device_info* info);

	virtual status_t			GetModeList(display_mode** _modeList,
									uint32* _count);
	virtual status_t			GetPixelClockLimits(display_mode* mode,
									uint32* _low, uint32* _high);
	virtual status_t			GetTimingConstraints(display_timing_constraints*
									constraints);
	virtual status_t			ProposeMode(display_mode* candidate,
									const display_mode* low,
									const display_mode* high);
	virtual	status_t			GetPreferredMode(display_mode* mode);
	virtual status_t			GetMonitorInfo(monitor_info* info);

	virtual	bool				HasDisplayLayout() const;
	virtual	status_t			SetSoftwareScale(uint16 percent);
	virtual	status_t			SetRenderScale(uint16 percent);
	virtual	status_t			GetDisplayOutputs(display_output** _outputs,
									uint32* _count);
	virtual	status_t			GetDisplayOutputModes(uint32 id,
									display_mode** _modes, uint32* _count);
	virtual	status_t			SetDisplayLayout(
									const display_output_config* configs,
									uint32 count, bool switchMode = true);
	virtual	bool				CanRotateInSoftware() const;
	virtual	status_t			SetSoftwareRotation(uint16 degrees);
	virtual	status_t			SetDisplayOutputRotation(uint32 id,
									uint32 degrees);

	virtual sem_id				RetraceSemaphore();
	virtual	sem_id				OutputRetraceSemaphore(uint32 id);
	virtual	status_t			OutputScanLine(uint32 id, int32* _line,
									int32* _lines, bigtime_t* _scanStart,
									bigtime_t* _period);
	virtual status_t			WaitForRetrace(
									bigtime_t timeout = B_INFINITE_TIMEOUT);

	virtual status_t			SetDPMSMode(uint32 state);
	virtual uint32				DPMSMode();
	virtual uint32				DPMSCapabilities();

	virtual status_t			SetBrightness(float);
	virtual status_t			GetBrightness(float*);

	virtual status_t			GetAccelerantPath(BString& path);
	virtual status_t			GetDriverPath(BString& path);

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

	// cursor handling
	virtual	void				SetCursor(ServerCursor* cursor);
	virtual	void				SetCursorVisible(bool visible);
	virtual	void				MoveCursorTo(float x, float y);
	virtual	void				SetDragBitmap(const ServerBitmap* bitmap,
									const BPoint& offsetFromCursor);

	// frame buffer access
	virtual	RenderingBuffer*	FrontBuffer() const;
	virtual	RenderingBuffer*	BackBuffer() const;
	virtual	bool				IsDoubleBuffered() const;
	virtual	bool				FrontBufferIsPartial() const;

protected:
	virtual	void				_CopyBackToFront(/*const*/ BRegion& region);

	virtual	void				_DrawCursor(IntRect area) const;

	virtual	RenderingBuffer*	_CreateFlushShadow(uint32 width,
									uint32 height);
	virtual	bool				_DeviceCopiesShadows() const;
	virtual	bool				_CopyShadowByDevice(RenderingBuffer* shadow,
									const BRegion& region);
	virtual	bool				_CopyBackToShadowByDevice(
									RenderingBuffer* shadow,
									const BRegion& region);
			bool				_CopyRectsToShadow(DeviceSourceBuffer* from,
									DeviceSourceBuffer* to,
									const fill_rect_params* rects,
									uint32 count);

private:
			int					_OpenGraphicsDevice(int deviceNumber);
			bool				_RecursiveScan(const char* directory, int deviceNumber,
									int& count, char* _path);
			status_t			_OpenAccelerant(int device);
			status_t			_SetupDefaultHooks();
			RenderingBuffer*	_CreateDeviceBackBuffer(uint32 width,
									uint32 height);
			void				_UpdateHooksAfterModeChange();
			status_t			_UpdateModeList();
			status_t			_UpdateFrameBufferConfig();
			void				_RegionToRectParams(/*const*/ BRegion* region,
									uint32* count) const;
			uint32				_NativeColor(const rgb_color& color) const;
			status_t			_FindBestMode(const display_mode& compareMode,
									float compareAspectRatio,
									display_mode& modeFound,
									int32 *_diff = NULL) const;
			status_t			_SetFallbackMode(display_mode& mode) const;
			void				_SetSystemPalette();
			void				_SetGrayscalePalette();

	static	status_t			_DisplayRestoreThread(void* data);
	static	status_t			_DisplayChangeThread(void* data);
			status_t			_SetMode(const display_mode& mode, bool force);
			status_t			_UpdateBackBuffer();
			void				_UpdateHardwareCursor(bool force = false);

private:
			int					fCardFD;
			image_id			fAccelerantImage;
			GetAccelerantHook	fAccelerantHook;
			engine_token*		fEngineToken;
			sync_token			fSyncToken;

			// required hooks - guaranteed to be valid
			accelerant_mode_count	fAccGetModeCount;
			get_mode_list			fAccGetModeList;
			get_frame_buffer_config	fAccGetFrameBufferConfig;
			set_display_mode		fAccSetDisplayMode;
			get_display_mode		fAccGetDisplayMode;
			get_pixel_clock_limits	fAccGetPixelClockLimits;

			// optional accelerant hooks
			get_timing_constraints	fAccGetTimingConstraints;
			propose_display_mode	fAccProposeDisplayMode;
			get_preferred_display_mode fAccGetPreferredDisplayMode;
			get_monitor_info		fAccGetMonitorInfo;
			get_edid_info			fAccGetEDIDInfo;
			set_cursor_shape		fAccSetCursorShape;
			set_cursor_bitmap		fAccSetCursorBitmap;
			move_cursor				fAccMoveCursor;
			show_cursor				fAccShowCursor;

			// what the accelerant shows, while it shows the cursor
			ServerCursorReference	fHardwareCursor;
			// serializes the cursor hooks among themselves: a move takes no
			// exclusive lock, which would block the drawing threads and the
			// vertical blank flush behind every mouse move
			BLocker				fCursorHookLock;

			// dpms hooks
			dpms_capabilities	fAccDPMSCapabilities;
			dpms_mode			fAccDPMSMode;
			set_dpms_mode		fAccSetDPMSMode;

			// brightness hooks
			set_brightness		fAccSetBrightness;
			get_brightness		fAccGetBrightness;

			// overlay hooks
			overlay_count				fAccOverlayCount;
			overlay_supported_spaces	fAccOverlaySupportedSpaces;
			overlay_supported_features	fAccOverlaySupportedFeatures;
			allocate_overlay_buffer		fAccAllocateOverlayBuffer;
			release_overlay_buffer		fAccReleaseOverlayBuffer;
			get_overlay_constraints		fAccGetOverlayConstraints;
			allocate_overlay			fAccAllocateOverlay;
			release_overlay				fAccReleaseOverlay;
			configure_overlay			fAccConfigureOverlay;

			wait_for_display_restore fAccWaitForDisplayRestore;
			thread_id			fDisplayRestoreThread;
			bool				fQuitDisplayRestoreThread;

			// display layout hooks
			get_display_output_count fAccGetDisplayOutputCount;
			get_display_outputs	fAccGetDisplayOutputs;
			get_display_output_modes fAccGetDisplayOutputModes;
			set_display_layout	fAccSetDisplayLayout;
			set_display_output_rotation fAccSetDisplayOutputRotation;
			BLocker				fOverlayLock;
			int32				fOverlayChannels = 0;
			set_display_change_port fAccSetDisplayChangePort;
			get_display_output_retrace_semaphore
								fAccGetDisplayOutputRetraceSemaphore;
			get_display_output_scan_line
								fAccGetDisplayOutputScanLine;
			port_id				fDisplayChangePort;
			thread_id			fDisplayChangeThread;

			// copies to the screen made by the device
			create_frame_buffer_source fAccCreateFrameBufferSource;
			delete_frame_buffer_source fAccDeleteFrameBufferSource;
			copy_to_frame_buffer fAccCopyToFrameBuffer;
			create_frame_buffer_shadow fAccCreateFrameBufferShadow;
			copy_frame_buffer_source fAccCopyFrameBufferSource;
			frame_buffer_is_partial fAccFrameBufferIsPartial;

			frame_buffer_config	fFrameBufferConfig;
			int					fModeCount;
			display_mode*		fModeList;

			ObjectDeleter<RenderingBuffer>
								fBackBuffer;
			ObjectDeleter<AccelerantBuffer>
								fFrontBuffer;

			display_mode		fDisplayMode;
			bool				fInitialModeSwitch;

			sem_id				fRetraceSemaphore;

	mutable	fill_rect_params*	fRectParams;
	mutable	uint32				fRectParamsCount;
	mutable	blit_params*		fBlitParams;
	mutable	uint32				fBlitParamsCount;
};

#endif // ACCELERANT_HW_INTERFACE_H
