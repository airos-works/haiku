/*
 * Copyright 2026, Ian Dumych, idumych@gmail.com.
 * SPDX-License-Identifier: MIT
 */


#include "CompositorSettingsView.h"

#include <Alert.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <LayoutBuilder.h>
#include <Locale.h>
#include <Window.h>
#include <StringView.h>

#include <AppServerLink.h>
#include <RosterPrivate.h>
#include <ServerProtocol.h>

#include "AppearanceWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "CompositorSettingsView"


static const int32 kMsgEffect = 'ceff';
static const int32 kMsgComposited = 'cmps';
static const int32 kMsgVulkan = 'cmpv';
static const int32 kMsgShadows = 'cmpw';
static const int32 kMsgRoundedCorners = 'cmpr';
static const int32 kMsgDragTransparency = 'cmpt';
static const int32 kMsgSwitcherPreviews = 'cmpl';

// What app_server uses until it is told otherwise
static const bool kDefaultComposited = false;
static const bool kDefaultShadows = true;
static const bool kDefaultRoundedCorners = true;
static const bool kDefaultDragTransparency = false;
static const bool kDefaultSwitcherPreviews = true;


CompositorSettingsView::CompositorSettingsView(const char* name)
	:
	BView(name, 0)
{
	fSavedComposited = _Get(AS_GET_COMPOSITED_DESKTOP, kDefaultComposited);
	fSavedShadows = _Get(AS_GET_COMPOSITED_SHADOWS, kDefaultShadows);
	fSavedVulkan = _Get(AS_GET_VULKAN_COMPOSITOR, false);
	fSavedRoundedCorners = _Get(AS_GET_COMPOSITED_ROUNDED_CORNERS,
		kDefaultRoundedCorners);
	fSavedDragTransparency = _Get(AS_GET_COMPOSITED_DRAG_TRANSPARENCY,
		kDefaultDragTransparency);
	fSavedSwitcherPreviews = _Get(AS_GET_SWITCHER_PREVIEWS,
		kDefaultSwitcherPreviews);

	fCompositedCheckBox = new BCheckBox("composited",
		B_TRANSLATE("Window compositing (requires restart)"),
		new BMessage(kMsgComposited));
	fVulkanCheckBox = new BCheckBox("vulkan",
		B_TRANSLATE("Use GPU acceleration (experimental, requires restart)"),
		new BMessage(kMsgVulkan));
	fShadowsCheckBox = new BCheckBox("shadows",
		B_TRANSLATE("Window shadows"), new BMessage(kMsgShadows));
	fRoundedCornersCheckBox = new BCheckBox("rounded corners",
		B_TRANSLATE("Rounded window corners"),
		new BMessage(kMsgRoundedCorners));
	fDragTransparencyCheckBox = new BCheckBox("drag transparency",
		B_TRANSLATE("Translucent windows while dragging"),
		new BMessage(kMsgDragTransparency));
	fSwitcherPreviewsCheckBox = new BCheckBox("switcher previews",
		B_TRANSLATE("Live previews in the application switcher"),
		new BMessage(kMsgSwitcherPreviews));

	fShadowsCheckBox->SetValue(fSavedShadows);
	fVulkanCheckBox->SetValue(fSavedVulkan);
	fRoundedCornersCheckBox->SetValue(fSavedRoundedCorners);
	fDragTransparencyCheckBox->SetValue(fSavedDragTransparency);
	fSwitcherPreviewsCheckBox->SetValue(fSavedSwitcherPreviews);
	{
		BPrivate::AppServerLink link;
		link.StartMessage(AS_GET_COMPOSITOR_EFFECTS);
		int32 status;
		fSavedEffects = kDefaultCompositorEffects;
		if (link.FlushWithReply(status) == B_OK && status == B_OK)
			link.Read<uint32>(&fSavedEffects);
	}
	auto option = [this](int index, uint32 mask, const char* label) {
		BCheckBox* box = new BCheckBox(label, new BMessage(kMsgEffect));
		box->SetValue((fSavedEffects & mask) != 0);
		fOptions[index] = {box, mask};
	};
	option(0, kShowDesktop, B_TRANSLATE("Show Desktop (Ctrl+F11)"));
	option(1, kSnapWindows, B_TRANSLATE("Snap to screen edges"));
	option(2, kAnimateWorkspaces, B_TRANSLATE("Slide workspaces"));
	option(3, kAnimateWindows, B_TRANSLATE("Animate minimize and restore"));
	option(4, kAnimateNewWindows, B_TRANSLATE("Animate opening, closing and focus"));
	option(5, kAnimatePreviews, B_TRANSLATE("Animate previews"));
	option(6, kBlurSwitcher, B_TRANSLATE("Blur behind the switcher"));
	option(7, kBlurMenus, B_TRANSLATE("Frosted menus"));
	option(8, kBlurTransparent, B_TRANSLATE("Blur behind translucent windows"));
	fOptions[0].box->SetToolTip(B_TRANSLATE("Press Ctrl+F11 again or Esc to return."));
	fOptions[1].box->SetToolTip(B_TRANSLATE("Drag to an edge for half the display, "
		"or a corner for a quarter. Hold Shift to skip snapping."));
	fOptions[5].box->SetToolTip(B_TRANSLATE("Animate Overview, Show Desktop and "
		"the application switcher."));
	fOptions[8].box->SetToolTip(B_TRANSLATE("In Terminal, set Background opacity "
		"below 100% to see the effect."));
	fEffects = fSavedEffects;
	_SetComposited(fSavedComposited);

	const char* current = B_TRANSLATE("Compositing is off");
	if (_Get(AS_IS_DESKTOP_COMPOSITED, false)) {
		bool direct = false;
		bool gles = false;
		if (!_Get(AS_IS_VULKAN_COMPOSITOR_ACTIVE, false, &direct, &gles))
			current = B_TRANSLATE("Active compositor: CPU");
		else if (gles)
			current = direct ? B_TRANSLATE("Active compositor: V3D GLES (direct display)")
				: B_TRANSLATE("Active compositor: V3D GLES (buffered display)");
		else if (direct)
			current = B_TRANSLATE("Active compositor: Vulkan (direct display)");
		else
			current = B_TRANSLATE("Active compositor: Vulkan (buffered display)");
	}
	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.Add(fCompositedCheckBox)
		.AddGroup(B_VERTICAL, B_USE_SMALL_SPACING)
			.Add(fVulkanCheckBox)
			.AddGrid(B_USE_WINDOW_SPACING, B_USE_SMALL_SPACING)
				.Add(fShadowsCheckBox, 0, 0)
				.Add(fRoundedCornersCheckBox, 1, 0)
				.Add(fDragTransparencyCheckBox, 0, 1)
				.Add(fOptions[1].box, 1, 1)
				.Add(fOptions[0].box, 0, 2)
				.Add(fOptions[2].box, 1, 2)
				.Add(fOptions[4].box, 0, 3)
				.Add(fOptions[3].box, 1, 3)
				.Add(fSwitcherPreviewsCheckBox, 0, 4)
				.Add(fOptions[6].box, 1, 4)
				.Add(fOptions[5].box, 0, 5)
				.Add(fOptions[7].box, 1, 5)
				.Add(fOptions[8].box, 0, 6)
				.End()
			.SetInsets(B_USE_WINDOW_SPACING, 0, 0, 0)
			.End()
		.AddGlue()
		.Add(new BStringView("current", current))
		.SetInsets(B_USE_WINDOW_SPACING);
}


