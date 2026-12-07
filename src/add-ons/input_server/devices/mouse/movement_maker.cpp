/*
 * Copyright 2008-2011, Clemens Zeidler <haiku@clemens-zeidler.de>
 * Copyright 2022-2025, Haiku, Inc. All rights reserved.
 * Copyright 2025, haikuos_fixes contributors.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Stephan Aßmus <superstippi@gmx.de>
 *		Augustin Cavalier <waddlesplash@gmail.com>
 *		Adrien Destugues <pulkomandy@pulkomandy.tk>
 *		Axel Dörfler <axeld@pinc-software.de>
 *		Fredrik Holmqvist <fredrik.holmqvist@gmail.com>
 *		Michael Kanis <mks@skweez.net>
 *		Sylvain Kerjean <sylvain_kerjean@hotmail.com>
 *		Murai Takashi <tmurai01@gmail.com>
 *		PawanYr <pawan.yerramilli@gmail.com>
 *		Samuel Rodríguez Pérez <samuelrp84@gmail.com>
 *		Clemens Zeidler <clemens.zeidler@googlemail.com>
 */

#include "movement_maker.h"

#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include <util/BitUtils.h>

//#define TRACE_MOVEMENT_MAKER

#ifdef TRACE_MOVEMENT_MAKER
#	include <String.h>
#	include <headers/private/shared/FunctionTracer.h>

	static int32 sFunctionDepth = -1;
#	define CALLED(x...)	FunctionTracer _ft(debug_printf, this, __PRETTY_FUNCTION__, sFunctionDepth)
#	define TRACE(x...)	do { BString _to; \
							_to.Append(' ', (sFunctionDepth + 1) * 2); \
							char _extra[1024]; \
							sprintf(_extra, x); \
							debug_printf("%p -> %s%s", this, _to.String(), _extra); \
						} while (0)
#	define LOG_EVENT(text...) do {} while (0)
#	define LOG_ERROR(text...) TRACE(text)
#else
#	define TRACE(x...)
#	define CALLED(x...)
#	define LOG_ERROR(x...)  do { debug_printf(x); } while(0)
#	define LOG_EVENT(x...)
#endif


// magic constants
#define SYN_WIDTH				(4100)
#define SYN_HEIGHT				(3140)


static int32
make_small(float value)
{
	return (int32)truncf(value);
}

static inline bool
two_fingers(const touchpad_movement* event) {
	return count_set_bits(event->fingers) == 2;
}


static inline bool
two_or_more_fingers(const touchpad_movement* event) {
	return count_set_bits(event->fingers) >= 2;
}


static inline bool
three_fingers(const touchpad_movement* event) {
	return count_set_bits(event->fingers) == 3;
}


static inline bool
three_or_more_fingers(const touchpad_movement* event) {
	return count_set_bits(event->fingers) > 2;
}


// #pragma mark -


void
MovementMaker::SetSettings(const touchpad_settings& settings)
{
	CALLED();

	fSettings = settings;
}


void
MovementMaker::SetSpecs(const touchpad_specs& specs)
{
	CALLED();

	fSpecs = specs;

	fAreaWidth = max_c(1, fSpecs.areaEndX - fSpecs.areaStartX);
	fAreaHeight = max_c(1, fSpecs.areaEndY - fSpecs.areaStartY);
}


void
MovementMaker::StartNewMovment()
{
	CALLED();

	if (fSettings.scroll_xstepsize <= 0)
		fSettings.scroll_xstepsize = 1;
	if (fSettings.scroll_ystepsize <= 0)
		fSettings.scroll_ystepsize = 1;

	fMovementMakerStarted = true;
	fScrollTrackingStarted = false;
	scrolling_x = 0;
	scrolling_y = 0;
}


// Compress movement beyond one calibrated unit per report.
static float
movement_units(float distance, float translation)
{
	float units = distance / translation;
	if (units > 1)
		return 1 + (units - 1) * 0.8f;
	if (units < -1)
		return -1 + (units + 1) * 0.8f;
	return units;
}


void
MovementMaker::GetMovement(uint32 posX, uint32 posY)
{
	CALLED();

	// Preserve fine motion until pointer gain and final pixel quantization.
	if (fMovementMakerStarted) {
		fMovementMakerStarted = false;
		fPreviousX = posX;
		fPreviousY = posY;
	}
	xDelta = movement_units((float(posX) - fPreviousX) * SYN_WIDTH / fAreaWidth, 12);
	yDelta = movement_units((float(posY) - fPreviousY) * SYN_HEIGHT / fAreaHeight, 12);
	fPreviousX = posX;
	fPreviousY = posY;
}


