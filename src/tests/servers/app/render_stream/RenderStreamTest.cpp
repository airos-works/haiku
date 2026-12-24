/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Two things about what the app_server puts on the screen:

	- Children that overlap, move, resize, scroll, hide and show leave the same
	  picture as painting the views from the bottom up does. This is checked
	  against a model, by itself.
	- A fixed (pseudo random) stream of drawing commands of all kinds gives the
	  same pixels as with another app_server: "RenderStreamTest -o file" writes
	  checksums, "RenderStreamTest -c file" compares with them. With -d the
	  pictures are written next to the program, too.
	- What each command draws is on the screen right after it, not only when
	  something else is drawn there: with -e. This reads the screen, but at
	  another scale than 100 % BScreen::ReadBitmap() returns the drawing buffer
	  instead: there it only finds something with compositing.

	The checksums depend on the order in which the scales are used after the
	app_server was started. Use the same order for both runs.

	Needs a running app_server and a screen of at least 800x600, not much more.
	Every wait has a deadline.
*/


#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include <AffineTransform.h>
#include <Application.h>
#include <Bitmap.h>
#include <Font.h>
#include <GradientConic.h>
#include <GradientLinear.h>
#include <GradientRadial.h>
#include <Picture.h>
#include <Region.h>
#include <Screen.h>
#include <Shape.h>
#include <View.h>
#include <Window.h>
#include <WindowScreen.h>


static const int32 kWidth = 640;
static const int32 kHeight = 480;

enum {
	PING = 'ping',
	PONG = 'pong'
};

static int sFailures = 0;
static uint32 sSeed = 1;


static uint32
random_value()
{
	// always the same, whatever the libroot
	sSeed = sSeed * 1103515245 + 12345;
	return (sSeed >> 8) & 0xffffff;
}


static int32
random_value(int32 from, int32 to)
{
	return from + (int32)(random_value() % (uint32)(to - from + 1));
}


static rgb_color
random_color(bool alpha = false)
{
	rgb_color color;
	color.red = random_value(0, 255);
	color.green = random_value(0, 255);
	color.blue = random_value(0, 255);
	color.alpha = alpha ? random_value(0, 255) : 255;
	return color;
}


static uint32
checksum(const BBitmap* bitmap)
{
	// FNV-1a over the colors
	uint32 hash = 2166136261u;
	const int32 width = bitmap->Bounds().IntegerWidth() + 1;
	const int32 height = bitmap->Bounds().IntegerHeight() + 1;
	for (int32 y = 0; y < height; y++) {
		const uint32* row = (const uint32*)((const uint8*)bitmap->Bits()
			+ y * bitmap->BytesPerRow());
		for (int32 x = 0; x < width; x++)
			hash = (hash ^ (row[x] & 0xffffff)) * 16777619u;
	}
	return hash;
}


static BBitmap*
read_screen(BWindow* window)
{
	BRect frame = window->Bounds();
	window->ConvertToScreen(&frame);
	BBitmap* bitmap = NULL;
	if (BScreen(window).GetBitmap(&bitmap, false, &frame) != B_OK)
		return NULL;
	return bitmap;
}


class TestWindow : public BWindow {
public:
	TestWindow(const char* name)
		:
		BWindow(BRect(20, 20, 20 + kWidth - 1, 20 + kHeight - 1), name,
			B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
			B_AVOID_FOCUS)
	{
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == PING)
			message->SendReply(PONG);
		else
			BWindow::MessageReceived(message);
	}
};


/*!	Everything the window has to redraw is redrawn, and on its way to the
	screen. The window is locked, and unlocked while its thread redraws.
*/
static void
settle(BWindow* window)
{
	for (int32 i = 0; i < 2; i++) {
		// the app_server asks for the update before it answers this
		window->Sync();
		window->Unlock();
		BMessage reply;
		BMessage ping(PING);
		if (BMessenger(window).SendMessage(&ping, &reply, 5000000, 5000000)
				!= B_OK || reply.what != PONG) {
			printf("FAIL: the window does not answer\n");
			sFailures++;
		}
		window->Lock();
	}
	window->Sync();
}


// #pragma mark - clipping


class ColorView : public BView {
public:
	ColorView(BRect frame, uint32 resizingMode)
		:
		BView(frame, "color", resizingMode, B_WILL_DRAW)
	{
		SetViewColor(random_color());
	}

	virtual void Draw(BRect updateRect)
	{
		// what the view color did not do already
		SetHighColor(ViewColor());
		FillRect(updateRect);
	}
};


