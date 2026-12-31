/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

// Run on an unobscured desktop. Exercise real window opacity, the transparent
// window filter and the team Overview shortcut. Restore the original blur bit
// before testing Overview. No global animation settings are required.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <AppServerLink.h>
#include <Bitmap.h>
#include <Screen.h>
#include <ServerProtocol.h>
#include <View.h>
#include <Window.h>
#include <WindowEffects.h>

#include "DisplayBuffer.h"
#include "EffectStats.h"


static bool
get_effects(uint32& effects)
{
	BPrivate::AppServerLink link;
	link.StartMessage(AS_GET_COMPOSITOR_EFFECTS);
	int32 status;
	return link.FlushWithReply(status) == B_OK && status == B_OK
		&& link.Read<uint32>(&effects) == B_OK;
}


static bool
set_blur(bool enabled)
{
	uint32 effects;
	if (!get_effects(effects))
		return false;
	if (((effects & kBlurTransparent) != 0) == enabled)
		return true;
	{
		BPrivate::AppServerLink link;
		link.StartMessage(AS_SET_COMPOSITOR_EFFECTS);
		link.Attach<uint32>(effects ^ kBlurTransparent);
		if (link.Flush() != B_OK)
			return false;
	}
	return get_effects(effects) && ((effects & kBlurTransparent) != 0) == enabled;
}


static bool
key(int32 code, int32 modifiers)
{
	port_id input = find_port("input server events");
	for (int i = 0; i < 2; i++) {
		BMessage message(i ? B_UNMAPPED_KEY_UP : B_UNMAPPED_KEY_DOWN);
		message.AddInt64("when", system_time());
		message.AddInt32("key", code);
		message.AddInt32("modifiers", modifiers);
		char buffer[1024];
		if (message.Flatten(buffer, sizeof(buffer)) != B_OK
			|| write_port_etc(input, 0, buffer, message.FlattenedSize(),
				B_RELATIVE_TIMEOUT, 500000) != B_OK)
			return false;
	}
	return true;
}


class Sample {
public:
	Sample(BScreen& screen, DisplayBuffer& display)
		:
		fDisplay(display),
		fBitmap(NULL),
		fScale(1)
	{
		if (display.Mapped()) {
			fWidth = display.Width();
			fHeight = display.Height();
		} else {
			if (screen.GetBitmap(&fBitmap, false) != B_OK || fBitmap == NULL
				|| fBitmap->ColorSpace() != B_RGB32) {
				fWidth = fHeight = 0;
				return;
			}
			fWidth = fBitmap->Bounds().IntegerWidth() + 1;
			fHeight = fBitmap->Bounds().IntegerHeight() + 1;
		}
		fScale = fWidth / (screen.Frame().Width() + 1);
	}

	~Sample()
	{
		delete fBitmap;
	}

	// Through tinted glass, the two flat fields stay distinct and the
	// boundary changes gradually over several device pixels.
	bool Glass() const
	{
		int32 x = int32(roundf(288 * fScale));
		int32 y = int32(roundf(224 * fScale));
		if (x < 64 || x + 64 >= fWidth || y >= fHeight)
			return false;
		uint32 left = _Pixel(x - 64, y);
		uint32 right = _Pixel(x + 64, y);
		uint32 middle = _Pixel(x, y);
		printf("Glass samples %06x %06x %06x\n", unsigned(left), unsigned(middle),
			unsigned(right));
		return (left >> 16) > (middle >> 16) + 12 && (middle >> 16) > (right >> 16) + 12
			&& (right & 255) > (middle & 255) + 12 && (middle & 255) > (left & 255) + 12;
	}

	bool Pattern(bool overview, bool filtered = false) const
	{
		int32 red = 0, blue = 0, moved = 0;
		for (int32 y = 0; y < fHeight; y += 8) {
			for (int32 x = 0; x < fWidth; x += 8) {
				uint32 pixel = _Pixel(x, y);
				if (pixel == (filtered ? 0x721015u : 0xe31f2au))
					red++;
				else if (pixel == (filtered ? 0x151072u : 0x2a1fe3u))
					blue++;
				else
					continue;
				if (x < 79 * fScale || x >= 497 * fScale
					|| y < 111 * fScale || y >= 337 * fScale)
					moved++;
			}
		}
		printf("%s red %d, blue %d, outside original window %d\n",
			overview ? "Overview" : "Desktop", int(red), int(blue), int(moved));
		return red > 10 && blue > 10 && (overview ? moved > 10 : moved == 0);
	}

private:
	uint32 _Pixel(int32 x, int32 y) const
	{
		if (!fBitmap)
			return fDisplay.Pixel(x, y);
		const uint8* row = (const uint8*)fBitmap->Bits() + y * fBitmap->BytesPerRow();
		return ((const uint32*)row)[x] & 0xffffff;
	}