/*!	How far a finger that moves from \a tracked to \a position takes the
	scroll gesture: the tracked point follows the finger at up to \a margin
	behind it, so a finger resting on the touchpad (whose reported position
	flickers by a unit or so) scrolls nothing, while one that moves, however
	slowly, scrolls as far as it moves.
*/
static float
follow_with_hysteresis(float position, float& tracked, float margin)
{
	float distance = position - tracked;
	if (distance > margin)
		distance -= margin;
	else if (distance < -margin)
		distance += margin;
	else
		return 0;

	tracked += distance;
	return distance;
}


void
MovementMaker::GetScrolling(uint32 posX, uint32 posY, bool reverse)
{
	CALLED();

	int32 stepsX = 0, stepsY = 0;
	int32 directionMultiplier = reverse ? -1 : 1;

	// Follow each finger movement with a little hysteresis for resting fingers.
	float x = posX * (float)SYN_WIDTH / fAreaWidth;
	float y = posY * (float)SYN_HEIGHT / fAreaHeight;
	if (!fScrollTrackingStarted) {
		fScrollTrackingStarted = true;
		fScrollTrackX = x;
		fScrollTrackY = y;
	}

	// a unit and a half of the touchpad's own
	float marginX = 1.5f * SYN_WIDTH / fAreaWidth;
	float marginY = 1.5f * SYN_HEIGHT / fAreaHeight;
	float unitsX = movement_units(follow_with_hysteresis(x, fScrollTrackX, marginX), 20);
	float unitsY = movement_units(follow_with_hysteresis(y, fScrollTrackY, marginY), 20);

	// Apply scroll acceleration before rounding to whole wheel steps.
	if (fSettings.scroll_acceleration != 0) {
		float acceleration = 1 + sqrtf(unitsX * unitsX + unitsY * unitsY)
			* fSettings.scroll_acceleration / 50.0;
		unitsX *= acceleration;
		unitsY *= acceleration;
	}

	precise_x = 0;
	precise_y = 0;

	if (fSettings.scroll_xstepsize > 0) {
		precise_x = directionMultiplier * unitsX / fSettings.scroll_xstepsize;
		scrolling_x += directionMultiplier * unitsX;

		stepsX = make_small(scrolling_x / fSettings.scroll_xstepsize);

		scrolling_x -= stepsX * fSettings.scroll_xstepsize;
		xDelta = stepsX;
	} else {
		scrolling_x = 0;
		xDelta = 0;
	}

	if (fSettings.scroll_ystepsize > 0) {
		precise_y = -directionMultiplier * unitsY / fSettings.scroll_ystepsize;
		scrolling_y += directionMultiplier * unitsY;

		stepsY = make_small(scrolling_y / fSettings.scroll_ystepsize);

		scrolling_y -= stepsY * fSettings.scroll_ystepsize;
		yDelta = -1 * stepsY;
	} else {
		scrolling_y = 0;
		yDelta = 0;
	}
}


// #pragma mark -


#define fTapTimeOUT			200000

// The widest finger: a palm. A precision touchpad reports it in the frame in
// which a finger turned out to be one.
static const uint8 kPalmWidth = 15;


TouchpadMovement::TouchpadMovement()
{
	CALLED();

	fMovementStarted = false;
	fScrollingStarted = false;
	fScrollPhaseActive = false;
	fTapStarted = false;
	fTapTime = 0;
	fTapDeltaX = 0;
	fTapDeltaY = 0;
	fTapClicks = 0;
	fTapFingers = 0;
	fTapdragStarted = false;
		// (left as it was, it could hold the button down from the start)
	fValidEdgeMotion = false;
	fLastEdgeMotion = 0;
	fRestEdgeMotion = 0;
	fDoubleClick = false;
	fFingers = 0;
	fPalm = false;
	fClickLastTime = 0;
	fClickCount = 0;
	fButtonsState = 0;
	fPhysicalButtons = 0;
	fMappedPhysicalButtons = 0;
	fPreviousX = 0;
	fPreviousY = 0;
	click_speed = 500000;
}

TouchpadMovement::~TouchpadMovement() {
	CALLED();
}