static void
paint_model(BView* view, BRect clip, BPoint origin, BBitmap* model)
{
	if (view->IsHidden(view))
		return;

	BRect frame = view->Frame();
	frame.OffsetBy(origin);
	clip = clip & frame;
	if (!clip.IsValid())
		return;

	const rgb_color color = view->ViewColor();
	const uint32 value = (color.red << 16) | (color.green << 8) | color.blue;
	for (int32 y = (int32)clip.top; y <= (int32)clip.bottom; y++) {
		uint32* row = (uint32*)((uint8*)model->Bits()
			+ y * model->BytesPerRow());
		for (int32 x = (int32)clip.left; x <= (int32)clip.right; x++)
			row[x] = value;
	}

	origin = frame.LeftTop() - view->Bounds().LeftTop();
	for (int32 i = 0; i < view->CountChildren(); i++)
		paint_model(view->ChildAt(i), clip, origin, model);
}


static bool
compare_with_model(BWindow* window, BView* root, const char* what, int32 step,
	int32 tries = 5)
{
	BBitmap model(BRect(0, 0, kWidth - 1, kHeight - 1), B_RGB32);
	paint_model(root, model.Bounds(), B_ORIGIN, &model);

	BBitmap* screen = read_screen(window);
	if (screen == NULL) {
		printf("FAIL: cannot read the screen\n");
		sFailures++;
		return false;
	}

	int32 wrong = 0;
	BRect where;
	for (int32 y = 0; y < kHeight; y++) {
		const uint32* a = (const uint32*)((const uint8*)model.Bits()
			+ y * model.BytesPerRow());
		const uint32* b = (const uint32*)((const uint8*)screen->Bits()
			+ y * screen->BytesPerRow());
		for (int32 x = 0; x < kWidth; x++) {
			if (((a[x] ^ b[x]) & 0xffffff) != 0) {
				BRect pixel(x, y, x, y);
				where = wrong++ == 0 ? pixel : where | pixel;
			}
		}
	}
	delete screen;

	if (wrong > 0 && tries > 0) {
		// an update may still be on its way, a wrong picture stays wrong
		snooze(50000);
		settle(window);
		return compare_with_model(window, root, what, step, tries - 1);
	}

	if (wrong > 0) {
		printf("FAIL: step %d (%s): %d wrong pixels in %g,%g-%g,%g\n",
			(int)step, what, (int)wrong, where.left, where.top, where.right,
			where.bottom);
		sFailures++;
	}
	return wrong == 0;
}


static BRect
random_frame(BView* parent)
{
	const BRect bounds = parent->Bounds();
	BRect frame;
	frame.left = random_value((int32)bounds.left - 20, (int32)bounds.right);
	frame.top = random_value((int32)bounds.top - 20, (int32)bounds.bottom);
	frame.right = frame.left + random_value(1, 160);
	frame.bottom = frame.top + random_value(1, 120);
	return frame;
}


static BView*
add_random_view(std::vector<BView*>& views)
{
	static const uint32 kModes[] = { B_FOLLOW_NONE, B_FOLLOW_ALL,
		B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM, B_FOLLOW_LEFT_RIGHT };
	BView* parent = views[random_value(0, min_c((int32)views.size() - 1, 12))];
	BView* view = new ColorView(random_frame(parent),
		kModes[random_value(0, 3)]);
	parent->AddChild(view);
	views.push_back(view);
	return view;
}


//!	Whether another view that isn't one of its children is above this one.
static bool
is_covered(BView* view)
{
	BRect frame = view->Bounds();
	for (; view->Parent() != NULL; view = view->Parent()) {
		frame = view->ConvertToParent(frame);
		for (BView* above = view->NextSibling(); above != NULL;
				above = above->NextSibling()) {
			if (!above->IsHidden(above) && above->Frame().Intersects(frame))
				return true;
		}
	}
	return false;
}


static void
test_clipping(int32 steps)
{
	BWindow* window = new TestWindow("clipping");
	BView* root = new ColorView(window->Bounds(), B_FOLLOW_ALL);
	window->AddChild(root);
	std::vector<BView*> views;
	views.push_back(root);
	for (int32 i = 0; i < 40; i++)
		add_random_view(views);
	window->Show();

	window->Lock();
	settle(window);
	int32 good = compare_with_model(window, root, "start", 0) ? 1 : 0;
	int32 bad = 1 - good;

	for (int32 step = 1; step <= steps && bad < 5; step++) {
		const char* what = "";
		// several changes at once, as in a layout pass
		const int32 changes = random_value(1, 8);
		for (int32 i = 0; i < changes; i++) {
			BView* view = views[random_value(1, views.size() - 1)];
			switch (random_value(0, 8)) {
				case 0:
				case 1:
					what = "move";
					view->MoveTo(random_frame(view->Parent()).LeftTop());
					break;
				case 2:
				case 3:
					what = "resize";
					view->ResizeTo(random_value(1, 200), random_value(1, 160));
					break;
				case 4:
					// scrolling copies what lies on top along
					if (is_covered(view))
						break;
					what = "scroll";
					view->ScrollBy(random_value(-15, 15),
						random_value(-15, 15));
					break;
				case 5:
					what = "hide or show";
					if (view->IsHidden(view))
						view->Show();
					else
						view->Hide();
					break;
				case 6:
				{
					// With its children it is on top of the others then. (The
					// app_server is not told of the view to add it before.)
					what = "remove and add";
					BView* parent = view->Parent();
					view->RemoveSelf();
					parent->AddChild(view);
					break;
				}
				case 7:
					what = "add";
					if (views.size() < 80)
						add_random_view(views);
					break;
				case 8:
					// another border, and all views follow the window
					what = "window look and size";
					window->SetLook(window->Look() == B_NO_BORDER_WINDOW_LOOK
						? B_TITLED_WINDOW_LOOK : B_NO_BORDER_WINDOW_LOOK);
					window->ResizeBy(random_value(-60, 60),
						random_value(-60, 60));
					if (random_value(0, 1) != 0)
						window->Sync();
					window->ResizeTo(kWidth - 1, kHeight - 1);
					break;
			}
			if (random_value(0, 3) == 0)
				window->Sync();
		}
		settle(window);
		if (compare_with_model(window, root, what, step))
			good++;
		else
			bad++;
	}

	printf("%s: clipping of overlapping children, %d of %d pictures right\n",
		bad == 0 ? "ok  " : "FAIL", (int)good, (int)(good + bad));
	window->Quit();
}


