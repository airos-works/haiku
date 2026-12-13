/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


#include "Playground.h"


int
main()
{
	BApplication app("application/x-vnd.airOS-mobile-kit-test");

	// A disabled control cannot change from a keystroke or a virtual press.
	Checkbox check("check", "Flag", NULL);
	check.SetEnabled(false);
	const char space = B_SPACE;
	check.KeyDown(&space, 1);
	if (check.Value() != 0)
		return 1;

	RangeSlider range("range", NULL, -10, 50);
	range.SetRange(-20, 80);
	if (range.Lower() != -10 || range.Upper() != 50)
		return 1;
	range.SetRange(40, 5);
	if (range.Lower() != 5 || range.Upper() != 5)
		return 1;
	range.KeyDown(&space, 1);
	const char up = B_UP_ARROW;
	range.KeyDown(&up, 1);
	if (range.Lower() != 5 || range.Upper() != 6)
		return 1;

	RadioGroup radio("order", NULL);
	radio.AddOption("First");
	radio.AddOption("Second");
	radio.SetValue(0);
	const char next = B_DOWN_ARROW;
	radio.KeyDown(&next, 1);
	radio.KeyDown(&next, 1);
	if (radio.Value() != 1)
		return 1;

#ifdef __x86_64__
	// The pixel references use the x86_64 release image's font renderer.
	return RunVisualMatrix(NULL);
#else
	return 0;
#endif
}