CompositorSettingsView::~CompositorSettingsView()
{
}


void
CompositorSettingsView::AttachedToWindow()
{
	AdoptParentColors();

	fCompositedCheckBox->SetTarget(this);
	fShadowsCheckBox->SetTarget(this);
	fVulkanCheckBox->SetTarget(this);
	fRoundedCornersCheckBox->SetTarget(this);
	fDragTransparencyCheckBox->SetTarget(this);
	fSwitcherPreviewsCheckBox->SetTarget(this);
	for (const Option& option : fOptions)
		option.box->SetTarget(this);
}


void
CompositorSettingsView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgComposited:
			_Set(AS_SET_COMPOSITED_DESKTOP,
				fCompositedCheckBox->Value() == B_CONTROL_ON);
			_SetComposited(fCompositedCheckBox->Value() == B_CONTROL_ON);
			Window()->PostMessage(kMsgUpdate);
			_OfferRestart();
			break;

		case kMsgVulkan:
			_Set(AS_SET_VULKAN_COMPOSITOR,
				fVulkanCheckBox->Value() == B_CONTROL_ON);
			Window()->PostMessage(kMsgUpdate);
			break;

		case kMsgShadows:
			_Set(AS_SET_COMPOSITED_SHADOWS,
				fShadowsCheckBox->Value() == B_CONTROL_ON);
			Window()->PostMessage(kMsgUpdate);
			break;

		case kMsgRoundedCorners:
			_Set(AS_SET_COMPOSITED_ROUNDED_CORNERS,
				fRoundedCornersCheckBox->Value() == B_CONTROL_ON);
			Window()->PostMessage(kMsgUpdate);
			break;

		case kMsgDragTransparency:
			_Set(AS_SET_COMPOSITED_DRAG_TRANSPARENCY,
				fDragTransparencyCheckBox->Value() == B_CONTROL_ON);
			Window()->PostMessage(kMsgUpdate);
			break;

		case kMsgEffect:
		{
			uint32 effects = fEffects;
			for (const Option& option : fOptions) {
				if (option.box->Value() == B_CONTROL_ON)
					effects |= option.mask;
				else
					effects &= ~option.mask;
			}
			_SetEffects(effects);
			Window()->PostMessage(kMsgUpdate);
			break;
		}
		case kMsgSwitcherPreviews:
			_UpdateEffects();
			_Set(AS_SET_SWITCHER_PREVIEWS,
				fSwitcherPreviewsCheckBox->Value() == B_CONTROL_ON);
			Window()->PostMessage(kMsgUpdate);
			break;

		default:
			BView::MessageReceived(message);
			break;
	}
}