/*!	Every child of a view resized once, what a layout pass does. */
static void
measure_layout()
{
	for (int32 count = 30; count <= 480; count *= 2) {
		BWindow* window = new TestWindow("layout");
		BView* root = new ColorView(window->Bounds(), B_FOLLOW_ALL);
		window->AddChild(root);
		std::vector<BView*> views;
		for (int32 i = 0; i < count; i++) {
			BRect frame((i % 3) * 210, i / 3 * 3, (i % 3) * 210 + 180,
				i / 3 * 3 + 1);
			views.push_back(new ColorView(frame, B_FOLLOW_NONE));
			root->AddChild(views[i]);
		}
		window->Show();
		window->Lock();
		settle(window);

		const int32 kPasses = 10;
		bigtime_t time = system_time();
		for (int32 pass = 0; pass < kPasses; pass++) {
			for (int32 i = 0; i < count; i++)
				views[i]->ResizeBy(pass % 2 != 0 ? -1 : 1, 0);
			window->Sync();
		}
		time = system_time() - time;
		printf("      %3d children resized in %.2f ms\n", (int)count,
			time / 1000.0 / kPasses);
		settle(window);
		compare_with_model(window, root, "layout", count);
		window->Quit();
	}
}


// #pragma mark - layers


static uint32
pixel_at(BWindow* window, int32 x, int32 y)
{
	window->Sync();
	BBitmap* bitmap = read_screen(window);
	if (bitmap == NULL)
		return 0;
	const uint32 value = ((uint32*)((uint8*)bitmap->Bits()
		+ y * bitmap->BytesPerRow()))[x] & 0xffffff;
	delete bitmap;
	return value;
}


/*!	After a layer the view draws in the mode it had, or was given since. The
	color has an alpha of 0, which shows in B_OP_ALPHA only.
*/
static void
test_layer_modes()
{
	BWindow* window = new TestWindow("layer");
	BView* view = new BView(window->Bounds(), "layer", B_FOLLOW_ALL,
		B_WILL_DRAW);
	window->AddChild(view);
	window->Show();
	window->Lock();
	settle(window);

	static const char* const kCases[] = { "transparent layer", "opaque layer",
		"layer within a transparent layer", "layer within an opaque layer",
		"mode set in the layer", "mode set in the inner layer" };
	int32 good = 0;
	for (int32 i = 0; i < 6; i++) {
		view->SetDrawingMode(i >= 4 ? B_OP_ALPHA : B_OP_COPY);
		view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
		view->SetDrawingMode(B_OP_COPY);
		view->SetHighColor(0, 0, 255);
		view->FillRect(BRect(0, 0, 99, 99));
		if (i >= 4)
			view->SetDrawingMode(B_OP_ALPHA);

		view->BeginLayer(i == 1 || i == 3 ? 255 : 128);
		view->FillRect(BRect(0, 0, 20, 20));
		if (i == 2 || i == 3 || i == 5) {
			view->BeginLayer(100);
			view->FillRect(BRect(0, 0, 10, 10));
			if (i == 5)
				view->SetDrawingMode(B_OP_COPY);
			view->EndLayer();
		} else if (i == 4)
			view->SetDrawingMode(B_OP_COPY);
		view->EndLayer();

		view->SetHighColor(0, 255, 0, 0);
		view->FillRect(BRect(50, 50, 99, 99));
		const drawing_mode mode = view->DrawingMode();
		const uint32 color = pixel_at(window, 70, 70);
		if (color == 0x00ff00 && mode == B_OP_COPY)
			good++;
		else {
			printf("FAIL: %s: %06x drawn in mode %d after it\n", kCases[i],
				(unsigned)color, (int)mode);
			sFailures++;
		}
	}
	printf("%s: drawing mode after layers, %d of 6 right\n",
		good == 6 ? "ok  " : "FAIL", (int)good);
	window->Quit();
}