status_t
TouchpadMovement::EventToMovement(const touchpad_movement* _event, mouse_movement* movement,
	bigtime_t& repeatTimeout, scroll_movement* scroll, pointer_movement* pointer)
{
	CALLED();

	if (!movement || !scroll || !pointer)
		return B_ERROR;

	pointer->x = 0;
	pointer->y = 0;
	scroll->x = 0;
	scroll->y = 0;
	scroll->phase = B_WHEEL_PHASE_NONE;
	precise_x = 0;
	precise_y = 0;

	TRACE("TM_EVENT: b:0x%" B_PRIx8 " nf:%" B_PRId8 " f:0x%" B_PRIx8
		" x:%" B_PRIu32 " y:%" B_PRIu32 " p:%" B_PRIu8 " w:%" B_PRIu8 "\n",
		_event->buttons,
		count_set_bits(_event->fingers),
		_event->fingers,
		_event->xPosition,
		_event->yPosition,
		_event->zPressure,
		_event->fingerWidth
	);
	TRACE("TM_STATUS: b:0x%" B_PRIx8 " %c%c%c%c%c%c"
		" dx:%.3f dy:%.3f"
		" tcks:%" B_PRId32 " cks:%" B_PRId32 "\n",
		fButtonsState,

		fMovementStarted	? 'M' : 'm',
		fScrollingStarted	? 'S' : 's',
		fTapStarted			? 'T' : 't',
		fTapdragStarted		? 'D' : 'd',
		fValidEdgeMotion	? 'E' : 'e',
		fDoubleClick		? 'C' : 'c',

		fTapDeltaX,
		fTapDeltaY,
		fTapClicks,
		fClickCount
	);

	movement->xdelta = 0;
	movement->ydelta = 0;
	movement->buttons = 0;
	movement->wheel_ydelta = 0;
	movement->wheel_xdelta = 0;
	movement->modifiers = 0;
	movement->clicks = 0;
	movement->timestamp = system_time();

	touchpad_movement event2 = *_event;
	// Choose the clickpad button on the physical down edge, not on each
	// contact report. Adding/lifting a finger must not turn a held right
	// button into a left button (or use a synthetic tap as the latch).
	if (_event->buttons != 0) {
		if (_event->buttons != fPhysicalButtons) {
			if (!_ClickFingerButtonEmulator(&event2))
				_SoftwareButtonAreas(&event2);
			fMappedPhysicalButtons = event2.buttons;
		}
		event2.buttons = fMappedPhysicalButtons;
	} else
		fMappedPhysicalButtons = 0;

	if (_event->buttons != 0 || fPhysicalButtons != 0) {
		// A physical click, including its release, owns the button state.
		// Do not leave a pending tap/double-tap to fire after release.
		fTapStarted = false;
		fTapdragStarted = false;
		fDoubleClick = false;
		fTapClicks = 0;
		fTapFingers = 0;
		if (_event->buttons != fPhysicalButtons)
			fValidEdgeMotion = false;
	}
	const touchpad_movement* event = &event2;

	// Where several fingers are is the point between them, which jumps when
	// one of them comes or goes (lifting two fingers after scrolling ends in
	// a frame with one): that is not a movement. Nor is the finger left of
	// several the start of a tap.
	uint32 fingers = count_set_bits(event->fingers);
	if (fingers != fFingers) {
		if (fingers != 0 && fFingers != 0) {
			StartNewMovment();
			if (fingers < fFingers)
				fMovementStarted = true;
		}
		fFingers = fingers;
	}

	// What a palm did was no tap, nor is anything until all lifts: a palm
	// often touches first and only then turns out to be one.
	if (event->fingerWidth >= kPalmWidth) {
		if (fTapStarted || fDoubleClick)
			TRACE("TouchpadMovement: a palm, no tap\n");
		fPalm = true;
		fTapStarted = false;
		fTapClicks = 0;
		fDoubleClick = false;
	} else if (event->zPressure < fSpecs.minPressure
		|| (event->xPosition == 0 && event->yPosition == 0))
		fPalm = false;

	if ((movement->timestamp - fTapTime) > fTapTimeOUT) {
		if (fTapStarted)
			TRACE("TouchpadMovement: tap gesture timed out\n");
		fTapStarted = false;
		if (!fDoubleClick
			|| (movement->timestamp - fTapTime) > 2 * fTapTimeOUT) {
			fTapClicks = 0;
		}
	}

	if (fTapStarted) {
		if (fTapFingers < 2 && two_fingers(event))
			fTapFingers = 2;
		else if (fTapFingers < 3 && three_fingers(event))
			fTapFingers = 3;
	}

	if (two_or_more_fingers(event)) {
		fTapClicks = 0;
		fTapdragStarted = false;
		if ((fSettings.edge_motion
			& (B_EDGE_MOTION_ON_BUTTON_CLICK_MOVE | B_EDGE_MOTION_ON_BUTTON_CLICK_DRAG)) != 0)
			fValidEdgeMotion = false;
	}

	if (event->zPressure >= fSpecs.minPressure
		&& event->zPressure < fSpecs.maxPressure
		&& ((event->fingerWidth >= 4 && event->fingerWidth <= 7)
			|| two_or_more_fingers(event))
		&& (event->xPosition != 0 || event->yPosition != 0)) {
		// The touch pad is in touch with at least one finger
		if (!_CheckScrollingToMovement(event, movement))
			_MoveToMovement(event, movement, pointer);
	} else
		_NoTouchToMovement(event, movement);

	if (fScrollingStarted) {
		scroll->x = precise_x;
		scroll->y = precise_y;
		// fingers resting on the touchpad are no news
		if (!fScrollPhaseActive)
			scroll->phase = B_WHEEL_PHASE_BEGAN;
		else if (precise_x != 0 || precise_y != 0)
			scroll->phase = B_WHEEL_PHASE_CHANGED;
		fScrollPhaseActive = true;
	} else if (fScrollPhaseActive) {
		// the fingers left the touchpad, or scrolling turned into moving
		scroll->phase = B_WHEEL_PHASE_ENDED;
		fScrollPhaseActive = false;
	}


	if (movement->buttons != 0 && event->buttons == 0 && !fTapdragStarted) {
		// A right/middle tap is a click, not a drag. The lift report has
		// synthesized its down edge; request a repeat to generate the up
		// edge even if the touchpad sends nothing else after the lift.
		repeatTimeout = 1000 * 20;
	} else if (fTapdragStarted || fValidEdgeMotion) {
		// We want the current event to be repeated in 50ms if no other
		// events occur in the interim.
		repeatTimeout = 1000 * 50;
	} else
		repeatTimeout = B_INFINITE_TIMEOUT;

	fPhysicalButtons = _event->buttons;
	return B_OK;
}


