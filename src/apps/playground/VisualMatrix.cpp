/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */


#include "Playground.h"

#include <BitmapStream.h>
#include <TranslatorRoster.h>

#include <stdio.h>


namespace {


struct Profile {
	const char* name;
	int width;
	int height;
	int size;
	uint32 tint;
};


const Profile kProfiles[] = {
	{ "phone", 480, 854, 12, 0 },
	{ "phone-wide", 854, 480, 15, 0xff95521a },
	{ "tablet", 768, 1024, 15, 0xff514599 },
	{ "tablet-wide", 1024, 768, 12, 0 }
};


enum State { kRest, kPressed, kFocused, kSelected, kDisabled, kStates };
const char* const kNames[] = { "rest", "pressed", "focus", "selected", "disabled" };


struct Reference {
	const char* name;
	uint64 hash;
};


const Reference kReferences[] = {
#include "VisualReferences.h"
	{ NULL, 0 }
};


const Reference kScaledReferences[] = {
#include "VisualScaledReferences.h"
	{ NULL, 0 }
};


bool
Save(BBitmap& image, const char* directory, const char* name)
{
	BPath path(directory);
	BString file(name);
	file << ".png";
	if (path.Append(file.String()) != B_OK)
		return false;
	BFile output(path.Path(), B_CREATE_FILE | B_ERASE_FILE | B_WRITE_ONLY);
	if (output.InitCheck() != B_OK)
		return false;
	BBitmapStream stream(&image);
	status_t status = BTranslatorRoster::Default()->Translate(&stream, NULL, NULL,
		&output, B_PNG_FORMAT);
	BBitmap* detached;
	stream.DetachBitmap(&detached);
	return status == B_OK;
}


// Hash visible RGB channels only. Skip alpha and any row padding.
uint64
Fingerprint(BBitmap& image)
{
	uint64 hash = 14695981039346656037ULL;
	for (int32 y = 0; y <= image.Bounds().IntegerHeight(); y++) {
		const uint8* p = (const uint8*)image.Bits() + y * image.BytesPerRow();
		for (int32 x = 0; x <= image.Bounds().IntegerWidth(); x++, p += 4) {
			for (int i = 0; i < 3; i++)
				hash = (hash ^ p[i]) * 1099511628211ULL;
		}
	}
	return hash;
}


void
Paint(BView* canvas, BView* view, BRect frame, State state)
{
	view->MoveTo(frame.LeftTop());
	view->ResizeTo(frame.Width(), frame.Height());
	canvas->AddChild(view);
	// Choice labels inherit the window's system font on attachment. Use the
	// fixture's font even if the guest booted on a high-DPI screen.
	if (dynamic_cast<Detail::ChoiceList*>(view) != NULL)
		view->SetFont(be_plain_font);
	BControl* control = dynamic_cast<BControl*>(view);
	if (control != NULL) {
		control->SetEnabled(state != kDisabled);
		if (state == kFocused)
			control->MakeFocus(true);
		if (state == kPressed) {
			BPoint point(floorf(frame.Width() * 0.75f), floorf(frame.Height() * 0.5f));
			BMessage down(B_MOUSE_DOWN);
			down.SetPoint("be:view_where", point);
			BHandler* handler = control;
			BList* filters = control->FilterList();
			for (int32 j = 0; filters != NULL && j < filters->CountItems(); j++) {
				BMessageFilter* filter = (BMessageFilter*)filters->ItemAt(j);
				if (filter->FiltersAnyCommand())
					filter->Filter(&down, &handler);
			}
			control->MouseDown(point);
		}
	}
	view->Draw(view->Bounds());
	view->DrawAfterChildren(view->Bounds());
	view->Sync();
	canvas->RemoveChild(view);
	delete view;
}


// Use real controls attached to an off-screen window. No mouse cursor,
// clock, live system colors changing between frames, or animation ticks.
void
Scene(BView* canvas, State state)
{
	float gap = Metrics::Space(1.5f);
	float row = TargetSize();
	BRect bounds = canvas->Bounds();
	canvas->SetViewColor(CurrentSkin().pageBottom);
	canvas->SetHighColor(CurrentSkin().pageBottom);
	canvas->FillRect(bounds);
	int columns = bounds.Width() > 700 ? 3 : 2;
	float width = floorf((bounds.Width() - (columns + 1) * gap) / columns);
	int slot = 0;
	auto add = [&](BView* view) {
		float x = gap + slot % columns * (width + gap);
		float y = gap + slot / columns * (row + gap);
		Paint(canvas, view, BRect(x, y, x + width - 1, y + row - 1), state);
		slot++;
	};
	bool on = state == kSelected || state == kDisabled;
	MetalButton* photo = new MetalButton("photo", "Photos", NULL,
		B_ROUNDED_BUTTON, B_GLYPH_PICTURE);
	photo->SetProminent(on);
	photo->SetBadge("2", B_TONE_ERROR);
	add(photo);
	add(new MetalButton("input", "Input", NULL, B_PILL_BUTTON, B_GLYPH_KEYBOARD));
	SegmentedControl* segments = new SegmentedControl("sort", NULL);
	segments->AddSegment("Day");
	segments->AddSegment("Week");
	segments->SetValue(on ? 1 : 0);
	add(segments);
	Stepper* stepper = new Stepper("count", NULL, 0, 10, 5);
	stepper->SetAutoRepeat(false);
	add(stepper);
	add(new Switch("switch", NULL, on));
	Checkbox* check = new Checkbox("check", "Attachments", NULL);
	check->SetValue(on);
	add(check);
	Chip* chip = new Chip("chip", "Work", NULL, true);
	chip->SetValue(on);
	add(chip);
	RadioGroup* group = new RadioGroup("order", NULL);
	group->AddOption("Newest first");
	group->SetValue(on ? 0 : -1);
	add(group);
	add(new TouchSlider("level", NULL, 0, 100, on ? 80 : 40));
	RangeSlider* range = new RangeSlider("limits", NULL);
	range->SetRange(15, on ? 65 : 85);
	add(range);
	PageControl* pages = new PageControl("pages", NULL, 5);
	pages->SetValue(on ? 2 : 0);
	add(pages);
	TabBarView* tabs = new TabBarView("tabs", NULL);
	tabs->AddItem("Photos", B_GLYPH_PICTURE);
	tabs->AddItem("Input", B_GLYPH_KEYBOARD);
	tabs->SetValue(on ? 1 : 0);
	add(tabs);
	float y = gap + (slot / columns) * (row + gap);
	PickerView* picker = new PickerView("fruit", NULL);
	picker->AddComponent();
	for (const char* fruit : { "Apples", "Dates", "Figs", "Oranges", "Pears" })
		picker->AddRow(0, fruit);
	picker->SelectRow(0, on ? 1 : 2);
	float height = fminf(row * 3, bounds.bottom - y - gap);
	Paint(canvas, picker, BRect(gap, y, gap + width, y + height), state);
	BRect legend(gap * 2 + width, y, bounds.right - gap, y + height);
	float side = Metrics::GlyphSize();
	for (int i = 0; i < 4; i++) {
		float x = legend.left + (i + 0.5f) * legend.Width() / 4;
		DrawBadge(canvas, "2", BPoint(x, legend.top + gap * 2), (Tone)(i + 1));
	}
	Paint(canvas, new SkeletonView(2),
		BRect(legend.left, y + row, legend.right, y + height), kRest);
	y += height + gap;
	if (y + row + gap < bounds.bottom) {
		MetalSlider* level = new MetalSlider("volume", NULL);
		level->SetValue(on ? 700 : 250);
		Paint(canvas, level, BRect(gap, y, bounds.right - gap, y + row), state);
		y += row + gap;
	}
	for (int i = 1; i < B_GLYPH_COUNT; i++) {
		int count = (int)((bounds.Width() - gap) / (side + gap));
		float x = gap + ((i - 1) % count) * (side + gap);
		float top = y + (i - 1) / count * (side + gap);
		if (top + side > bounds.bottom - gap)
			break;
		DrawGlyph(canvas, (Glyph)i, BRect(x, top, x + side, top + side),
			CurrentSkin().controlText);
	}
	canvas->Sync();
}


} // namespace