bool
CompositorSettingsView::IsDefaultable()
{
	return (fCompositedCheckBox->Value() == B_CONTROL_ON)
			!= kDefaultComposited
		|| (fShadowsCheckBox->Value() == B_CONTROL_ON) != kDefaultShadows
		|| fVulkanCheckBox->Value() == B_CONTROL_ON
		|| (fRoundedCornersCheckBox->Value() == B_CONTROL_ON)
			!= kDefaultRoundedCorners
		|| (fDragTransparencyCheckBox->Value() == B_CONTROL_ON)
			!= kDefaultDragTransparency
		|| (fSwitcherPreviewsCheckBox->Value() == B_CONTROL_ON)
			!= kDefaultSwitcherPreviews || fEffects != kDefaultCompositorEffects;
}


void
CompositorSettingsView::SetDefaults()
{
	_Set(AS_SET_COMPOSITED_DESKTOP, kDefaultComposited);
	_SetComposited(kDefaultComposited);
	_SetOption(fShadowsCheckBox, AS_SET_COMPOSITED_SHADOWS, kDefaultShadows);
	_SetOption(fVulkanCheckBox, AS_SET_VULKAN_COMPOSITOR, false);
	_SetOption(fRoundedCornersCheckBox, AS_SET_COMPOSITED_ROUNDED_CORNERS,
		kDefaultRoundedCorners);
	_SetOption(fDragTransparencyCheckBox,
		AS_SET_COMPOSITED_DRAG_TRANSPARENCY, kDefaultDragTransparency);
	_SetOption(fSwitcherPreviewsCheckBox,
		AS_SET_SWITCHER_PREVIEWS, kDefaultSwitcherPreviews);
	_SetEffects(kDefaultCompositorEffects);
}