bool
TouchpadMovement::_ClickFingerButtonEmulator(touchpad_movement *event) {
	CALLED();

	if (event->buttons == kLeftButton) {
		// Only reinterpret the single clickpad switch, not real right/middle
		// buttons or combinations reported by a multi-button touchpad.
		// ClickFinger behaviour.
		// Simulate with 2 fingers click => right button click
		// Simulate with 3 fingers click => middle button click
		if (fSettings.finger_click && two_fingers(event)) {
			event->buttons = 2;
			return true;
		} else if (fSettings.finger_click && three_fingers(event)) {
			event->buttons = 4;
			return true;
		}
	}

	return false;
}


void
TouchpadMovement::_SoftwareButtonAreas(touchpad_movement *event) {
	CALLED();

	if (!fSettings.software_button_areas || event->buttons != kLeftButton)
		return;

	uint32 x = event->xPosition != 0 ? event->xPosition : fPreviousX;
	uint32 y = event->yPosition != 0 ? event->yPosition : fPreviousY;
	if (y == 0 || y >= (uint32)fSpecs.areaEndY / 5)
		return;

	// The middle button occupies the central sixth of the bottom strip.
	if (x > (uint32)fSpecs.areaEndX / 12 * 7)
		event->buttons = kRightButton;
	else if (x > (uint32)fSpecs.areaEndX / 12 * 5)
		event->buttons = kMiddleButton;
}

// in pixel per second
const int32 kEdgeMotionSpeed = 200;