// #pragma mark - text


/*!	All of a string gets to the screen: outlines (false bold), and lines
	below or through the text, reach out of its glyphs. The screen is read
	before and after all of it was copied, which another view on top does.
*/
static void
test_text_bounds()
{
	BWindow* window = new TestWindow("text");
	BView* view = new BView(window->Bounds(), "text", B_FOLLOW_ALL,
		B_WILL_DRAW);
	window->AddChild(view);
	BView* toucher = new BView(window->Bounds(), "toucher", B_FOLLOW_ALL,
		B_WILL_DRAW | B_TRANSPARENT_BACKGROUND);
	toucher->SetViewColor(B_TRANSPARENT_COLOR);
	window->AddChild(toucher);
	window->Show();
	window->Lock();
	settle(window);

	static const char* const kStrings[] = { "e", ".", "_", "WAVE" };
	int32 good = 0;
	int32 count = 0;
	for (int32 i = 0; i < 48; i++) {
		BFont font(be_plain_font);
		font.SetSize(i < 24 ? 12 : 40);
		if (i % 3 == 0)
			font.SetFalseBoldWidth(i < 24 ? 1 : 3);
		else
			font.SetFace(i % 3 == 1 ? B_UNDERSCORE_FACE : B_STRIKEOUT_FACE);
		if (i / 12 % 2 != 0)
			font.SetRotation(48);
		view->SetFont(&font);
		view->FillRect(view->Bounds(), B_SOLID_LOW);
		window->Sync();

		view->DrawString(kStrings[i / 3 % 4], BPoint(200, 200));
		view->Sync();
		BBitmap* before = read_screen(window);
		toucher->InvertRect(toucher->Bounds());
		toucher->InvertRect(toucher->Bounds());
		toucher->Sync();
		BBitmap* after = read_screen(window);
		count++;
		if (before != NULL && after != NULL
			&& checksum(before) == checksum(after)) {
			good++;
		} else {
			printf("FAIL: \"%s\" size %g, false bold %g, face %#x, rotation %g"
				" is not all on the screen\n", kStrings[i / 3 % 4], font.Size(),
				font.FalseBoldWidth(), font.Face(), font.Rotation());
			sFailures++;
		}
		delete before;
		delete after;
	}
	printf("%s: all of a string gets to the screen, %d of %d right\n",
		good == count ? "ok  " : "FAIL", (int)good, (int)count);
	window->Quit();
}


// #pragma mark - drawing commands


class StreamView : public BView {
public:
	StreamView(BRect frame)
		:
		BView(frame, "stream", B_FOLLOW_ALL, B_WILL_DRAW),
		fPattern(B_SOLID_HIGH),
		fCheckEach(false),
		fToucher(NULL),
		fCommand(-1),
		fCommands(0),
		fUpdating(false),
		fDrawn(false)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	virtual void Draw(BRect updateRect)
	{
		if (fCommands == 0)
			return;
		fUpdating = true;
		DrawCommands(fCommands);
		fUpdating = false;
		fCommands = 0;
		fDrawn = true;
	}

	void DrawCommands(int32 count);
	void DrawInUpdate(int32 count, int32 group)
	{
		BRegion clipping;
		GetClippingRegion(&clipping);
		if (clipping.CountRects() == 0) {
			// nothing can be updated
			DrawCommands(count);
			return;
		}

		fCommands = count;
		fDrawn = false;
		Invalidate();
		for (int32 i = 0; i < 100 && !fDrawn; i++) {
			settle(Window());
			if (!fDrawn)
				snooze(20000);
		}
		if (!fDrawn) {
			printf("FAIL: no update in group %d\n", (int)group);
			sFailures++;
		}
	}

	/*!	Draws all of the view without changing it: afterwards all that was
		drawn before is on the screen, also what lies outside of the area the
		app_server thought it had drawn into. What limits and moves the
		drawing is reset (PushState() would add to it, not replace it).
	*/
	void Touch()
	{
		const drawing_mode mode = DrawingMode();
		SetTransform(BAffineTransform());
		SetOrigin(B_ORIGIN);
		SetScale(1);
		ConstrainClippingRegion(NULL);
		SetDrawingMode(B_OP_INVERT);
		FillRect(Bounds());
		FillRect(Bounds());
		SetDrawingMode(mode);
		Sync();
	}

	void MakeBitmaps();
	void CheckEach();

private:
	void _CheckScreen();
	BPoint _Point()
	{
		return BPoint(random_value(-20, kWidth + 20) + random_value(0, 3) / 4.0,
			random_value(-20, kHeight + 20) + random_value(0, 3) / 4.0);
	}