// Dedicated command-line process only. Restore the font pointers before
// leaving, including on an allocation or translation error.
int
RunVisualMatrix(const char* directory)
{
	const BFont* plain = be_plain_font;
	const BFont* bold = be_bold_font;
	BFont body(plain), strong(bold);
	be_plain_font = &body;
	be_bold_font = &strong;
	const Reference* references = Detail::ScreenDensity<BScreen>(0) > 1
		? kScaledReferences : kReferences;
	int failures = 0;
	for (const Profile& profile : kProfiles) {
		body.SetSize(profile.size);
		strong.SetSize(profile.size);
		Detail::ThreadTint() = profile.tint;
		BRect bounds(0, 0, profile.width - 1, profile.height - 1);
		BBitmap image(bounds, B_BITMAP_ACCEPTS_VIEWS, B_RGB32);
		for (int dark = 0; dark <= 1; dark++) {
			Detail::ThreadSkin() = dark ? B_GRAPHITE_SKIN : B_ALUMINIUM_SKIN;
			for (int i = 0; i < kStates; i++) {
				BString name;
				name.SetToFormat("%s-%s-%s", profile.name, dark ? "dark" : "light", kNames[i]);
				if (image.InitCheck() != B_OK || !image.Lock()) {
					failures++;
					continue;
				}
				BView* canvas = new BView(bounds, "canvas", B_FOLLOW_NONE, B_WILL_DRAW);
				image.AddChild(canvas);
				Scene(canvas, (State)i);
				image.RemoveChild(canvas);
				delete canvas;
				image.Unlock();
				uint64 hash = Fingerprint(image);
				if (directory != NULL) {
					if (!Save(image, directory, name.String()))
						failures++;
					printf("\t{ \"%s\", 0x%016" B_PRIx64 "ULL },\n", name.String(), hash);
				} else {
					const Reference* ref = references;
					while (ref->name != NULL && name != ref->name)
						ref++;
					if (ref->name == NULL || ref->hash != hash) {
						fprintf(stderr, "Visual mismatch in %s (%016" B_PRIx64 ")\n",
							name.String(), hash);
						failures++;
					}
				}
			}
		}
	}
	be_plain_font = plain;
	be_bold_font = bold;
	return failures == 0 ? 0 : 1;
}