bool
TouchpadMovement::_EdgeMotion(const touchpad_movement *event, mouse_movement *movement,
	bool validStart, pointer_movement* pointer)
{
	CALLED();

	float xdelta = 0;
	float ydelta = 0;

	bigtime_t time = system_time();
	if (fLastEdgeMotion != 0) {
		xdelta = fRestEdgeMotion + kEdgeMotionSpeed *
			float(time - fLastEdgeMotion) / (1000 * 1000);
		fRestEdgeMotion = xdelta - int32(xdelta);
		ydelta = xdelta;
	} else {
		fRestEdgeMotion = 0;
	}

	bool inXEdge = false;
	bool inYEdge = false;

	if (int32(event->xPosition) < fSpecs.areaStartX + fSpecs.edgeMotionWidth) {
		inXEdge = true;
		xdelta *= -1;
	} else if (event->xPosition > uint16(
		fSpecs.areaEndX - fSpecs.edgeMotionWidth)) {
		inXEdge = true;
	}

	if (int32(event->yPosition) < fSpecs.areaStartY + fSpecs.edgeMotionWidth) {
		inYEdge = true;
		ydelta *= -1;
	} else if (event->yPosition > uint16(
		fSpecs.areaEndY - fSpecs.edgeMotionWidth)) {
		inYEdge = true;
	}

	// for a edge motion the drag has to be started in the middle of the pad
	// TODO: this is difficult to understand simplify the code
	if (inXEdge && validStart) {
		movement->xdelta = make_small(xdelta);
		pointer->x = movement->xdelta;
	}
	if (inYEdge && validStart) {
		movement->ydelta = make_small(ydelta);
		pointer->y = movement->ydelta;
	}

	if (!inXEdge && !inYEdge)
		fLastEdgeMotion = 0;
	else
		fLastEdgeMotion = time;

	if ((inXEdge || inYEdge) && !validStart)
		return false;

	return true;
}


/*!	If a button has been clicked (movement->buttons must be set accordingly),
	this function updates the fClickCount, as well as the
	\a movement's clicks field.
	Also, it sets the button state from movement->buttons.
*/
void
TouchpadMovement::_UpdateButtons(mouse_movement *movement)
{
	CALLED();

	// set click count correctly according to double click timeout
	if (movement->buttons != 0 && fButtonsState == 0) {
		if (fClickLastTime + click_speed > movement->timestamp)
			fClickCount++;
		else
			fClickCount = 1;

		fClickLastTime = movement->timestamp;
	}

	if (movement->buttons != 0)
		movement->clicks = fClickCount;

	fButtonsState = movement->buttons;
}


void
TouchpadMovement::_NoTouchToMovement(const touchpad_movement *event,
	mouse_movement *movement)
{
	CALLED();

	uint32 buttons = event->buttons;

	if (fMovementStarted)
		TRACE("TouchpadMovement: no touch event\n");

	fScrollingStarted = false;
	fMovementStarted = false;
	fLastEdgeMotion = 0;

	if (fTapdragStarted
		&& (movement->timestamp - fTapTime) < fTapTimeOUT) {
		buttons = kLeftButton;
	}

	// if the movement stopped switch off the tap drag when timeout is expired
	if ((movement->timestamp - fTapTime) > fTapTimeOUT) {
		if (fTapdragStarted)
			TRACE("TouchpadMovement: tap drag gesture timed out\n");
		fTapdragStarted = false;
		fValidEdgeMotion = false;
	}

	if (fabsf(fTapDeltaX) > 15 || fabsf(fTapDeltaY) > 15) {
		fTapStarted = false;
		fTapClicks = 0;
	}

	if (fTapStarted || fDoubleClick) {
		TRACE("TouchpadMovement: tap gesture\n");
		fTapClicks++;

		if (fTapClicks > 1) {
			TRACE("TouchpadMovement: empty click\n");
			buttons = kNoButton;
			fTapClicks = 0;
			fDoubleClick = true;
		} else {
			if (fTapFingers == 2) {
				buttons = kRightButton;
			} else if (fTapFingers == 3) {
				buttons = kMiddleButton;
			} else {
				buttons = kLeftButton;
				fTapdragStarted = true;
			}
			fTapStarted = false;
			fDoubleClick = false;
			fTapFingers = 0;
		}
	}

	movement->buttons = buttons;
	_UpdateButtons(movement);
}


void
TouchpadMovement::_MoveToMovement(const touchpad_movement *event, mouse_movement *movement,
	pointer_movement* pointer)
{
	CALLED();

	bool isStartOfMovement = false;

	TRACE("TouchpadMovement: movement event\n");
	if (!fMovementStarted) {
		isStartOfMovement = true;
		fMovementStarted = true;
		StartNewMovment();
	}

	GetMovement(event->xPosition, event->yPosition);

	movement->xdelta = make_small(xDelta);
	movement->ydelta = make_small(yDelta);

	// tap gesture
	pointer->x = xDelta;
	pointer->y = yDelta;
	fTapDeltaX += xDelta;
	fTapDeltaY += yDelta;

	if (fTapdragStarted) {
		movement->buttons = kLeftButton;
		movement->clicks = 0;

		if (fSettings.edge_motion & B_EDGE_MOTION_ON_TAP_DRAG
			|| (event->buttons && (fSettings.edge_motion & B_EDGE_MOTION_ON_BUTTON_CLICK_DRAG)))
			fValidEdgeMotion = _EdgeMotion(event, movement, fValidEdgeMotion, pointer);
		TRACE("TouchpadMovement: tap drag\n");
	} else {
		if (fSettings.edge_motion & B_EDGE_MOTION_ON_MOVE
			|| (event->buttons && (fSettings.edge_motion & B_EDGE_MOTION_ON_BUTTON_CLICK_MOVE)))
			fValidEdgeMotion = _EdgeMotion(event, movement, fValidEdgeMotion, pointer);
		TRACE("TouchpadMovement: movement set buttons\n");
		movement->buttons = event->buttons;
	}

	if (isStartOfMovement)
		_CheckTapStarted(event);

	_UpdateButtons(movement);
}