	BRect _Rect(int32 maxSize = 150)
	{
		BPoint point = _Point();
		return BRect(point.x, point.y, point.x + random_value(0, maxSize),
			point.y + random_value(0, maxSize));
	}

	void _Command(bool nested = false);
	void _State();

	std::vector<BBitmap*> fBitmaps;
	pattern	fPattern;
	bool	fCheckEach;
	BView*	fToucher;
	int32	fCommand;
	int32	fCommands;
	bool	fUpdating;
	bool	fDrawn;
};


void
StreamView::MakeBitmaps()
{
	static const color_space kSpaces[] = { B_RGBA32, B_RGBA32, B_RGBA32,
		B_RGB32, B_RGB24, B_RGB16, B_RGB15, B_CMAP8, B_GRAY8, B_GRAY1,
		B_RGBA15 };
	for (size_t i = 0; i < B_COUNT_OF(kSpaces); i++) {
		const int32 width = i == 1 ? 32 : random_value(5, 170);
		const int32 height = i == 1 ? 32 : random_value(5, 130);
		BBitmap* bitmap = new BBitmap(BRect(0, 0, width - 1, height - 1), 0,
			kSpaces[i]);
		uint8* bits = (uint8*)bitmap->Bits();
		for (int32 y = 0; y < height; y++) {
			uint8* row = bits + y * bitmap->BytesPerRow();
			for (int32 x = 0; x < bitmap->BytesPerRow(); x++) {
				if (i == 0 || i >= 5)
					row[x] = random_value();
				else if (x % 4 == 3) {
					// the alpha of a shape with a soft edge
					int32 distance = (int32)hypotf(x / 4 - width / 2,
						y - height / 2) * 512 / width;
					row[x] = distance < 200 ? 255
						: distance > 255 ? 0 : (255 - distance) * 4;
				} else
					row[x] = (x + y * 3) * (x % 4 + 1);
			}
		}
		fBitmaps.push_back(bitmap);
	}
}


void
StreamView::_State()
{
	switch (random_value(0, 13)) {
		case 0:
			SetHighColor(random_color(random_value(0, 1) != 0));
			break;
		case 1:
			SetLowColor(random_color());
			break;
		case 2:
			SetPenSize(random_value(0, 4) == 0 ? random_value(1, 12) : 1);
			break;
		case 3:
		{
			static const pattern kStripes = { { 0xcc, 0x66, 0x33, 0x99, 0xcc,
				0x66, 0x33, 0x99 } };
			fPattern = random_value(0, 4) == 0 ? kStripes
				: random_value(0, 6) == 0 ? B_SOLID_LOW : B_SOLID_HIGH;
			break;
		}
		case 4:
		case 5:
			SetDrawingMode((drawing_mode)random_value(B_OP_COPY, B_OP_ALPHA));
			break;
		case 6:
			SetDrawingMode(B_OP_ALPHA);
			SetBlendingMode(random_value(0, 1) != 0 ? B_PIXEL_ALPHA
				: B_CONSTANT_ALPHA, random_value(0, 3) != 0 ? B_ALPHA_OVERLAY
				: B_ALPHA_COMPOSITE);
			break;
		case 7:
		{
			BFont font(random_value(0, 3) == 0 ? be_fixed_font
				: random_value(0, 1) != 0 ? be_bold_font : be_plain_font);
			font.SetSize(random_value(7, 28)
				+ (random_value(0, 3) == 0 ? 0.5 : 0));
			if (random_value(0, 7) == 0)
				font.SetRotation(random_value(0, 359));
			if (random_value(0, 9) == 0)
				font.SetShear(random_value(60, 120));
			if (random_value(0, 9) == 0)
				font.SetFlags(B_DISABLE_ANTIALIASING);
			if (random_value(0, 9) == 0)
				font.SetSpacing(B_STRING_SPACING);
			if (random_value(0, 12) == 0)
				font.SetFalseBoldWidth(1);
			SetFont(&font);
			break;
		}
		case 8:
		{
			if (random_value(0, 1) != 0) {
				ConstrainClippingRegion(NULL);
				break;
			}
			BRegion region;
			const int32 count = random_value(1, 12);
			for (int32 i = 0; i < count; i++)
				region.Include(_Rect(300));
			ConstrainClippingRegion(&region);
			break;
		}
		case 9:
			if (random_value(0, 2) == 0) {
				BAffineTransform transform;
				transform.RotateBy(BPoint(kWidth / 2, kHeight / 2),
					random_value(-30, 30) * M_PI / 180);
				transform.ScaleBy(random_value(5, 15) / 10.0);
				SetTransform(transform);
			} else
				SetTransform(BAffineTransform());
			break;
		case 10:
			SetOrigin(random_value(0, 2) == 0 ? BPoint(random_value(-30, 30),
				random_value(-30, 30)) : B_ORIGIN);
			break;
		case 11:
			SetLineMode((cap_mode)random_value(B_ROUND_CAP, B_SQUARE_CAP),
				(join_mode)random_value(B_ROUND_JOIN, B_SQUARE_JOIN));
			break;
		case 12:
			SetScale(random_value(0, 3) == 0 ? random_value(5, 20) / 10.0 : 1);
			break;
		case 13:
			SetFlags(Flags() ^ B_SUBPIXEL_PRECISE);
			break;
	}
}


