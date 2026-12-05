/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */

#include "TouchPrintPanel.h"

#include <Button.h>
#include <Control.h>
#include <GridView.h>
#include <LayoutBuilder.h>
#include <MenuBar.h>
#include <MenuField.h>
#include <MobileKit.h>


bool
PrepareTouchPrintPanel(BWindow* window)
{
	if (!BMessenger("application/x-vnd.airOS-MobileShell").IsValid())
		return false;

	bool prepared = false;
	BMobileKit::PrepareWindow(window, [&](bool mobile) {
		prepared = mobile;
		if (mobile) {
			window->SetFlags(window->Flags() & ~B_AUTO_UPDATE_SIZE_LIMITS);
			window->SetSizeLimits(0, B_SIZE_UNLIMITED, 0, B_SIZE_UNLIMITED);
		}
	}, true);
	return prepared;
}


TouchPrintPanel::TouchPrintPanel(const char* title, BButton* cancel, BButton* ok)
	:
	BGroupView("print panel", B_VERTICAL, 0),
	fSettings(new BGroupView("settings", B_VERTICAL, B_USE_DEFAULT_SPACING))
{
	float inset = be_plain_font->Size();
	fSettings->GroupLayout()->SetInsets(inset, inset, inset, inset);
	fSettings->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
	ok->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, BMobileKit::TargetSize()));
	cancel->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, BMobileKit::TargetSize()));
	BMobileKit::MetalBar* bar = new BMobileKit::MetalBar("title bar");
	BLayoutBuilder::Group<>(bar).Add(new BMobileKit::TitleView("title", title));
	BLayoutBuilder::Group<>(this)
		.Add(bar)
		.Add(new BMobileKit::ScrollView("print settings", fSettings), 1)
		.AddGroup(B_HORIZONTAL)
			.SetInsets(inset, inset / 2, inset, inset / 2)
			.Add(cancel, 1)
			.Add(ok, 1)
		.End();
}


void
TouchPrintPanel::AddSetting(BView* view)
{
	BGroupLayout* layout = fSettings->GroupLayout();
	layout->AddView(layout->CountItems() - 1, view, 0);
}


static void
size_touch_controls(BView* view)
{
	float height = BMobileKit::TargetSize();
	BMenuField* field = dynamic_cast<BMenuField*>(view);
	if (field != NULL) {
		BMenuBar* bar = field->MenuBar();
		bar->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, height));
		bar->SetExplicitAlignment(BAlignment(B_ALIGN_USE_FULL_WIDTH,
			B_ALIGN_USE_FULL_HEIGHT));
		bar->SetExplicitMinSize(BSize(B_SIZE_UNSET, height - 4));
		BFont font;
		field->Menu()->GetFont(&font);
		font.SetSize(std::max(font.Size(), floorf(height * 0.5f)));
		field->Menu()->SetFont(&font, B_FONT_SIZE);
	}
	if (dynamic_cast<BControl*>(view) != NULL || field != NULL) {
		BSize min = view->MinSize(), max = view->MaxSize();
		view->SetExplicitMinSize(BSize(min.width, std::max(height, min.height)));
		if (max.height < height)
			view->SetExplicitMaxSize(BSize(max.width, height));
		return;
	}
	if (BGridView* grid = dynamic_cast<BGridView*>(view)) {
		BGridLayout* layout = grid->GridLayout();
		for (int32 row = 0; row < layout->CountRows(); row++)
			layout->SetMinRowHeight(row, BMobileKit::TargetSize());
	}
	for (BView* child = view->ChildAt(0); child != NULL; child = child->NextSibling())
		size_touch_controls(child);
}


void
TouchPrintPanel::AllAttached()
{
	BGroupView::AllAttached();
	size_touch_controls(this);
}
