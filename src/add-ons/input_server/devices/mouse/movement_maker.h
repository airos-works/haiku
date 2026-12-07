/*
 * Copyright 2008-2011, Clemens Zeidler <haiku@clemens-zeidler.de>
 * Copyright 2022-2025, Haiku, Inc. All rights reserved.
 * Copyright 2025, haikuos_fixes contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef MOVEMENT_MAKER_H
#define MOVEMENT_MAKER_H

#include <Input.h>
#include <OS.h>

#include <keyboard_mouse_driver.h>
#include <touchpad_settings.h>


class MovementMaker {
public:
			void				SetSpecs(const touchpad_specs& specs);
			void				SetSettings(const touchpad_settings& settings);

			float				xDelta;
			float				yDelta;

			float				scrolling_x;
			float				scrolling_y;

			// the last scroll movement in wheel steps, before rounding
			float				precise_x;
			float				precise_y;
	
protected:
			void				StartNewMovment();
			void				GetMovement(uint32 posX, uint32 posY);
			void				GetScrolling(uint32 posX, uint32 posY, bool reverse);

			touchpad_specs		fSpecs;
			touchpad_settings	fSettings;

			int32				fAreaWidth;
			int32				fAreaHeight;

private:
			bool				fMovementMakerStarted;

			// where the scroll gesture's fingers are taken to be, in the
			// calibrated units, following them with some hysteresis
			bool				fScrollTrackingStarted;
			float				fScrollTrackX;
			float				fScrollTrackY;

protected:
			uint32				fPreviousX;
			uint32				fPreviousY;
};


enum button_ids
{
	kNoButton = 0x00,
	kLeftButton = 0x01,
	kRightButton = 0x02,
	kMiddleButton = 0x04
};


// What a touchpad scroll gesture did, for pixel-precise scrolling
struct scroll_movement {
	float	x;		// wheel steps, not rounded to whole ones
	float	y;
	int32	phase;	// input_wheel_phase; B_WHEEL_PHASE_NONE: not scrolling
};


// Pointer deltas before speed/acceleration and final pixel quantization.
struct pointer_movement {
	float x;
	float y;
};


class TouchpadMovement : public MovementMaker {
public:
								TouchpadMovement();
	virtual						~TouchpadMovement();

			status_t			EventToMovement(const touchpad_movement *event,
									mouse_movement *movement, bigtime_t &repeatTimeout,
									scroll_movement *scroll, pointer_movement *pointer);

			bigtime_t			click_speed;
private:
			void				_UpdateButtons(mouse_movement *movement);
			bool				_EdgeMotion(const touchpad_movement *event,
									mouse_movement *movement, bool validStart,
									pointer_movement *pointer);
	inline	bool				_ClickFingerButtonEmulator(touchpad_movement *event);
	inline	void				_SoftwareButtonAreas(touchpad_movement *event);
	inline	void				_NoTouchToMovement(const touchpad_movement *event,
									mouse_movement *movement);
	inline	void				_MoveToMovement(const touchpad_movement *event,
									mouse_movement *movement, pointer_movement *pointer);
	inline	bool				_CheckScrollingToMovement(const touchpad_movement *event,
									mouse_movement *movement);
	inline	void				_CheckTapStarted(const touchpad_movement *event);


			bool				fMovementStarted;
			bool				fScrollingStarted;
			bool				fScrollPhaseActive;
			bool				fTapStarted;
			bigtime_t			fTapTime;
			float				fTapDeltaX;
			float				fTapDeltaY;
			int32				fTapClicks;
			int32				fTapFingers;
			bool				fTapdragStarted;
			bool				fPalm;
				// a palm touched: no taps until everything lifted

			bool				fValidEdgeMotion;
			bigtime_t			fLastEdgeMotion;
			float				fRestEdgeMotion;

			bool				fDoubleClick;
			uint32				fFingers;

			bigtime_t			fClickLastTime;
			int32				fClickCount;
			uint32				fButtonsState;
			uint32				fPhysicalButtons;
			uint32				fMappedPhysicalButtons;
};


#endif