void
StreamView::_Command(bool nested)
{
	static const char* const kStrings[] = { "Lorem ipsum dolor sit amet",
		"WAVE Tolstoy fi", "e", "\xc3\x84rger \xe2\x82\xac 12.50",
		"the quick brown fox jumps over the lazy dog 0123456789" };

	const pattern p = fPattern;
	const int32 command = random_value(0, 25);
	if (!nested)
		fCommand = command;
	else if (fCheckEach)
		printf("nested command %d\n", (int)command);
	switch (command) {
		case 0:
			FillRect(_Rect(), p);
			break;
		case 1:
			StrokeRect(_Rect(), p);
			break;
		case 2:
		case 3:
			StrokeLine(_Point(), _Point(), p);
			break;
		case 4:
			FillEllipse(_Rect(), p);
			break;
		case 5:
			StrokeEllipse(_Rect(), p);
			break;
		case 6:
			FillRoundRect(_Rect(), random_value(1, 20), random_value(1, 20), p);
			break;
		case 7:
			StrokeRoundRect(_Rect(), random_value(1, 20), random_value(1, 20),
				p);
			break;
		case 8:
			FillArc(_Rect(), random_value(0, 360), random_value(0, 360), p);
			break;
		case 9:
			StrokeTriangle(_Point(), _Point(), _Point(), p);
			break;
		case 10:
		{
			BPoint points[7];
			for (int32 i = 0; i < 7; i++)
				points[i] = _Point();
			if (random_value(0, 1) != 0)
				FillPolygon(points, 7, p);
			else
				FillBezier(points, p);
			break;
		}
		case 11:
		{
			BShape shape;
			shape.MoveTo(BPoint(10, 10));
			shape.LineTo(_Point());
			BPoint curve[3] = { _Point(), _Point(), _Point() };
			shape.BezierTo(curve);
			shape.Close();
			MovePenTo(random_value(0, 100), random_value(0, 100));
			if (random_value(0, 1) != 0)
				FillShape(&shape, p);
			else
				StrokeShape(&shape, p);
			break;
		}
		case 12:
		{
			BRect rect = _Rect(200);
			BGradientLinear gradient(rect.LeftTop(), rect.RightBottom());
			gradient.AddColor(random_color(true), 0);
			gradient.AddColor(random_color(), 120);
			gradient.AddColor(random_color(true), 255);
			FillRect(rect, gradient);
			break;
		}
		case 13:
		{
			BRect rect = _Rect(200);
			BGradientRadial gradient(rect.left + 50, rect.top + 50, 80);
			gradient.AddColor(random_color(), 0);
			gradient.AddColor(random_color(true), 255);
			FillEllipse(rect, gradient);
			break;
		}
		case 14:
			InvertRect(_Rect());
			break;
		case 15:
			// What cannot be copied is updated some time later, and the
			// commands until then are clipped: wait for it where that is
			// possible.
			if (nested)
				break;
			SetTransform(BAffineTransform());
			SetOrigin(B_ORIGIN);
			SetScale(1);
			ConstrainClippingRegion(NULL);
			CopyBits(BRect(random_value(0, 200), random_value(0, 200),
					random_value(300, 600), random_value(300, 460)),
				BRect(random_value(0, 200), random_value(0, 200),
					random_value(300, 600), random_value(300, 460)));
			if (!fUpdating)
				settle(Window());
			break;
		case 16:
		{
			BRegion region;
			for (int32 i = 0; i < 6; i++)
				region.Include(_Rect(60));
			FillRegion(&region, p);
			break;
		}
		case 17:
			BeginLineArray(20);
			for (int32 i = 0; i < 20; i++)
				AddLine(_Point(), _Point(), random_color());
			EndLineArray();
			break;
		case 18:
		{
			// spaced out, and at positions of the glyphs' own
			const char* string = kStrings[random_value(0, 4)];
			escapement_delta delta = { (float)random_value(-1, 3),
				(float)random_value(0, 5) };
			if (random_value(0, 1) != 0) {
				DrawString(string, _Point(), &delta);
				break;
			}
			BPoint offsets[4] = { _Point(), _Point(), _Point(), _Point() };
			DrawString("abcd", offsets, 4);
			break;
		}
		case 19:
		case 20:
		case 21:
			DrawString(kStrings[random_value(0, 4)], _Point());
			break;
		case 22:
		case 23:
			DrawBitmapAsync(fBitmaps[random_value(0, fBitmaps.size() - 1)],
				_Point());
			break;
		case 24:
		{
			BBitmap* bitmap = fBitmaps[random_value(0, fBitmaps.size() - 1)];
			DrawBitmapAsync(bitmap, bitmap->Bounds(), _Rect(260),
				random_value(0, 1) != 0 ? B_FILTER_BITMAP_BILINEAR : 0);
			break;
		}
		case 25:
		{
			BBitmap* bitmap = fBitmaps[random_value(0, fBitmaps.size() - 1)];
			BRect source(random_value(0, 3), random_value(0, 3), 4, 4);
			source.right = random_value(4, bitmap->Bounds().IntegerWidth());
			source.bottom = random_value(4, bitmap->Bounds().IntegerHeight());
			if (random_value(0, 1) != 0) {
				DrawTiledBitmapAsync(bitmap, _Rect(260), _Point());
				break;
			}
			BRect destination(source);
			destination.OffsetTo(random_value(-10, kWidth),
				random_value(-10, kHeight));
			DrawBitmapAsync(bitmap, source, destination);
			break;
		}
	}
}


