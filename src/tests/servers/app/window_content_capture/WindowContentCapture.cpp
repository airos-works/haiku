// SPDX-License-Identifier: MIT

#include <Application.h>
#include <Bitmap.h>
#include <OS.h>
#include <View.h>
#include <Window.h>
#include <WindowInfo.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>


class ColourView : public BView {
public:
	ColourView(BRect bounds, rgb_color colour)
		:
		BView(bounds, "colour", B_FOLLOW_ALL, B_WILL_DRAW),
		fColour(colour)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	void Draw(BRect) override
	{
		SetHighColor(fColour);
		FillRect(Bounds());
		atomic_add(&fDraws, 1);
	}

	bool WaitForDraw()
	{
		bigtime_t deadline = system_time() + 5000000;
		while (atomic_get(&fDraws) == 0 && system_time() < deadline)
			snooze(10000);
		return atomic_get(&fDraws) > 0;
	}

private:
	rgb_color	fColour;
	int32		fDraws = 0;
};


static BWindow*
open_window(const char* title, rgb_color colour)
{
	BWindow* window = new BWindow(BRect(96, 96, 223, 223), title,
		B_NO_BORDER_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL, B_NOT_RESIZABLE | B_NOT_ZOOMABLE);
	ColourView* view = new ColourView(window->Bounds(), colour);
	window->AddChild(view);
	window->Show();
	return view->WaitForDraw() ? window : NULL;
}


static int32
find_token(const char* name)
{
	int32 count = 0;
	int32 result = -1;
	int32* tokens = get_token_list(getpid(), &count);
	for (int32 i = 0; tokens != NULL && i < count; ++i) {
		client_window_info* info = get_window_info(tokens[i]);
		if (info != NULL && strcmp(info->name, name) == 0)
			result = info->server_token;
		free(info);
	}
	free(tokens);
	return result;
}


static bool
check_colour(int32 token)
{
	BBitmap bitmap(BRect(0, 0, 127, 127), B_RGB32);
	if (bitmap.InitCheck() != B_OK)
		return false;
	memset(bitmap.Bits(), 0, bitmap.BitsLength());
	status_t status = BPrivate::read_window_content_bitmap(token, &bitmap, 2000000);
	if (status != B_OK) {
		fprintf(stderr, "Window content: %s\n", strerror(status));
		return false;
	}
	for (int y = 0; y < 128; ++y) {
		const uint8* row = (const uint8*)bitmap.Bits() + y * bitmap.BytesPerRow();
		for (int x = 0; x < 128; ++x) {
			const uint8* pixel = row + 4 * x;
			if (pixel[0] != 0x33 || pixel[1] != 0x77 || pixel[2] != 0xcc)
				return false;
		}
	}
	return true;
}


int
main()
{
	BApplication application("application/x-vnd.Haiku-window-content-test");
	const char* title = "Window content fixture";
	BWindow* target = open_window(title, (rgb_color){0xcc, 0x77, 0x33, 255});
	int32 token = find_token(title);
	if (target == NULL || token < 0 || !check_colour(token))
		return 1;
	BWindow* cover = open_window("Window cover fixture",
		(rgb_color){0x11, 0x22, 0xaa, 255});
	if (cover == NULL || !check_colour(token))
		return 1;
	if (!cover->Lock())
		return 1;
	cover->Quit();
	if (!target->Lock())
		return 1;
	target->Hide();
	target->Unlock();
	BBitmap bitmap(BRect(0, 0, 127, 127), B_RGB32);
	status_t status = BPrivate::read_window_content_bitmap(token, &bitmap, 2000000);
	if (status != B_BUSY)
		return 1;
	printf("The selected window kept its colour uncovered and covered. A hidden window returned B_BUSY.\n");
	return 0;
}