/*!	Checks if this is a scrolling event or not, and also actually does the
	scrolling work if it is.

	\return \c true if this was a scrolling event, \c false if not.
*/
bool
TouchpadMovement::_CheckScrollingToMovement(const touchpad_movement *event,
	mouse_movement *movement)
{
	CALLED();

	bool isSideScrollingV = false;
	bool isSideScrollingH = false;

	// if a button is pressed don't allow to scroll
	if (event->buttons != 0)
		return false;

	if ((fSpecs.areaEndX - fAreaWidth * fSettings.scroll_rightrange
			< event->xPosition && !fMovementStarted
		&& fSettings.scroll_rightrange > 0.000001)
			|| fSettings.scroll_rightrange > 0.999999) {
		isSideScrollingV = true;
	}

	if ((fSpecs.areaStartY + fAreaHeight * fSettings.scroll_bottomrange
				> event->yPosition && !fMovementStarted
			&& fSettings.scroll_bottomrange > 0.000001)
				|| fSettings.scroll_bottomrange > 0.999999) {
		isSideScrollingH = true;
	}

	if (!isSideScrollingV && !isSideScrollingH) {
		if (!two_or_more_fingers(event))
			return false;

		if (!fMovementStarted) {
			fMovementStarted = true;
			StartNewMovment();
			_CheckTapStarted(event);
		}
	}

	bool isTwoFingerScrolling = two_fingers(event)
		&& fSettings.scroll_twofinger;

	if (isTwoFingerScrolling) {
		// two finger scrolling is enabled
		isSideScrollingV = true;
		isSideScrollingH = fSettings.scroll_twofinger_horizontal;
	}

	if (!isSideScrollingV && !isSideScrollingH) {
		fScrollingStarted = false;
		return true;
	}

	TRACE("TouchpadMovement: scroll event\n");

	if (!fScrollingStarted) {
		fScrollingStarted = true;
		StartNewMovment();
	}

	GetScrolling(event->xPosition, event->yPosition, isTwoFingerScrolling
			? fSettings.scroll_twofinger_natural_scrolling
			: fSettings.scroll_reverse);
	movement->wheel_ydelta = make_small(yDelta);
	movement->wheel_xdelta = make_small(xDelta);

	if (isSideScrollingV && !isSideScrollingH) {
		movement->wheel_xdelta = 0;
		precise_x = 0;
	} else if (isSideScrollingH && !isSideScrollingV) {
		movement->wheel_ydelta = 0;
		precise_y = 0;
	}

	if (movement->wheel_xdelta != 0 || movement->wheel_ydelta != 0) {
		fTapStarted = false;
		fTapClicks = 0;
		fTapdragStarted = false;
		fValidEdgeMotion = false;
	}

	fButtonsState = movement->buttons;

	return true;
}


void
TouchpadMovement::_CheckTapStarted(const touchpad_movement *event)
{
	// use only a fraction of pressure range, the max pressure seems to be
	// to high
	float pressure = 20 * (event->zPressure - fSpecs.minPressure)
		/ (fSpecs.realMaxPressure - fSpecs.minPressure);
	if (!fTapStarted && !fPalm && event->buttons == 0 && fPhysicalButtons == 0
		&& fSettings.tapgesture_sensibility > 0.
		&& fSettings.tapgesture_sensibility > (20 - pressure)) {
		TRACE("TouchpadMovement: tap started\n");
		fTapStarted = true;
		fTapTime = system_time();
		fTapDeltaX = 0;
		fTapDeltaY = 0;
		fTapFingers = 0;

		if (two_fingers(event))
			fTapFingers = 2;
		else if (three_fingers(event))
			fTapFingers = 3;
	}
}