/*!	With -e the screen is read after each command, before and after all of it
	was copied, which another view on top does. It tells which command draws
	outside of the area the app_server thinks it does.
*/
void
StreamView::CheckEach()
{
	fCheckEach = true;
	fToucher = new BView(Window()->Bounds(), "toucher", B_FOLLOW_ALL,
		B_WILL_DRAW | B_TRANSPARENT_BACKGROUND);
	fToucher->SetViewColor(B_TRANSPARENT_COLOR);
	Window()->AddChild(fToucher);
}


void
StreamView::_CheckScreen()
{
	Sync();
	BBitmap* before = read_screen(Window());
	fToucher->InvertRect(fToucher->Bounds());
	fToucher->InvertRect(fToucher->Bounds());
	fToucher->Sync();
	BBitmap* after = read_screen(Window());
	int32 wrong = 0;
	BRect where;
	for (int32 y = 0; before != NULL && after != NULL && y < kHeight; y++) {
		const uint32* a = (const uint32*)((const uint8*)before->Bits()
			+ y * before->BytesPerRow());
		const uint32* b = (const uint32*)((const uint8*)after->Bits()
			+ y * after->BytesPerRow());
		for (int32 x = 0; x < kWidth; x++) {
			if (((a[x] ^ b[x]) & 0xffffff) != 0) {
				BRect pixel(x, y, x, y);
				where = wrong++ == 0 ? pixel : where | pixel;
			}
		}
	}
	if (wrong > 0) {
		BRegion clipping;
		GetClippingRegion(&clipping);
		BFont font;
		GetFont(&font);
		printf("command %d: %d pixels in %g,%g-%g,%g (mode %d, pen %g, "
			"cap %d, join %d, scale %g, origin %g,%g, transform %d, "
			"clipping %d, subpixel %d, font %g rotation %g shear %g bold %g)\n",
			(int)fCommand, (int)wrong, where.left, where.top, where.right,
			where.bottom, (int)DrawingMode(), PenSize(), (int)LineCapMode(),
			(int)LineJoinMode(), Scale(), Origin().x, Origin().y,
			!Transform().IsIdentity(), (int)clipping.CountRects(),
			(Flags() & B_SUBPIXEL_PRECISE) != 0, font.Size(), font.Rotation(),
			font.Shear(), font.FalseBoldWidth());
		sFailures++;
	}
	delete before;
	delete after;
}


void
StreamView::DrawCommands(int32 count)
{
	for (int32 i = 0; i < count; i++) {
		if (random_value(0, 2) == 0)
			_State();
		fCommand = -1;
			// (what is drawn in a pushed state or a layer)
		if (random_value(0, 40) == 0) {
			PushState();
			ClipToRect(_Rect(300));
			_Command(true);
			PopState();
		} else if (random_value(0, 60) == 0) {
			BeginLayer(random_value(50, 255));
			_Command(true);
			_Command(true);
			EndLayer();
		}
		if (fCheckEach && !fUpdating)
			_CheckScreen();
		_Command();
		if (fCheckEach && !fUpdating)
			_CheckScreen();
	}
}


