/*
 * Copyright 2025, haikuos_fixes contributors.
 * Distributed under the terms of the MIT License.
 */

#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "movement_maker.h"
#include "pointer_math.h"

class TestMovement : public MovementMaker {
public:
    using MovementMaker::StartNewMovment;
    using MovementMaker::GetMovement;
    using MovementMaker::GetScrolling;
};

int main() {
    TestMovement maker{};
    touchpad_specs specs{};
    specs.areaEndX = 3495;
    specs.areaEndY = 2176;
    maker.SetSpecs(specs);
    maker.SetSettings(kDefaultTouchpadSettings);
    maker.StartNewMovment();
    maker.GetMovement(1000, 1000);
    assert(maker.xDelta == 0 && maker.yDelta == 0);
    maker.GetMovement(1001, 1000);
    assert(maker.xDelta > 0 && maker.xDelta < 1 && maker.yDelta == 0);

    float rx = 0, ry = 0;
    int32 dx = 0, dy = 0;
    int totalX = 0, totalY = 0, events = 0;
    maker.StartNewMovment();
    maker.GetMovement(1000, 1000);
    for (int i = 1; i <= 600; ++i) {
        maker.GetMovement(1000 + i, 1000 + i);
        ComputeTouchpadPointer(maker.xDelta, maker.yDelta, 131072, 65536,
            dx, dy, rx, ry);
        assert(dx >= 0 && dx <= 1 && dy >= 0 && dy <= 1);
        totalX += dx; totalY += dy;
        events += (dx != 0 || dy != 0);
    }
    assert(totalX > 100 && totalY > 100 && events > 100);
    // A stationary finger must not reaccelerate fractional distance or drift.
    float savedX = rx, savedY = ry;
    for (int i = 0; i < 10000; ++i) {
        ComputeTouchpadPointer(0, 0, 131072, 65536, dx, dy, rx, ry);
        assert(dx == 0 && dy == 0 && rx == savedX && ry == savedY);
    }
    // Reverse direction: signed fractional deltas and symmetric quantization.
    rx = ry = 0;
    int reverseX = 0, reverseY = 0;
    maker.StartNewMovment();
    maker.GetMovement(1600, 1600);
    for (int i = 1; i <= 600; ++i) {
        maker.GetMovement(1600 - i, 1600 - i);
        ComputeTouchpadPointer(maker.xDelta, maker.yDelta, 131072, 65536,
            dx, dy, rx, ry);
        assert(dx <= 0 && dx >= -1 && dy <= 0 && dy >= -1);
        reverseX += dx; reverseY += dy;
    }
    assert(reverseX == -totalX && reverseY == -totalY);
    // New contact/gesture rebases its coordinates instead of jumping.
    maker.StartNewMovment();
    maker.GetMovement(3000, 2000);
    assert(maker.xDelta == 0 && maker.yDelta == 0);
    maker.GetMovement(2999, 1999);
    assert(maker.xDelta < 0 && maker.yDelta < 0);
    // Exercise the event-to-pointer handoff.
    TouchpadMovement touch;
    specs.minPressure = 10;
    specs.maxPressure = 200;
    specs.realMaxPressure = 100;
    touch.SetSpecs(specs);
    touchpad_settings settings = kDefaultTouchpadSettings;
    settings.tapgesture_sensibility = 0;
    settings.edge_motion = 0;
    touch.SetSettings(settings);
    touchpad_movement input{};
    input.xPosition = 1000; input.yPosition = 1000;
    input.zPressure = 50; input.fingerWidth = 4; input.fingers = 1;
    mouse_movement output{};
    scroll_movement scroll{};
    pointer_movement pointer{};
    bigtime_t timeout = B_INFINITE_TIMEOUT;
    assert(touch.EventToMovement(&input, &output, timeout, &scroll, &pointer) == B_OK);
    assert(pointer.x == 0 && pointer.y == 0);
    input.xPosition++;
    assert(touch.EventToMovement(&input, &output, timeout, &scroll, &pointer) == B_OK);
    assert(pointer.x > 0 && pointer.x < 1 && output.xdelta == 0);
    input.fingers = 3; // two fingers, rebase before starting scrolling
    input.xPosition = 1500;
    assert(touch.EventToMovement(&input, &output, timeout, &scroll, &pointer) == B_OK);
    assert(pointer.x == 0 && pointer.y == 0);
    input.fingers = 1;
    input.xPosition = 2000;
    assert(touch.EventToMovement(&input, &output, timeout, &scroll, &pointer) == B_OK);
    assert(pointer.x == 0 && pointer.y == 0);
    puts("PASS: real event path keeps fractional motion; finger changes do not jump");
    puts("PASS: real movement code emits subpixel deltas and one-pixel steps at 2x speed");
    puts("PASS: diagonal/reverse symmetry, stationary remainder, contact rebasing");
    printf("600 fine diagonal samples: %d x-pixels, %d y-pixels, %d emitted movements\n",
        totalX, totalY, events);
}