	DisplayBuffer& fDisplay;
	BBitmap* fBitmap;
	float fScale;
	int32 fWidth, fHeight;
};


int
main(int argc, char** argv)
{
	bool requireGPU = false, mapped = false;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--display"))
			mapped = true;
		else if (!strcmp(argv[i], "--require-gpu"))
			requireGPU = true;
		else {
			fprintf(stderr, "Usage: %s [--display] [--require-gpu]\n", argv[0]);
			return 2;
		}
	}
	BApplication app("application/x-vnd.airOS-compositor-effects-test");
	BScreen screen;
	DisplayBuffer display;
	uint32 original;
	CompositorEffectStats before, after;
	bool counters = read_effect_stats(before);
	if ((mapped && !display.Open()) || (requireGPU && !counters) || !get_effects(original)
		|| screen.Frame().Width() < 599 || screen.Frame().Height() < 399)
		return 77;

	BWindow* base = new BWindow(BRect(80, 112, 495, 335), "Pattern",
		B_TITLED_WINDOW, B_NOT_CLOSABLE);
	BView* a = new BView(BRect(0, 0, 207, 223), "left", 0, 0);
	BView* b = new BView(BRect(208, 0, 415, 223), "right", 0, 0);
	a->SetViewColor(227, 31, 42);
	b->SetViewColor(42, 31, 227);
	base->AddChild(a);
	base->AddChild(b);
	base->Show();
	snooze(600000);

	bool ok = Sample(screen, display).Pattern(false);
	if (ok && set_blur(true)) {
		BWindow* glass = new BWindow(BRect(156, 166, 419, 281), "Glass",
			B_TITLED_WINDOW, B_NOT_CLOSABLE | B_TRANSPARENT_WINDOW);
		BView* overlay = new BView(glass->Bounds(), "tint", 0, 0);
		overlay->SetViewColor(46, 104, 73, 128);
		glass->AddChild(overlay);
		glass->Show();
		snooze(800000);
		ok &= Sample(screen, display).Glass();
		if (glass->Lock())
			glass->Quit();
	} else
		ok = false;
	if (!set_blur((original & kBlurTransparent) != 0)) {
		fprintf(stderr, "Failed to restore the transparent blur setting\n");
		ok = false;
	}
	snooze(600000);

	if (base->Lock()) {
		base->Activate();
		base->Unlock();
	}
	snooze(100000);
	window_effect gain;
	gain.frame.Set(0, 0, 415, 223);
	gain.color = window_color_matrix::Gain(0.5f);
	ok &= set_window_effects(base, &gain, 1) == B_OK;
	snooze(300000);
	ok &= Sample(screen, display).Pattern(false, true);
	ok &= key(B_F9_KEY, B_CONTROL_KEY | B_SHIFT_KEY);
	snooze(900000);
	ok &= Sample(screen, display).Pattern(true, true);
	// The window's buffer revision stays the same. Its preview still
	// needs to update when only the presentation changes.
	ok &= set_window_effects(base, NULL, 0) == B_OK;
	snooze(300000);
	ok &= Sample(screen, display).Pattern(true);
	ok &= key(0x01, 0);
	snooze(800000);
	ok &= Sample(screen, display).Pattern(false);
	if (base->Lock())
		base->Quit();
	if (counters && read_effect_stats(after)) {
		uint64 blur = after.blur.gpu - before.blur.gpu;
		uint64 overview = after.overview.gpu - before.overview.gpu;
		uint64 color = after.color.gpu - before.color.gpu;
		printf("GPU frames blur %" B_PRIu64 ", Overview %" B_PRIu64 ", color %" B_PRIu64
			"\n", blur, overview, color);
		if (requireGPU)
			ok &= blur > 0 && overview > 0 && color > 0;
	} else if (requireGPU)
		ok = false;
	if (mapped)
		ok &= display.Unchanged();
	printf("%s transparent blur, color, team Overview and return\n", ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}