bool
CompositorSettingsView::IsRevertable()
{
	return (fCompositedCheckBox->Value() == B_CONTROL_ON) != fSavedComposited
		|| (fShadowsCheckBox->Value() == B_CONTROL_ON) != fSavedShadows
		|| (fVulkanCheckBox->Value() == B_CONTROL_ON) != fSavedVulkan
		|| (fRoundedCornersCheckBox->Value() == B_CONTROL_ON)
			!= fSavedRoundedCorners
		|| (fDragTransparencyCheckBox->Value() == B_CONTROL_ON)
			!= fSavedDragTransparency
		|| (fSwitcherPreviewsCheckBox->Value() == B_CONTROL_ON)
			!= fSavedSwitcherPreviews || fEffects != fSavedEffects;
}


void
CompositorSettingsView::Revert()
{
	if (!IsRevertable())
		return;

	_Set(AS_SET_COMPOSITED_DESKTOP, fSavedComposited);
	_SetComposited(fSavedComposited);
	_SetOption(fShadowsCheckBox, AS_SET_COMPOSITED_SHADOWS, fSavedShadows);
	_SetOption(fVulkanCheckBox, AS_SET_VULKAN_COMPOSITOR, fSavedVulkan);
	_SetOption(fRoundedCornersCheckBox, AS_SET_COMPOSITED_ROUNDED_CORNERS,
		fSavedRoundedCorners);
	_SetOption(fDragTransparencyCheckBox,
		AS_SET_COMPOSITED_DRAG_TRANSPARENCY, fSavedDragTransparency);
	_SetOption(fSwitcherPreviewsCheckBox,
		AS_SET_SWITCHER_PREVIEWS, fSavedSwitcherPreviews);
	_SetEffects(fSavedEffects);
}


void
CompositorSettingsView::_OfferRestart()
{
	BAlert* alert = new BAlert(B_TRANSLATE("Restart"),
		B_TRANSLATE("The compositor is switched on or off when the system "
			"starts. Do you want to restart now?"),
		B_TRANSLATE("Later"), B_TRANSLATE("Restart"));
	alert->SetShortcut(0, B_ESCAPE);

	if (alert->Go() == 1)
		BRoster::Private().ShutDown(true, false, false);
}


/*!	The options only apply to a composited desktop, so they are greyed out
	without it, and keep their settings.
*/
void
CompositorSettingsView::_SetComposited(bool composited)
{
	fCompositedCheckBox->SetValue(composited);
	fShadowsCheckBox->SetEnabled(composited);
	fVulkanCheckBox->SetEnabled(composited);
	fRoundedCornersCheckBox->SetEnabled(composited);
	fDragTransparencyCheckBox->SetEnabled(composited);
	fSwitcherPreviewsCheckBox->SetEnabled(composited);
	_UpdateEffects();
}


void
CompositorSettingsView::_UpdateEffects()
{
	bool enabled = fCompositedCheckBox->Value() == B_CONTROL_ON;
	for (const Option& option : fOptions) {
		option.box->SetEnabled(enabled && (option.mask != kBlurSwitcher
			|| fSwitcherPreviewsCheckBox->Value() == B_CONTROL_ON));
	}
}


void
CompositorSettingsView::_SetEffects(uint32 effects)
{
	fEffects = effects;
	for (const Option& option : fOptions)
		option.box->SetValue((effects & option.mask) != 0);
	_UpdateEffects();
	BPrivate::AppServerLink link;
	link.StartMessage(AS_SET_COMPOSITOR_EFFECTS);
	link.Attach<uint32>(effects);
	link.Flush();
}


void
CompositorSettingsView::_SetOption(BCheckBox* checkBox, int32 code,
	bool value)
{
	_Set(code, value);
	checkBox->SetValue(value);
}


/*static*/ bool
CompositorSettingsView::_Get(int32 code, bool defaultValue, bool* direct, bool* gles)
{
	BPrivate::AppServerLink link;
	link.StartMessage(code);

	int32 status;
	bool value = defaultValue;
	if (link.FlushWithReply(status) == B_OK && status == B_OK) {
		link.Read<bool>(&value);
		if (direct != NULL)
			link.Read<bool>(direct);
		if (gles != NULL)
			link.Read<bool>(gles);
	}
	return value;
}


/*static*/ void
CompositorSettingsView::_Set(int32 code, bool value)
{
	BPrivate::AppServerLink link;
	link.StartMessage(code);
	link.Attach<bool>(value);
	link.Flush();
}