static void
run_stream(int32 groups, bool dump, bool checkEach, std::vector<uint32>& sums)
{
	BWindow* window = new TestWindow("stream");
	StreamView* view = new StreamView(window->Bounds());
	view->MakeBitmaps();
	window->AddChild(view);
	window->Show();
	window->Lock();
	settle(window);

	// What is drawn before the window is on the screen is lost, and the view
	// has no background of its own.
	bool white = false;
	for (int32 i = 0; i < 50 && !white; i++) {
		view->SetHighColor(255, 255, 255);
		view->FillRect(view->Bounds());
		view->SetHighColor(0, 0, 0);
		settle(window);
		BBitmap* bitmap = read_screen(window);
		white = bitmap != NULL;
		for (size_t j = 0; white && j < bitmap->BitsLength() / 4; j++)
			white = (((uint32*)bitmap->Bits())[j] & 0xffffff) == 0xffffff;
		delete bitmap;
		if (!white)
			snooze(20000);
	}
	if (!white) {
		printf("FAIL: the window does not show what is drawn\n");
		sFailures++;
		groups = 0;
	}

	if (checkEach)
		view->CheckEach();

	int32 incomplete = 0;
	for (int32 group = 0; group < groups; group++) {
		if (group % 3 == 2)
			view->DrawInUpdate(25, group);
		else
			view->DrawCommands(25);
		view->Sync();
		BBitmap* first = read_screen(window);
		view->Touch();
		BBitmap* bitmap = read_screen(window);
		if (first == NULL || bitmap == NULL) {
			delete first;
			delete bitmap;
			break;
		}
		if (checksum(first) != checksum(bitmap))
			incomplete++;
		delete first;
		sums.push_back(checksum(bitmap));
		if (dump) {
			char name[64];
			snprintf(name, sizeof(name), "stream-%04d.bgra", (int)group);
			FILE* file = fopen(name, "wb");
			if (file != NULL) {
				fwrite(bitmap->Bits(), 1, bitmap->BitsLength(), file);
				fclose(file);
			}
		}
		delete bitmap;
	}
	if (incomplete > 0) {
		printf("note: %d pictures were not all on the screen at first\n",
			(int)incomplete);
	}
	window->Quit();
}


static int32
run_tests(void* data)
{
	char** args = (char**)data;
	const char* compare = NULL;
	const char* write = NULL;
	bool dump = false;
	bool layout = false;
	bool checkEach = false;
	int32 groups = 200;
	for (; *args != NULL; args++) {
		if (strcmp(*args, "-c") == 0 && args[1] != NULL)
			compare = *++args;
		else if (strcmp(*args, "-o") == 0 && args[1] != NULL)
			write = *++args;
		else if (strcmp(*args, "-n") == 0 && args[1] != NULL)
			groups = atoi(*++args);
		else if (strcmp(*args, "-d") == 0)
			dump = true;
		else if (strcmp(*args, "-e") == 0)
			checkEach = true;
		else if (strcmp(*args, "-l") == 0)
			layout = true;
	}

	if (layout)
		measure_layout();
	else {
		test_layer_modes();
		test_text_bounds();
		test_clipping(150);
	}

	if (compare != NULL || write != NULL || checkEach) {
		sSeed = 4711;
		std::vector<uint32> sums;
		run_stream(groups, dump, checkEach, sums);
		if ((int32)sums.size() != groups)
			sFailures++;

		FILE* file = compare == NULL && write == NULL ? NULL
			: fopen(write != NULL ? write : compare,
				write != NULL ? "w" : "r");
		if (compare == NULL && write == NULL) {
			printf("%s: what each command draws gets to the screen\n",
				sFailures == 0 ? "ok  " : "FAIL");
		} else if (file == NULL) {
			printf("FAIL: cannot open the file\n");
			sFailures++;
		} else if (write != NULL) {
			for (size_t i = 0; i < sums.size(); i++)
				fprintf(file, "%08x\n", (unsigned)sums[i]);
			printf("ok  : %d checksums written\n", (int)sums.size());
		} else {
			int32 different = 0;
			int32 first = -1;
			for (size_t i = 0; i < sums.size(); i++) {
				unsigned sum = 0;
				if (fscanf(file, "%x", &sum) != 1 || sum != sums[i]) {
					if (different++ == 0)
						first = i;
				}
			}
			printf("%s: %d of %d pictures of drawing commands differ",
				different == 0 ? "ok  " : "FAIL", (int)different,
				(int)sums.size());
			if (different > 0) {
				printf(", first: %d", (int)first);
				sFailures++;
			}
			printf("\n");
		}
		if (file != NULL)
			fclose(file);
	}

	be_app->PostMessage(B_QUIT_REQUESTED);
	return 0;
}


int
main(int argc, char** argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	disable_debugger(1);
	alarm(300);

	BApplication app("application/x-vnd.Haiku-RenderStreamTest");

	// out of the picture (the input_server may not be ready yet)
	BPoint where;
	uint32 buttons;
	for (int32 i = 0; i < 100; i++) {
		set_mouse_position(2, 2);
		snooze(20000);
		if (get_mouse(&where, &buttons) == B_OK && where == BPoint(2, 2))
			break;
	}

	thread_id thread = spawn_thread(run_tests, "tests", B_NORMAL_PRIORITY,
		argv + 1);
	resume_thread(thread);
	app.Run();

	printf("%s\n", sFailures == 0 ? "all tests passed" : "some tests failed");
	return sFailures == 0 ? 0 : 1;
}
