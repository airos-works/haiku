/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
// Run on an unobscured desktop. Uses the public screen capture path, so this
// also works on virtual displays without a mappable scanout buffer.
#include <Application.h>
#include <Bitmap.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>
#include <WindowEffects.h>

#include <math.h>
#include <stdio.h>


#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)


static uint32
sample(BScreen& screen, int x, int y)
{
	BBitmap* image = NULL;
	if (screen.GetBitmap(&image, false) != B_OK || image == NULL)
		return 0xffffffff;
	float scale = (image->Bounds().Width() + 1) / (screen.Frame().Width() + 1);
	const uint8* row = (const uint8*)image->Bits() + int(y * scale) * image->BytesPerRow();
	uint32 pixel = ((const uint32*)row)[int(x * scale)] & 0xffffff;
	delete image;
	printf("sample %d,%d = %06x\n", x, y, unsigned(pixel));
	return pixel;
}


int
main()
{
	BApplication app("application/x-vnd.airOS-window-effects-test");
	BScreen screen;
	if (!screen.Frame().Contains(BRect(0, 0, 599, 399)))
		return 77;
	BWindow* window = new BWindow(BRect(80, 100, 479, 339), "Window effects",
		B_TITLED_WINDOW, B_NOT_CLOSABLE);
	BView* view = new BView(window->Bounds(), "field", B_FOLLOW_ALL, 0);
	view->SetViewColor(200, 100, 40);
	window->AddChild(view);
	window->Show();
	snooze(600000);
	const uint32 original = 0xc86428;
	CHECK(sample(screen, 100, 280) == original);

	window_effect effects[B_MAX_WINDOW_EFFECTS];
	effects[0].frame.Set(-40, -50, 199, 300);
	effects[0].color = window_color_matrix::Gain(0.5f);
	if (!is_composited_desktop()) {
		CHECK(set_window_effects(window, effects, 1) == B_NOT_SUPPORTED);
		printf("PASS: classic desktop rejects window effects\n");
		return 0;
	}

	effects[1].frame.Set(100, 0, 299, 239);
	effects[1].color = window_color_matrix::Gain(-1, 1);
	CHECK(set_window_effects(window, effects, 2) == B_OK);
	snooze(100000);
	CHECK(sample(screen, 100, 280) == 0x643214);
	CHECK(sample(screen, 230, 280) == 0x9bcdeb);
	CHECK(sample(screen, 330, 280) == 0x379bd7);
	CHECK(sample(screen, 430, 280) == original);

	// A rejected transaction cannot disturb the previous presentation.
	CHECK(set_window_effects(window, NULL, 1) == B_BAD_VALUE);
	CHECK(set_window_effects(window, effects, B_MAX_WINDOW_EFFECTS + 1) == B_BAD_VALUE);
	effects[1].duration = -1;
	CHECK(set_window_effects(window, effects, 2) == B_BAD_VALUE);
	effects[1].duration = 0;
	effects[1].frame.left = NAN;
	CHECK(set_window_effects(window, effects, 2) == B_BAD_VALUE);
	effects[1].frame.left = 100;
	effects[1].color.values[1][1] = INFINITY;
	CHECK(set_window_effects(window, effects, 2) == B_BAD_VALUE);
	CHECK(sample(screen, 230, 280) == 0x9bcdeb);

	// No client drawing during the animation. The old coverage must
	// disappear, and the final presentation follows a move.
	effects[0].initialFrame.Set(0, 0, 99, 239);
	effects[0].frame.Set(300, 0, 399, 239);
	effects[0].initialColor = window_color_matrix::Gain(0);
	effects[0].duration = 600000;
	CHECK(set_window_effects(window, effects, 1) == B_OK);
	snooze(80000);
	uint32 start = sample(screen, 140, 280);
	CHECK(start < 0x643214);
	snooze(650000);
	CHECK(sample(screen, 140, 280) == original);
	CHECK(sample(screen, 430, 280) == 0x643214);
	CHECK(window->Lock());
	window->MoveTo(140, 110);
	window->Unlock();
	snooze(200000);
	CHECK(sample(screen, 430, 280) == original);
	CHECK(sample(screen, 490, 280) == 0x643214);

	// Sheet dimming is applied after the app's effect. Neither operation
	// may bake colors into the source.
	BWindow* sheet = new BWindow(BRect(0, 0, 130, 60), "Sheet", B_MODAL_WINDOW, 0);
	CHECK(sheet->SetSheetParent(window) == B_OK);
	sheet->Show();
	snooze(500000);
	CHECK(sample(screen, 490, 280) == 0x41200d);
	CHECK(sheet->Lock());
	sheet->Quit();
	snooze(500000);
	CHECK(sample(screen, 490, 280) == 0x643214);
	CHECK(set_window_effects(window, NULL, 0) == B_OK);
	snooze(100000);
	CHECK(sample(screen, 490, 280) == original);
	CHECK(window->Lock());
	window->Quit();
	printf("PASS: effect order, validation, animation, movement, sheets and reset\n");
	return 0;
}
