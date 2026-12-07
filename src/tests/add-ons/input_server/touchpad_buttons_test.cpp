/*
 * Copyright 2025, haikuos_fixes contributors.
 * Distributed under the terms of the MIT License.
 */

#undef NDEBUG
#include <assert.h>
#include <new>
#include <stdio.h>
#include <string.h>
#include <OS.h>
#include "movement_maker.h"

// Deliberately dirty storage: MouseDevice embeds this object in a heap allocation,
// so static zero-initialization must not hide missing constructor initialization.
struct Fixture {
    alignas(TouchpadMovement) unsigned char storage[sizeof(TouchpadMovement)];
    TouchpadMovement* maker;
    touchpad_movement input{};
    mouse_movement output{};
    scroll_movement scroll{};
    pointer_movement pointer{};
    bigtime_t timeout = B_INFINITE_TIMEOUT;

    Fixture(bool fingerClick = false, bool areas = false) {
        memset(storage, 0xa5, sizeof(storage));
        maker = new (storage) TouchpadMovement;
        touchpad_specs specs{};
        specs.areaEndX = 3495; specs.areaEndY = 2176;
        specs.minPressure = 0; specs.realMaxPressure = 50; specs.maxPressure = 255;
        maker->SetSpecs(specs);
        touchpad_settings settings = kDefaultTouchpadSettings;
        settings.tapgesture_sensibility = 20;
        settings.edge_motion = 0;
        settings.finger_click = fingerClick;
        settings.software_button_areas = areas;
        maker->SetSettings(settings);
        maker->click_speed = 500000;
    }
    ~Fixture() { maker->~TouchpadMovement(); }
    void contact(uint32 fingers = 1, uint32 x = 1000, uint32 y = 1000) {
        input.xPosition = x; input.yPosition = y;
        input.zPressure = 50; input.fingerWidth = 4; input.fingers = fingers;
    }
    void lift() { input = {}; }
    void expect(uint32 buttons) {
        assert(maker->EventToMovement(&input, &output, timeout, &scroll, &pointer) == B_OK);
        if (output.buttons != buttons) {
            fprintf(stderr, "buttons: expected %u, got %u\n", buttons, output.buttons);
            assert(false);
        }
    }
};

int main() {
    // A physical press coincident with first contact must not rearm tapping.
    for (uint32 button = 1; button <= 2; ++button) {
        Fixture f;
        f.expect(0);
        f.contact(); f.input.buttons = button; f.expect(button);
        assert(f.output.clicks == 1);
        f.input.buttons = 0; f.expect(0); // release, finger still resting
        assert(f.timeout == B_INFINITE_TIMEOUT);
        f.lift(); f.expect(0); // no phantom tap after lifting
        for (int i = 0; i < 20; ++i) f.expect(0);
    }
    // Release all contacts and the button in the same report.
    {
        Fixture f;
        f.contact(); f.input.buttons = 1; f.expect(1);
        f.lift(); f.expect(0);
    }
    // Physical buttons override an already pending tap and a synthetic drag.
    {
        Fixture f;
        f.contact(); f.expect(0);
        f.input.buttons = 2; f.expect(2);
        f.lift(); f.expect(0);
        f.contact(); f.expect(0);
        f.lift(); f.expect(1); // ordinary tap still works
        assert(f.timeout != B_INFINITE_TIMEOUT);
        f.contact(); f.input.buttons = 2; f.expect(2);
        f.lift(); f.expect(0);
        assert(f.timeout == B_INFINITE_TIMEOUT);
    }
    // Clickfinger is latched until physical release, even if fingers change.
    {
        Fixture f(true);
        f.contact(3); f.input.buttons = 1; f.expect(2);
        f.contact(1); f.expect(2);
        f.input.fingers = 0; f.expect(2);
        f.lift(); f.expect(0);
        f.contact(1); f.input.buttons = 1; f.expect(1);
        f.contact(3); f.expect(1);
        f.lift(); f.expect(0);
    }
    // Area selection must not inherit the preceding synthetic left tap.
    {
        Fixture f(false, true);
        f.contact(); f.expect(0);
        f.lift(); f.expect(1);
        f.contact(1, 3200, 100); f.input.buttons = 1; f.expect(2);
        f.contact(1, 100, 1000); f.expect(2);
        f.lift(); f.expect(0);
    }
    // Real right/middle buttons must not be remapped by clickpad emulation.
    {
        Fixture f(true, true);
        f.contact(3, 100, 100); f.input.buttons = 2; f.expect(2);
        f.input.buttons = 4; f.expect(4);
        f.input.buttons = 3; f.expect(3);
        f.lift(); f.expect(0);
    }
    // Release while entering two-finger scrolling must reach the caller.
    {
        Fixture f(true);
        f.contact(3); f.input.buttons = 1; f.expect(2);
        f.input.buttons = 0; f.expect(0);
        f.lift(); f.expect(0);
    }
    // Two/three-finger taps need an explicit timeout: after lift the device
    // may stay silent forever. Replay that lift exactly as MouseDevice does
    // on timeout, without inventing a new hardware/contact event.
    const uint32 multiFingerMasks[] = {3, 7};
    for (uint32 fingers : multiFingerMasks) {
        Fixture f;
        f.contact(fingers); f.expect(0);
        f.lift(); f.expect(fingers == 3 ? 2 : 4);
        assert(f.timeout > 0 && f.timeout <= 20000);
        snooze(f.timeout);
        f.expect(0);
        assert(f.timeout == B_INFINITE_TIMEOUT);
        f.expect(0);
    }
    // Lifting two fingers one at a time must release the resulting right tap.
    {
        Fixture f;
        f.contact(3); f.expect(0);
        f.contact(1); f.expect(0);
        f.lift(); f.expect(2);
        assert(f.timeout > 0 && f.timeout <= 20000);
        f.expect(0);
        assert(f.timeout == B_INFINITE_TIMEOUT);
    }
    // A fresh contact before timeout also releases the synthetic right button.
    {
        Fixture f;
        f.contact(3); f.expect(0);
        f.lift(); f.expect(2);
        f.contact(1); f.expect(0);
        assert(f.timeout == B_INFINITE_TIMEOUT);
    }
    // An ordinary tap still releases when its existing drag timeout expires.
    {
        Fixture f;
        f.contact(); f.expect(0);
        f.lift(); f.expect(1);
        snooze(220000);
        f.expect(0);
        assert(f.timeout == B_INFINITE_TIMEOUT);
    }
    puts("PASS: immediate physical L/R release, no post-release tap, initialized state");
    puts("PASS: clickfinger/area latch, physical override of tap-drag, scrolling release");
    puts("PASS: right/middle taps release on timeout with no new hardware reports");
    puts("PASS: ordinary tapping and its timeout remain functional");
}
