/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "AirViewWindow.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>

#include <Accessible.h>
#include <Alert.h>
#include <Application.h>
#include <Beep.h>
#include <Bitmap.h>
#include <Button.h>
#include <Catalog.h>
#include <Clipboard.h>
#include <ControlLook.h>
#include <Cursor.h>
#include <FilePanel.h>
#include <LayoutBuilder.h>
#include <MenuBar.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <PrintJob.h>
#include <RecentItems.h>
#include <Roster.h>
#include <Screen.h>
#include <SeparatorView.h>
#include <StringFormat.h>
#include <StringView.h>
#include <ToolBar.h>

#include "AirViewApp.h"
#include "CanvasView.h"
#include "Constants.h"
#include "FontOutliner.h"
#include "IconData.h"
#include "ImageExport.h"
#include "ResizeWindow.h"
#include "SupportingAppsMenu.h"


#ifndef B_TRANSPARENT_WINDOW
	// comes with app_server's compositor
#	define B_TRANSPARENT_WINDOW 0x80000000
#endif


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "AirViewWindow"


static const bigtime_t kShowDelay = 300000;
	// how long the window waits for an image before it shows itself
static const bigtime_t kIdleTime = 2500000;

// Widths and sizes as parts of the longer side of the image: a line that is
// right for an icon can't be seen on a photo.
static const double kStrokes[] = { 0.0012, 0.0025, 0.005, 0.01, 0.02 };
static const double kFontSizes[] = { 0.018, 0.03, 0.05, 0.08, 0.13 };


struct NamedColor {
	const char*	name;
	uint32		color;
};

static const NamedColor kColors[] = {
	{ B_TRANSLATE_MARK("Red"), 0xffe62e2e },
	{ B_TRANSLATE_MARK("Orange"), 0xfff28c1e },
	{ B_TRANSLATE_MARK("Yellow"), 0xfff7d32b },
	{ B_TRANSLATE_MARK("Green"), 0xff35a854 },
	{ B_TRANSLATE_MARK("Teal"), 0xff14a5a5 },
	{ B_TRANSLATE_MARK("Blue"), 0xff2f7fe0 },
	{ B_TRANSLATE_MARK("Purple"), 0xff8a4fd0 },
	{ B_TRANSLATE_MARK("Pink"), 0xffe858a0 },
	{ B_TRANSLATE_MARK("Brown"), 0xff8a5a34 },
	{ B_TRANSLATE_MARK("White"), 0xffffffff },
	{ B_TRANSLATE_MARK("Gray"), 0xff8c8c8c },
	{ B_TRANSLATE_MARK("Black"), 0xff141414 }
};


static rgb_color
to_rgb(uint32 color)
{
	return make_color((color >> 16) & 0xff, (color >> 8) & 0xff,
		color & 0xff);
}


// A color with its name
class ColorItem : public BMenuItem {
public:
	ColorItem(const char* name, uint32 color, BMessage* message)
		:
		BMenuItem(name, message),
		fColor(color)
	{
	}

protected:
	virtual void GetContentSize(float* _width, float* _height)
	{
		BMenuItem::GetContentSize(_width, _height);
		if (_width != NULL)
			*_width += VectorIcons::Size(16) + VectorIcons::Size(8);
		if (_height != NULL)
			*_height = fmaxf(*_height, VectorIcons::Size(16) + 2);
	}

	virtual void DrawContent()
	{
		BPoint at = ContentLocation();
		int32 size = VectorIcons::Size(16);
		BRect swatch(0, 0, size - 1, size - 1);
		swatch.OffsetTo(at.x, Frame().top + floorf((Frame().Height() + 1
			- size) / 2));
		Menu()->PushState();
		Menu()->SetHighColor(to_rgb(fColor));
		Menu()->FillRoundRect(swatch, 3, 3);
		Menu()->SetHighColor(mix_color(ui_color(B_MENU_ITEM_TEXT_COLOR),
			ui_color(B_MENU_BACKGROUND_COLOR), 128));
		Menu()->StrokeRoundRect(swatch, 3, 3);
		Menu()->PopState();
		Menu()->MovePenTo(at.x + size + VectorIcons::Size(8), at.y);
		BMenuItem::DrawContent();
	}

private:
	uint32	fColor;
};


/*static*/ TextOutliner*
AirViewWindow::Outliner()
{
	static FontOutliner* sOutliner = NULL;
	if (sOutliner == NULL) {
		sOutliner = new FontOutliner;
		Annotation::SetOutliner(sOutliner);
	}
	return sOutliner;
}


// #pragma mark - building


AirViewWindow::AirViewWindow(BRect frame, const entry_ref& ref,
	const BMessenger& trackerMessenger)
	:
	BWindow(frame, ref.name, B_DOCUMENT_WINDOW,
		B_AUTO_UPDATE_SIZE_LIMITS | B_ASYNCHRONOUS_CONTROLS),
	fNavigator(ref, trackerMessenger),
	fLoading(false),
	fProgress(0),
	fJobThread(-1),
	fDiscard(false),
	fWasShown(false),
	fWasSized(false),
	fSavePanel(NULL),
	fPrintSettings(NULL),
	fFullScreen(false),
	fPanelBefore(kPageNone),
	fShowToolBar(true),
	fShowMarkup(false),
	fShowCaption(true),
	fSmooth(true),
	fEnlarge(false),
	fTranslucent(false),
	fSlideShow(NULL),
	fIdleRunner(NULL),
	fSlideShowDelay(4000000),
	fStrokeStep(2),
	fFontStep(2),
	fMergeKey(1)
{
	Outliner();
	system_info info;
	get_system_info(&info);
	fDocument.SetUndoLimit(info.max_pages * B_PAGE_SIZE / 6);

	fCanvas = new CanvasView(&fDocument);
	BScrollBar* horizontal = new CanvasScrollBar(B_HORIZONTAL, fCanvas);
	BScrollBar* vertical = new CanvasScrollBar(B_VERTICAL, fCanvas);
	fCanvas->SetScrollBars(horizontal, vertical);
	fScrollBars[0] = horizontal;
	fScrollBars[1] = vertical;
	fScrollCorner = new BView("corner", 0);
	fScrollCorner->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		// where nothing is drawn, a transparent window has a hole
	BAccessible::SetName(fCanvas, B_TRANSLATE("Image"));

	fInspector = new Inspector();
	fMenuBar = _BuildMenuBar();
	_BuildToolBars();

	fStatus = new BStringView("status", "");
	fStatus->SetTruncation(B_TRUNCATE_END);
	fStatus->SetExplicitMinSize(BSize(40, B_SIZE_UNSET));
	fStatus->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	BPopUpMenu* zoomMenu = new BPopUpMenu("zoom", false, false);
	const int32 kPercents[] = { 10, 25, 50, 100, 200, 400, 800 };
	zoomMenu->AddItem(new BMenuItem(B_TRANSLATE("Fit"),
		new BMessage(kMsgZoomToFit)));
	zoomMenu->AddSeparatorItem();
	for (int32 percent : kPercents) {
		BString label;
		fNumberFormat.FormatPercent(label, percent / 100.0);
		BMessage* message = new BMessage(kMsgSetZoom);
		message->AddFloat("zoom", percent / 100.0f);
		zoomMenu->AddItem(new BMenuItem(label.String(), message));
	}
	fZoomField = new BMenuField("zoom", NULL, zoomMenu);
	fZoomField->SetExplicitMinSize(BSize(
		be_plain_font->StringWidth("6400 %") * 1.9, B_SIZE_UNSET));
	fZoomField->SetExplicitMaxSize(fZoomField->ExplicitMinSize());
	fZoomField->SetToolTip(B_TRANSLATE("Size of the image on the screen"));
	BAccessible::SetName(fZoomField, B_TRANSLATE("Zoom"));

	fStatusBar = new BView("status bar", 0);
	fStatusBar->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BLayoutBuilder::Group<>(fStatusBar, B_HORIZONTAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_HALF_ITEM_INSETS, 1,
			be_control_look->GetScrollBarWidth() + 2, 1)
			// beside the corner that resizes the window
		.Add(fStatus)
		.Add(fZoomField);

	BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
		.Add(fMenuBar)
		.Add(fToolBar)
		.Add(fMarkupBar)
		.AddGroup(B_HORIZONTAL, 0)
			.AddGrid(0.0f, 0.0f)
				.Add(fCanvas, 0, 0)
				.Add(vertical, 1, 0)
				.Add(horizontal, 0, 1)
				.Add(fScrollCorner, 1, 1)
			.End()
			.Add(fInspector)
		.End()
		.Add(fStatusBar);

	fMarkupBar->Hide();
	fInspector->Hide();
	zoomMenu->SetTargetForItems(this);

	_RestoreSettings();
	_UpdateIcons();
	_SetStyle(fCanvas->Style());
	fCanvas->MakeFocus(true);
	AddShortcut(B_ENTER, B_COMMAND_KEY, new BMessage(kMsgFullScreen));
	AddShortcut('=', B_COMMAND_KEY, new BMessage(kMsgZoomIn));
		// where + needs the Shift key

	SetPulseRate(500000);
	_LoadImage();
	BMessage show(kMsgShowWindow);
	BMessageRunner::StartSending(this, &show, kShowDelay, 1);
}


AirViewWindow::~AirViewWindow()
{
	if (fJobThread >= 0) {
		status_t result;
		wait_for_thread(fJobThread, &result);
	}
	delete fSlideShow;
	delete fIdleRunner;
	delete fSavePanel;
	delete fPrintSettings;
	be_app->PostMessage(kMsgWindowClosed);
}


BMenuBar*
AirViewWindow::_BuildMenuBar()
{
	BMenuBar* bar = new BMenuBar("menu bar");

	fOpenWithMenu = new BMenu(B_TRANSLATE("Open with"));
	fSaveAsMenu = new BMenu(B_TRANSLATE("Save as"));
	fPageMenu = new BMenu(B_TRANSLATE("Page"));
	BMenu* recent = BRecentFilesList::NewFileListMenu(
		B_TRANSLATE("Open recent"), NULL, NULL, be_app, 10, true, NULL,
		kApplicationSignature);

	fRatingMenu = new BMenu(B_TRANSLATE("Rating"));
	for (int32 i = 0; i <= 10; i++) {
		BString label;
		if (i == 0)
			label = B_TRANSLATE("None");
		else
			fNumberFormat.Format(label, i);
		BMessage* message = new BMessage(kMsgSetRating);
		message->AddInt32("rating", i);
		fRatingMenu->AddItem(new BMenuItem(label.String(), message));
		if (i == 0)
			fRatingMenu->AddSeparatorItem();
	}

	fDelayMenu = new BMenu(B_TRANSLATE("Slide show delay"));
	fDelayMenu->SetRadioMode(true);
	for (int32 seconds : { 2, 3, 4, 5, 8, 10, 15, 20, 30, 60 }) {
		static BStringFormat format(B_TRANSLATE("{0, plural, "
			"one{# second} other{# seconds}}"));
		BString label;
		format.Format(label, seconds);
		BMessage* message = new BMessage(kMsgSlideShowDelay);
		message->AddInt64("delay", seconds * 1000000LL);
		fDelayMenu->AddItem(new BMenuItem(label.String(), message));
	}

	BMenu* effects = new BMenu(B_TRANSLATE("Effects"));
	for (int32 i = kEffectBlur; i <= kEffectPush; i++) {
		if (i == kEffectBulge)
			effects->AddSeparatorItem();
		BMessage* message = new BMessage(kMsgChooseEffect);
		message->AddInt32("effect", i);
		effects->AddItem(new BMenuItem(effect_name((effect_type)i), message));
	}

	BLayoutBuilder::Menu<>(bar)
		.AddMenu(B_TRANSLATE("File"))
			.AddItem(B_TRANSLATE("Open" B_UTF8_ELLIPSIS), kMsgOpen, 'O')
			.AddItem(recent)
			.AddItem(fOpenWithMenu)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Close"), B_QUIT_REQUESTED, 'W')
			.AddItem(B_TRANSLATE("Save"), kMsgSave, 'S')
			.AddItem(fSaveAsMenu)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Get info"), kMsgShowInTracker)
			.AddItem(B_TRANSLATE("Use as background" B_UTF8_ELLIPSIS),
				kMsgUseAsBackground)
			.AddItem(B_TRANSLATE("Move to Trash"), kMsgMoveToTrash, 'T')
			.AddSeparator()
			.AddItem(B_TRANSLATE("Page setup" B_UTF8_ELLIPSIS), kMsgPageSetup)
			.AddItem(B_TRANSLATE("Print" B_UTF8_ELLIPSIS), kMsgPreparePrint,
				'P')
			.AddSeparator()
			.AddItem(B_TRANSLATE("About airView"), B_ABOUT_REQUESTED)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Quit"), B_QUIT_REQUESTED, 'Q')
		.End()
		.AddMenu(B_TRANSLATE("Edit"))
			.AddItem(B_TRANSLATE("Undo"), B_UNDO, 'Z')
				.GetItem(fUndoItem)
			.AddItem(B_TRANSLATE("Redo"), B_REDO, 'Z', B_SHIFT_KEY)
				.GetItem(fRedoItem)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Copy"), B_COPY, 'C')
			.AddItem(B_TRANSLATE("Delete annotation"), kMsgDeleteAnnotation)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Select area"), kMsgSelectionTool)
			.AddItem(B_TRANSLATE("Select all"), B_SELECT_ALL, 'A')
			.AddItem(B_TRANSLATE("Clear selection"), kMsgClearSelection, 'A',
				B_SHIFT_KEY)
		.End()
		.AddMenu(B_TRANSLATE("View"))
			.AddItem(B_TRANSLATE("Zoom in"), kMsgZoomIn, '+')
			.AddItem(B_TRANSLATE("Zoom out"), kMsgZoomOut, '-')
			.AddItem(B_TRANSLATE("Zoom to fit"), kMsgZoomToFit, '0')
			.AddItem(B_TRANSLATE("Actual size"), kMsgActualSize, '1')
			.AddSeparator()
			.AddItem(B_TRANSLATE("Enlarge small images to fit"),
				kMsgEnlargeToFit)
			.AddItem(B_TRANSLATE("Smooth scaling"), kMsgSmoothScaling)
			.AddItem(B_TRANSLATE("Translucent background"), kMsgTranslucent)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Show tool bar"), kMsgShowToolBar)
			.AddItem(B_TRANSLATE("Information"), kMsgShowInfo, 'I')
			.AddSeparator()
			.AddItem(B_TRANSLATE("Slide show"), kMsgSlideShow)
			.AddItem(fDelayMenu)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Full screen"), kMsgFullScreen, B_ENTER)
			.AddItem(B_TRANSLATE("Show name in full screen"), kMsgShowCaption)
		.End()
		.AddMenu(B_TRANSLATE("Go"))
			.AddItem(B_TRANSLATE("Next image"), kMsgNextFile, B_RIGHT_ARROW)
			.AddItem(B_TRANSLATE("Previous image"), kMsgPreviousFile,
				B_LEFT_ARROW)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Next page"), kMsgNextPage, B_DOWN_ARROW)
			.AddItem(B_TRANSLATE("Previous page"), kMsgPreviousPage,
				B_UP_ARROW)
			.AddItem(B_TRANSLATE("First page"), kMsgFirstPage)
			.AddItem(B_TRANSLATE("Last page"), kMsgLastPage)
			.AddItem(fPageMenu)
		.End()
		.AddMenu(B_TRANSLATE("Image"))
			.AddItem(B_TRANSLATE("Auto enhance"), kMsgAutoEnhance, 'E')
			.AddItem(B_TRANSLATE("Adjust"), kMsgShowAdjust, 'J')
			.AddItem(B_TRANSLATE("Reset adjustments"), kMsgResetAdjustments)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Rotate right"), kMsgRotateRight, ']')
			.AddItem(B_TRANSLATE("Rotate left"), kMsgRotateLeft, '[')
			.AddItem(B_TRANSLATE("Rotate by 180°"), kMsgRotateAround)
			.AddItem(B_TRANSLATE("Flip left to right"), kMsgFlipHorizontal)
			.AddItem(B_TRANSLATE("Flip top to bottom"), kMsgFlipVertical)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Crop"), kMsgShowCrop, 'K')
			.AddItem(B_TRANSLATE("Crop to selection"), kMsgCropToSelection)
			.AddItem(B_TRANSLATE("Resize" B_UTF8_ELLIPSIS), kMsgResize)
			.AddSeparator()
			.AddItem(B_TRANSLATE("Annotate"), kMsgShowMarkup, 'M',
				B_SHIFT_KEY)
			.AddItem(effects)
			.AddSeparator()
			.AddItem(fRatingMenu)
		.End();

	// The menus have to be asked for their items: what a submenu holds
	// belongs to the window, but not the recent files.
	bar->FindItem(kMsgOpen)->SetTarget(be_app);
	bar->FindItem(B_ABOUT_REQUESTED)->SetTarget(be_app);
	bar->ItemAt(0)->Submenu()->FindItem(B_TRANSLATE("Quit"))
		->SetTarget(be_app);
	for (BMenu* menu : { fDelayMenu, fRatingMenu, effects })
		menu->SetTargetForItems(this);
	return bar;
}


void
AirViewWindow::_AddTool(BToolBar* bar, uint32 command,
	const VectorIcons::Data& icon, const char* label, const char* shortcut)
{
	BString tip(label);
	if (shortcut != NULL)
		tip << " (" << shortcut << ")";
	bar->AddAction(command, this, NULL, tip.String());
	BButton* button = bar->FindButton(command);
	BAccessible::SetName(button, label);
	// the image keeps the keyboard: arrows go on to the next one
	button->SetFlags(button->Flags() & ~B_NAVIGABLE);
	ToolIcon entry = { bar, command, icon };
	fIcons.push_back(entry);
}


void
AirViewWindow::_BuildToolBars()
{
	fToolBar = new BToolBar(B_HORIZONTAL);
	fToolBar->SetName("tool bar");
	_AddTool(fToolBar, kMsgPreviousFile, kPreviousIcon,
		B_TRANSLATE("Previous image"), "←");
	_AddTool(fToolBar, kMsgNextFile, kNextIcon, B_TRANSLATE("Next image"),
		"→");
	fToolBar->AddSeparator();
	_AddTool(fToolBar, kMsgZoomOut, kZoomOutIcon, B_TRANSLATE("Zoom out"),
		"-");
	_AddTool(fToolBar, kMsgZoomIn, kZoomInIcon, B_TRANSLATE("Zoom in"), "+");
	_AddTool(fToolBar, kMsgZoomToFit, kFitIcon, B_TRANSLATE("Zoom to fit"),
		"0");
	_AddTool(fToolBar, kMsgActualSize, kActualSizeIcon,
		B_TRANSLATE("Actual size"), "1");
	fToolBar->AddSeparator();
	_AddTool(fToolBar, kMsgRotateLeft, kRotateLeftIcon,
		B_TRANSLATE("Rotate left"), "[");
	_AddTool(fToolBar, kMsgRotateRight, kRotateRightIcon,
		B_TRANSLATE("Rotate right"), "]");
	_AddTool(fToolBar, kMsgAutoEnhance, kEnhanceIcon,
		B_TRANSLATE("Auto enhance"));
	fToolBar->AddGlue();
	_AddTool(fToolBar, kMsgShowMarkup, kMarkupIcon, B_TRANSLATE("Annotate"));
	_AddTool(fToolBar, kMsgShowCrop, kCropIcon, B_TRANSLATE("Crop"));
	_AddTool(fToolBar, kMsgShowAdjust, kAdjustIcon, B_TRANSLATE("Adjust"));
	_AddTool(fToolBar, kMsgShowEffects, kEffectsIcon, B_TRANSLATE("Effects"));
	_AddTool(fToolBar, kMsgShowInfo, kInfoIcon, B_TRANSLATE("Information"));
	fToolBar->AddSeparator();
	_AddTool(fToolBar, kMsgFullScreen, kFullScreenIcon,
		B_TRANSLATE("Full screen"));

	fMarkupBar = new BToolBar(B_HORIZONTAL);
	fMarkupBar->SetName("annotation bar");
	struct {
		canvas_tool			tool;
		VectorIcons::Data	icon;
		const char*			label;
	} const kTools[] = {
		{ kToolPointer, kPointerIcon,
			B_TRANSLATE("Select and move annotations") },
		{ kToolSelection, kSelectIcon, B_TRANSLATE("Select an area") },
		{ kToolArrow, kArrowIcon, B_TRANSLATE("Arrow") },
		{ kToolLine, kLineIcon, B_TRANSLATE("Line") },
		{ kToolRectangle, kRectangleIcon, B_TRANSLATE("Rectangle") },
		{ kToolEllipse, kEllipseIcon, B_TRANSLATE("Ellipse") },
		{ kToolPen, kPenIcon, B_TRANSLATE("Pen") },
		{ kToolHighlighter, kHighlighterIcon, B_TRANSLATE("Highlighter") },
		{ kToolText, kTextIcon, B_TRANSLATE("Text") },
		{ kToolCounter, kCounterIcon, B_TRANSLATE("Number") },
		{ kToolObscure, kObscureIcon, B_TRANSLATE("Hide details") }
	};
	for (const auto& tool : kTools) {
		_AddTool(fMarkupBar, kMsgToolBase + tool.tool, tool.icon, tool.label);
		if (tool.tool == kToolSelection)
			fMarkupBar->AddSeparator();
	}
	fMarkupBar->AddSeparator();
	_AddTool(fMarkupBar, kMsgChooseColor, kSwatchIcon, B_TRANSLATE("Color"));
	_AddTool(fMarkupBar, kMsgChooseStrokeWidth, kWidthIcon,
		B_TRANSLATE("Line width"));
	_AddTool(fMarkupBar, kMsgChooseFontSize, kFontSizeIcon,
		B_TRANSLATE("Text size"));
	_AddTool(fMarkupBar, kMsgSetFilled, kFilledIcon, B_TRANSLATE("Filled"));
	fMarkupBar->AddGlue();
	_AddTool(fMarkupBar, B_UNDO, kUndoIcon, B_TRANSLATE("Undo"));
	_AddTool(fMarkupBar, B_REDO, kRedoIcon, B_TRANSLATE("Redo"));
	_AddTool(fMarkupBar, kMsgDeleteAnnotation, kDeleteIcon,
		B_TRANSLATE("Delete annotation"));

	// floats over the image in full screen
	fFloatingBar = new BToolBar(B_HORIZONTAL);
	fFloatingBar->SetName("full screen bar");
	_AddTool(fFloatingBar, kMsgPreviousFile, kPreviousIcon,
		B_TRANSLATE("Previous image"), "←");
	_AddTool(fFloatingBar, kMsgNextFile, kNextIcon, B_TRANSLATE("Next image"),
		"→");
	fFloatingBar->AddSeparator();
	_AddTool(fFloatingBar, kMsgZoomOut, kZoomOutIcon, B_TRANSLATE("Zoom out"),
		"-");
	_AddTool(fFloatingBar, kMsgZoomIn, kZoomInIcon, B_TRANSLATE("Zoom in"),
		"+");
	_AddTool(fFloatingBar, kMsgZoomToFit, kFitIcon,
		B_TRANSLATE("Zoom to fit"), "0");
	fFloatingBar->AddSeparator();
	_AddTool(fFloatingBar, kMsgSlideShow, kSlideShowIcon,
		B_TRANSLATE("Slide show"));
	_AddTool(fFloatingBar, kMsgLeaveFullScreen, kLeaveFullScreenIcon,
		B_TRANSLATE("Leave full screen"), "Esc");
	fCanvas->AddChild(fFloatingBar);
	fFloatingBar->Hide();
}


void
AirViewWindow::_UpdateIcons()
{
	int32 size = VectorIcons::Size(24);
	rgb_color color = ui_color(B_PANEL_TEXT_COLOR);
	for (const ToolIcon& entry : fIcons) {
		BBitmap* bitmap = VectorIcons::CreateSymbol(entry.icon, size,
			entry.command == kMsgChooseColor
				? to_rgb(fCanvas->Style().color) : color);
		entry.bar->FindButton(entry.command)->SetIcon(bitmap);
		delete bitmap;
	}
}


void
AirViewWindow::_UpdateColorIcon()
{
	BBitmap* bitmap = VectorIcons::CreateSymbol(kSwatchIcon,
		VectorIcons::Size(24), to_rgb(fCanvas->Style().color));
	fMarkupBar->FindButton(kMsgChooseColor)->SetIcon(bitmap);
	delete bitmap;
}


void
AirViewWindow::_RestoreSettings()
{
	AppSettings* settings = my_app->Settings();
	AnnotationStyle style;
	bool showInfo = false;
	if (settings->Lock()) {
		fShowToolBar = settings->GetBool("ShowToolBar", fShowToolBar);
		fShowCaption = settings->GetBool("ShowCaption", fShowCaption);
		fSmooth = settings->GetBool("SmoothScaling", fSmooth);
		fEnlarge = settings->GetBool("EnlargeToFit", fEnlarge);
		fTranslucent = settings->GetBool("Translucent", fTranslucent);
		showInfo = settings->GetBool("ShowInfo", false);
		fSlideShowDelay = settings->GetTime("SlideShowDelay",
			fSlideShowDelay);
		style.color = settings->GetInt32("Color", style.color) | 0xff000000;
		style.filled = settings->GetBool("Filled", style.filled);
		fStrokeStep = std::max((int32)0, std::min((int32)4,
			settings->GetInt32("StrokeWidth", fStrokeStep)));
		fFontStep = std::max((int32)0, std::min((int32)4,
			settings->GetInt32("FontSize", fFontStep)));
		fPrintOptions.SetBounds(BRect(0, 0, 1023, 767));
		fPrintOptions.SetOption((enum PrintOptions::Option)settings->GetInt32(
			"PO:Option", fPrintOptions.Option()));
		fPrintOptions.SetZoomFactor(
			settings->GetFloat("PO:ZoomFactor", fPrintOptions.ZoomFactor()));
		fPrintOptions.SetDPI(settings->GetFloat("PO:DPI",
			fPrintOptions.DPI()));
		fPrintOptions.SetWidth(settings->GetFloat("PO:Width",
			fPrintOptions.Width()));
		fPrintOptions.SetHeight(settings->GetFloat("PO:Height",
			fPrintOptions.Height()));
		settings->Unlock();
	}
	fCanvas->SetStyle(style);
	fCanvas->SetSmooth(fSmooth);
	fCanvas->SetEnlargeToFit(fEnlarge);
	if (!fShowToolBar)
		fToolBar->Hide();
	if (showInfo)
		_ShowPanel(kPageInfo);
	_UpdateTransparency();
}


static void
store_setting(const std::function<void(AppSettings&)>& store)
{
	AppSettings* settings = my_app->Settings();
	if (settings->Lock()) {
		store(*settings);
		settings->Unlock();
	}
}


void
AirViewWindow::_SaveFrame()
{
	BRect frame = fFullScreen ? fWindowFrame : Frame();
	store_setting([&](AppSettings& settings) {
		settings.SetRect("WindowFrame", frame);
	});
}


// Lets what is behind the window shine through around the image.
void
AirViewWindow::_UpdateTransparency()
{
	bool transparent = fTranslucent && !fFullScreen
		&& AirViewApp::IsDesktopComposited();
	uint32 flags = Flags() & ~(uint32)B_TRANSPARENT_WINDOW;
	if (transparent)
		flags |= B_TRANSPARENT_WINDOW;
	if (flags != Flags())
		SetFlags(flags);
	fCanvas->SetTranslucent(transparent);
}


// #pragma mark - controls


void
AirViewWindow::_EnableItem(uint32 command, bool enabled)
{
	if (BMenuItem* item = fMenuBar->FindItem(command))
		item->SetEnabled(enabled);
	fToolBar->SetActionEnabled(command, enabled);
	fMarkupBar->SetActionEnabled(command, enabled);
	fFloatingBar->SetActionEnabled(command, enabled);
}


void
AirViewWindow::_MarkItem(uint32 command, bool marked)
{
	if (BMenuItem* item = fMenuBar->FindItem(command))
		item->SetMarked(marked);
	fToolBar->SetActionPressed(command, marked);
	fMarkupBar->SetActionPressed(command, marked);
	fFloatingBar->SetActionPressed(command, marked);
}


bool
AirViewWindow::_CanEdit() const
{
	return fDocument.HasImage() && !fLoading && fJob == NULL;
}


void
AirViewWindow::_UpdateControls()
{
	const bool hasImage = fDocument.HasImage();
	const bool canEdit = _CanEdit();
	const DocumentState& state = fDocument.State();

	for (uint32 command : { (uint32)kMsgZoomIn, (uint32)kMsgZoomOut,
			(uint32)kMsgZoomToFit, (uint32)kMsgActualSize,
			(uint32)kMsgShowInTracker, (uint32)kMsgUseAsBackground,
			(uint32)kMsgMoveToTrash, (uint32)kMsgPreparePrint,
			(uint32)B_COPY })
		_EnableItem(command, hasImage);
	for (uint32 command : { (uint32)kMsgRotateLeft, (uint32)kMsgRotateRight,
			(uint32)kMsgRotateAround, (uint32)kMsgFlipHorizontal,
			(uint32)kMsgFlipVertical, (uint32)kMsgAutoEnhance,
			(uint32)kMsgResize, (uint32)kMsgShowCrop,
			(uint32)kMsgSelectionTool, (uint32)B_SELECT_ALL })
		_EnableItem(command, canEdit);
	fSaveAsMenu->SetEnabled(canEdit);
	fRatingMenu->SetEnabled(hasImage);
	_EnableItem(kMsgSave, canEdit && fDocument.IsModified());
	_EnableItem(kMsgResetAdjustments,
		canEdit && !state.adjustments.IsNeutral());
	_EnableItem(kMsgCropToSelection, canEdit && fCanvas->HasSelection());
	_EnableItem(kMsgClearSelection, fCanvas->HasSelection());
	_EnableItem(kMsgDeleteAnnotation,
		canEdit && fCanvas->HasSelectedAnnotation());

	// what will be undone has a name
	_EnableItem(B_UNDO, canEdit && fDocument.CanUndo());
	_EnableItem(B_REDO, canEdit && fDocument.CanRedo());
	BString label;
	if (fDocument.CanUndo()) {
		label = B_TRANSLATE("Undo: %action%");
		label.ReplaceFirst("%action%", fDocument.UndoAction().c_str());
	} else
		label = B_TRANSLATE("Undo");
	if (label != fUndoItem->Label())
		fUndoItem->SetLabel(label.String());
	if (fDocument.CanRedo()) {
		label = B_TRANSLATE("Redo: %action%");
		label.ReplaceFirst("%action%", fDocument.RedoAction().c_str());
	} else
		label = B_TRANSLATE("Redo");
	if (label != fRedoItem->Label())
		fRedoItem->SetLabel(label.String());

	const int32 page = fNavigator.CurrentPage();
	const int32 pages = fNavigator.PageCount();
	_EnableItem(kMsgNextPage, page < pages);
	_EnableItem(kMsgLastPage, page < pages);
	_EnableItem(kMsgPreviousPage, page > 1);
	_EnableItem(kMsgFirstPage, page > 1);
	fPageMenu->SetEnabled(pages > 1);

	_MarkItem(kMsgShowToolBar, fShowToolBar);
	_MarkItem(kMsgShowCaption, fShowCaption);
	_MarkItem(kMsgSmoothScaling, fSmooth);
	_MarkItem(kMsgEnlargeToFit, fEnlarge);
	bool composited = AirViewApp::IsDesktopComposited();
	_EnableItem(kMsgTranslucent, composited);
	_MarkItem(kMsgTranslucent, composited && fTranslucent);
	_MarkItem(kMsgFullScreen, fFullScreen);
	_MarkItem(kMsgSlideShow, fSlideShow != NULL);
	_MarkItem(kMsgShowMarkup, fShowMarkup);
	const inspector_page panel = fInspector->Page();
	_MarkItem(kMsgShowAdjust, panel == kPageAdjust);
	_MarkItem(kMsgShowEffects, panel == kPageEffects);
	_MarkItem(kMsgShowCrop, panel == kPageCrop);
	_MarkItem(kMsgShowInfo, panel == kPageInfo);
	_MarkItem(kMsgSelectionTool, fCanvas->Tool() == kToolSelection);
	for (int32 i = kToolPointer; i <= kToolObscure; i++) {
		fMarkupBar->SetActionPressed(kMsgToolBase + i,
			fCanvas->Tool() == i);
		fMarkupBar->SetActionEnabled(kMsgToolBase + i, canEdit);
	}
	fMarkupBar->SetActionPressed(kMsgSetFilled, fCanvas->Style().filled);

	fInspector->SetAdjustments(state.adjustments, canEdit);
	fInspector->SetEffect(fCanvas->CurrentEffect(), canEdit);
	fInspector->SetCrop(fCanvas->CropArea(),
		canEdit && fCanvas->Tool() == kToolCrop);
	_UpdateTitle();
	_UpdateStatus();
}


void
AirViewWindow::_UpdateTitle()
{
	BString title(fNavigator.CurrentRef().name);
	if (fDocument.IsModified()) {
		BString modified(B_TRANSLATE("%name% (edited)"));
		modified.ReplaceFirst("%name%", title);
		title = modified;
	}
	if (title != Title())
		SetTitle(title.String());
}


void
AirViewWindow::_UpdateStatus()
{
	BString text;
	const PixelRect selection = fCanvas->Selection();
	if (fLoading) {
		text = B_TRANSLATE("Loading" B_UTF8_ELLIPSIS);
		if (fProgress > 0) {
			BString percent;
			fNumberFormat.FormatPercent(percent, fProgress / 100.0);
			text << " " << percent;
		}
	} else if (fJob != NULL)
		text = fActivity;
	else if (fDocument.HasImage()) {
		BString width;
		BString height;
		fNumberFormat.Format(width, fDocument.Width());
		fNumberFormat.Format(height, fDocument.Height());
		text << width << " × " << height;
		if (fImage != NULL && !fImage->type.IsEmpty())
			text << "  ·  " << fImage->type;
		if (fNavigator.PageCount() > 1) {
			BString pages(B_TRANSLATE("Page %page% of %count%"));
			BString number;
			fNumberFormat.Format(number, fNavigator.CurrentPage());
			pages.ReplaceFirst("%page%", number);
			fNumberFormat.Format(number, fNavigator.PageCount());
			pages.ReplaceFirst("%count%", number);
			text << "  ·  " << pages;
		}
		if (!selection.IsEmpty()) {
			BString selected(B_TRANSLATE("%width% × %height% selected"));
			fNumberFormat.Format(width, selection.Width());
			fNumberFormat.Format(height, selection.Height());
			selected.ReplaceFirst("%width%", width);
			selected.ReplaceFirst("%height%", height);
			text << "  ·  " << selected;
		}
	}
	if (text != fStatus->Text())
		fStatus->SetText(text.String());

	BString zoom;
	if (fDocument.HasImage())
		fNumberFormat.FormatPercent(zoom, fCanvas->Scale());
	BMenuItem* item = fZoomField->MenuItem();
	if (item != NULL && zoom != item->Label())
		item->SetLabel(zoom.String());
	fZoomField->SetEnabled(fDocument.HasImage());
}


void
AirViewWindow::_ShowPanel(inspector_page page)
{
	inspector_page old = fInspector->Page();
	if (old == page)
		return;
	if (old == kPageCrop && fCanvas->Tool() == kToolCrop)
		fCanvas->SetTool(kToolPointer);
	if (old == kPageEffects)
		_CancelEffect();
	fInspector->ShowPage(page);
	if (page == kPageCrop) {
		fCanvas->SetTool(kToolCrop);
		fCanvas->SetCropAspect(0);
	}
	bool visible = page != kPageNone && !fFullScreen;
	if (visible && fInspector->IsHidden(fInspector))
		fInspector->Show();
	else if (!visible && !fInspector->IsHidden(fInspector))
		fInspector->Hide();
	if (page == kPageInfo) {
		fInspector->SetInfo(fImage.get(), fNavigator.CurrentRef().name,
			fDocument.Width(), fDocument.Height());
	}
	store_setting([&](AppSettings& settings) {
		settings.SetBool("ShowInfo", page == kPageInfo);
	});
	fCanvas->MakeFocus(true);
	_UpdateControls();
}


void
AirViewWindow::_TogglePanel(inspector_page page)
{
	_ShowPanel(fInspector->Page() == page ? kPageNone : page);
}


void
AirViewWindow::_SetMarkupVisible(bool visible)
{
	if (fShowMarkup == visible)
		return;
	fShowMarkup = visible;
	if (visible && fMarkupBar->IsHidden(fMarkupBar))
		fMarkupBar->Show();
	else if (!visible && !fMarkupBar->IsHidden(fMarkupBar))
		fMarkupBar->Hide();
	if (visible) {
		if (fInspector->Page() == kPageCrop
			|| fInspector->Page() == kPageEffects)
			_ShowPanel(kPageNone);
	} else
		fCanvas->SetTool(kToolPointer);
	_UpdateControls();
}


BButton*
AirViewWindow::_FindButton(uint32 command) const
{
	return fMarkupBar->FindButton(command);
}


// Below the button that asked for it
void
AirViewWindow::_PopUp(BMenu* menu, uint32 command)
{
	BPopUpMenu* popUp = dynamic_cast<BPopUpMenu*>(menu);
	BButton* button = _FindButton(command);
	popUp->SetTargetForItems(this);
	popUp->SetAsyncAutoDestruct(true);
	BRect frame = button->ConvertToScreen(button->Bounds());
	popUp->Go(frame.LeftBottom() + BPoint(0, 1), true, true, frame, true);
}


void
AirViewWindow::ShowContextMenu(BPoint screenPoint)
{
	_UpdateControls();
	BPopUpMenu* menu = new BPopUpMenu("context", false, false);
	const uint32 kCommands[] = { kMsgDeleteAnnotation, 0, B_COPY,
		kMsgCropToSelection, 0, kMsgZoomToFit, kMsgActualSize, 0,
		kMsgRotateRight, kMsgRotateLeft, kMsgAutoEnhance, 0, kMsgNextFile,
		kMsgPreviousFile, kMsgSlideShow, 0, kMsgShowInfo, kMsgFullScreen, 0,
		kMsgMoveToTrash };
	for (uint32 command : kCommands) {
		if (command == 0) {
			if (menu->CountItems() > 0)
				menu->AddSeparatorItem();
			continue;
		}
		BMenuItem* item = fMenuBar->FindItem(command);
		if (item == NULL)
			continue;
		if ((command == kMsgDeleteAnnotation || command == kMsgCropToSelection)
			&& !item->IsEnabled())
			continue;
		BMenuItem* copy = new BMenuItem(item->Label(),
			new BMessage(command));
		copy->SetEnabled(item->IsEnabled());
		copy->SetMarked(item->IsMarked());
		copy->SetTarget(this);
		menu->AddItem(copy);
	}
	menu->SetAsyncAutoDestruct(true);
	menu->Go(screenPoint, true, true, true);
}


void
AirViewWindow::MenusBeginning()
{
	_UpdateControls();

	BMimeType type(fImage != NULL ? fImage->mimeType.String() : "image");
	update_supporting_apps_menu(fOpenWithMenu, &type, kMsgOpenWith, this);
	fOpenWithMenu->SetEnabled(fOpenWithMenu->CountItems() > 0);
	_BuildSaveAsMenu();

	int32 rating = 0;
	BNode node(&fNavigator.CurrentRef());
	if (node.ReadAttr("Media:Rating", B_INT32_TYPE, 0, &rating,
			sizeof(rating)) != (ssize_t)sizeof(rating))
		rating = 0;
	for (int32 i = 0; BMenuItem* item = fRatingMenu->ItemAt(i); i++) {
		if (item->Message() != NULL) {
			item->SetMarked(item->Message()->GetInt32("rating", -1)
				== rating);
		}
	}
	for (int32 i = 0; BMenuItem* item = fDelayMenu->ItemAt(i); i++) {
		if (item->Message()->GetInt64("delay", 0) == fSlideShowDelay)
			item->SetMarked(true);
	}

	const int32 pages = fNavigator.PageCount();
	if (fPageMenu->CountItems() != (pages > 1 ? pages : 0)) {
		fPageMenu->RemoveItems(0, fPageMenu->CountItems(), true);
		for (int32 i = 1; pages > 1 && i <= pages; i++) {
			BString label;
			fNumberFormat.Format(label, i);
			BMessage* message = new BMessage(kMsgGoToPage);
			message->AddInt32("page", i);
			BMenuItem* item = new BMenuItem(label.String(), message);
			item->SetTarget(this);
			fPageMenu->AddItem(item);
		}
	}
	for (int32 i = 0; BMenuItem* item = fPageMenu->ItemAt(i); i++)
		item->SetMarked(i + 1 == fNavigator.CurrentPage());
}


void
AirViewWindow::_ShowAlert(const char* text, status_t status)
{
	BString message(text);
	if (status != B_OK)
		message << "\n\n" << strerror(status);
	BAlert* alert = new BAlert(B_TRANSLATE("airView"), message.String(),
		B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go(NULL);
}


// #pragma mark - images


void
AirViewWindow::_LoadImage()
{
	fLoading = true;
	fProgress = 0;
	ImageLoader::Default().Load(fNavigator.CurrentRef(),
		fNavigator.CurrentPage(), this);
	_UpdateTitle();
	_UpdateStatus();
}


void
AirViewWindow::_ImageLoaded(BMessage* message)
{
	entry_ref ref;
	int32 page;
	if (message->FindRef("ref", &ref) != B_OK
		|| message->FindInt32("page", &page) != B_OK
		|| ref != fNavigator.CurrentRef() || page != fNavigator.CurrentPage()
		|| !fLoading) {
		// one that was left before it came
		return;
	}

	status_t status = message->GetInt32("error", B_OK);
	LoadedImageRef image;
	if (status == B_OK) {
		image = ImageLoader::Default().Find(ref, page);
		if (image == NULL) {
			// pushed out by others already
			_LoadImage();
			return;
		}
	}
	if (status != B_OK) {
		fLoading = false;
		fImage.reset();
		fDocument.SetTo(PyramidRef());
		fCanvas->ImageReplaced(true);
		_ShowFirstTime(false);
		BString text;
		if (status == B_NO_TRANSLATOR) {
			text = B_TRANSLATE("\"%name%\" is not an image, or its format is "
				"not supported.");
			status = B_OK;
		} else if (status == B_ENTRY_NOT_FOUND) {
			text = B_TRANSLATE("\"%name%\" does not exist any more.");
			status = B_OK;
		} else
			text = B_TRANSLATE("\"%name%\" could not be opened.");
		text.ReplaceFirst("%name%", ref.name);
		_UpdateControls();
		if (fSlideShow == NULL)
			_ShowAlert(text.String(), status);
		return;
	}

	// the final image in the place of its preview stays where it is
	bool isNew = fImage == NULL || !fImage->isPreview || fImage->ref != ref
		|| fImage->page != page;
	fLoading = image->isPreview;
	fImage = image;
	fNavigator.SetTo(ref, page, image->pageCount);
	const double growth = !isNew && fDocument.Width() > 0
		? (double)image->image->Width() / fDocument.Width() : 1;
	fDocument.SetTo(image->image);
	fCanvas->ImageReplaced(isNew, growth);
	_ShowFirstTime(true);
	// sizes that suit this image
	_SetStrokeStep(fStrokeStep);
	_SetFontStep(fFontStep);

	if (!image->isPreview) {
		if (page == 1) {
			save_image_size(ref, fDocument.Width(), fDocument.Height());
			be_roster->AddToRecentDocuments(&ref, kApplicationSignature);
		}
		// what is probably wanted next
		entry_ref other;
		if (fNavigator.GetNextFile(ref, other))
			ImageLoader::Default().Preload(other);
		if (fNavigator.GetPreviousFile(ref, other))
			ImageLoader::Default().Preload(other);
	}
	if (fInspector->Page() == kPageInfo) {
		fInspector->SetInfo(image.get(), ref.name, fDocument.Width(),
			fDocument.Height());
	}
	_UpdateCaption();
	_UpdateControls();
}


// The window comes up in the size of its first image. If that takes a while,
// it comes up without it, and gets that size later, unless somebody gave it
// another one.
void
AirViewWindow::_ShowFirstTime(bool hasImage)
{
	const bool show = !fWasShown;
	fWasShown = true;
	if (hasImage && !fWasSized && !fFullScreen
		&& (show || Frame() == fFirstFrame)) {
		Layout(true);
		BRect screen = BScreen(this).Frame();
		BSize chrome(Bounds().Width() - fCanvas->Bounds().Width(),
			Bounds().Height() - fCanvas->Bounds().Height());
		BSize limit(screen.Width() * 0.85 - chrome.width,
			screen.Height() * 0.82 - chrome.height);
		BSize size = fCanvas->PreferredSizeForImage(limit);
		float width = std::max(size.width + chrome.width, 640.0f);
		float height = std::max(size.height + chrome.height, 440.0f);
		BPoint at = Frame().LeftTop();
		at.x = std::max(screen.left + 8, std::min(at.x,
			screen.right - width - 16));
		at.y = std::max(screen.top + 32, std::min(at.y,
			screen.bottom - height - 16));
		MoveTo(at);
		ResizeTo(width, height);
		Layout(true);
		fCanvas->ZoomToFit(false);
	}
	if (hasImage) {
		// a preview may be smaller than the image
		fWasSized = !fImage->isPreview;
	}
	if (show)
		Show();
	if (!fWasSized)
		fFirstFrame = Frame();
}


void
AirViewWindow::_Leave(const std::function<void()>& then)
{
	fCanvas->CommitText();
	if (!fDocument.IsModified()) {
		then();
		return;
	}
	if (fAfterPrompt != NULL)
		return;
			// is being asked
	fAfterPrompt = then;
	BString text(B_TRANSLATE("Save the changes to \"%name%\"?"));
	text.ReplaceFirst("%name%", fNavigator.CurrentRef().name);
	BAlert* alert = new BAlert(fNavigator.CurrentRef().name, text.String(),
		B_TRANSLATE("Don't save"), B_TRANSLATE("Cancel"), B_TRANSLATE("Save"),
		B_WIDTH_AS_USUAL, B_OFFSET_SPACING, B_WARNING_ALERT);
	alert->SetShortcut(1, B_ESCAPE);
	alert->Go(new BInvoker(new BMessage(kMsgPromptReply), this));
}


void
AirViewWindow::_GoToFile(bool next)
{
	_Leave([=]() {
		if (next ? !fNavigator.NextFile() : !fNavigator.PreviousFile()) {
			beep();
			return;
		}
		_LoadImage();
	});
}


// #pragma mark - changes


void
AirViewWindow::_StartJob(const char* label,
	const std::function<status_t()>& work,
	const std::function<void(status_t)>& finish)
{
	if (fJob != NULL)
		return;
	fJob.reset(new Job);
	fJob->work = work;
	fJob->finish = finish;
	fJob->status = B_OK;
	fJob->window = BMessenger(this);
	fActivity = label;
	fJobThread = spawn_thread(&_JobEntry, "image job", B_NORMAL_PRIORITY,
		fJob.get());
	if (fJobThread < 0 || resume_thread(fJobThread) != B_OK) {
		status_t status = fJobThread < 0 ? fJobThread : B_ERROR;
		fJobThread = -1;
		std::shared_ptr<Job> job = fJob;
		fJob.reset();
		job->finish(status);
	}
	_UpdateControls();
}


/*static*/ int32
AirViewWindow::_JobEntry(void* _job)
{
	Job* job = (Job*)_job;
	BMessenger window = job->window;
	job->status = job->work();
	window.SendMessage(kMsgJobDone);
	return B_OK;
}


// Makes new pixels from those of the document, in a thread. What is drawn on
// the image becomes a part of it first, if it has to follow the change.
void
AirViewWindow::_ChangePixels(const char* action, bool flatten,
	const std::function<MutableRasterRef(const Raster&)>& change,
	const std::function<void(DocumentState&)>& adapt)
{
	if (!_CanEdit())
		return;
	fCanvas->CommitText();
	std::shared_ptr<DocumentState> state(new DocumentState(
		fDocument.State()));
	std::string name(action);
	_StartJob(B_TRANSLATE("Working" B_UTF8_ELLIPSIS), [=]() -> status_t {
		RasterRef source = state->image->Base();
		if (flatten && !state->annotations.empty()) {
			source = state->Flattened();
			state->annotations.clear();
			state->adjustments = Adjustments();
		}
		if (source == NULL)
			return B_NO_MEMORY;
		MutableRasterRef result = change(*source);
		if (result == NULL)
			return B_NO_MEMORY;
		state->image.reset(new Pyramid(result));
		return state->image->IsValid() ? B_OK : B_NO_MEMORY;
	}, [=](status_t status) {
		if (status != B_OK) {
			_ShowAlert(B_TRANSLATE("The image could not be changed."),
				status);
			return;
		}
		if (adapt != NULL)
			adapt(*state);
		fDocument.Change(*state, name);
		fCanvas->ImageReplaced(false);
		PostMessage(kMsgDocumentChanged);
	});
}


void
AirViewWindow::_Turn(int32 what, const char* action)
{
	_ChangePixels(action, true, [=](const Raster& image) {
		return turn_raster(image, (turn)what);
	}, [=](DocumentState&) {
		fCanvas->ClearSelection();
	});
}


void
AirViewWindow::_Crop(const PixelRect& area)
{
	PixelRect whole(0, 0, fDocument.Width(), fDocument.Height());
	PixelRect wanted = area.Intersect(whole);
	if (wanted.IsEmpty() || (wanted.left == 0 && wanted.top == 0
			&& wanted.right == whole.right && wanted.bottom == whole.bottom))
		return;
	_ChangePixels(B_TRANSLATE("Crop"), false, [=](const Raster& image) {
		return crop_raster(image, wanted);
	}, [=](DocumentState& state) {
		for (AnnotationRef& annotation : state.annotations) {
			AnnotationRef moved(annotation->Clone());
			moved->MoveBy(-wanted.left, -wanted.top);
			annotation = moved;
		}
		fCanvas->ClearSelection();
	});
}


void
AirViewWindow::_ApplyEffect()
{
	Effect effect = fCanvas->CurrentEffect();
	if (effect.IsNeutral())
		return;
	_ChangePixels(effect_name(effect.type), false, [=](const Raster& image) {
		return effect.Apply(image);
	}, [=](DocumentState&) {
		fCanvas->SetEffect(Effect());
	});
}


void
AirViewWindow::_CancelEffect()
{
	if (fCanvas->CurrentEffect().type != kEffectNone)
		fCanvas->SetEffect(Effect());
	_UpdateControls();
}


void
AirViewWindow::_AutoEnhance()
{
	if (!_CanEdit())
		return;
	Adjustments enhanced = auto_enhance(*fDocument.State().image);
	DocumentState state = fDocument.State();
	if (enhanced == state.adjustments)
		return;
	state.adjustments = enhanced;
	fDocument.Change(state, B_TRANSLATE("Auto enhance"));
	fCanvas->ContentChanged();
	_UpdateControls();
}


double
AirViewWindow::_ImageUnit() const
{
	int longer = std::max(fDocument.Width(), fDocument.Height());
	return longer > 0 ? longer : 1000;
}


// For what is drawn from now on, and for the selected annotation
void
AirViewWindow::_SetStyle(const AnnotationStyle& style)
{
	fCanvas->SetStyle(style);
	_UpdateColorIcon();
	fMarkupBar->SetActionPressed(kMsgSetFilled, style.filled);
	store_setting([&](AppSettings& settings) {
		settings.SetInt32("Color", style.color);
		settings.SetBool("Filled", style.filled);
		settings.SetInt32("StrokeWidth", fStrokeStep);
		settings.SetInt32("FontSize", fFontStep);
	});
}


void
AirViewWindow::_SetStrokeStep(int32 step)
{
	fStrokeStep = std::max((int32)0, std::min((int32)4, step));
	AnnotationStyle style = fCanvas->Style();
	style.strokeWidth = std::max(1.0, _ImageUnit() * kStrokes[fStrokeStep]);
	_SetStyle(style);
}


void
AirViewWindow::_SetFontStep(int32 step)
{
	fFontStep = std::max((int32)0, std::min((int32)4, step));
	AnnotationStyle style = fCanvas->Style();
	style.fontSize = std::max(9.0, _ImageUnit() * kFontSizes[fFontStep]);
	_SetStyle(style);
}


// #pragma mark - files


void
AirViewWindow::_BuildSaveAsMenu()
{
	if (fSaveAsMenu->CountItems() > 0)
		return;
	for (const ExportFormat& format : export_formats()) {
		BMessage* message = new BMessage(kMsgSaveAs);
		message->AddString("type", format.mimeType);
		BMenuItem* item = new BMenuItem(format.name.String(), message);
		item->SetTarget(this);
		fSaveAsMenu->AddItem(item);
	}
}


void
AirViewWindow::_Save(const std::function<void()>& then)
{
	ExportFormat format;
	if (fImage != NULL && fImage->pageCount == 1
		&& find_export_format(fImage->mimeType.String(), format)) {
		_SaveTo(fNavigator.CurrentRef(), format.mimeType.String(), then);
		return;
	}
	// Nothing writes raw data of a camera, or into one page of several.
	bool isPhoto = fImage != NULL && !fImage->info.IsEmpty();
	_ShowSavePanel(isPhoto ? "image/jpeg" : "image/png", then);
}


void
AirViewWindow::_ShowSavePanel(const char* mimeType,
	const std::function<void()>& then)
{
	ExportFormat format;
	if (!find_export_format(mimeType, format)) {
		_ShowAlert(B_TRANSLATE("No installed translator writes this "
			"format."));
		return;
	}
	if (fSavePanel != NULL && fSavePanel->IsShowing()) {
		fSavePanel->Window()->Activate();
		return;
	}
	fAfterSave = then;
	BMessage message(kMsgSavePanel);
	message.AddString("type", mimeType);
	BMessenger target(this);
	entry_ref directory;
	BEntry entry(&fNavigator.CurrentRef());
	BEntry parent;
	entry.GetParent(&parent);
	parent.GetRef(&directory);
	if (fSavePanel == NULL) {
		// One panel is enough for all times: it is not safe to delete it while
		// it reads a folder, or asks something.
		fSavePanel = new BFilePanel(B_SAVE_PANEL, &target, &directory, 0,
			false, &message);
	} else {
		fSavePanel->SetMessage(&message);
		fSavePanel->SetPanelDirectory(&directory);
	}

	BString name(fNavigator.CurrentRef().name);
	BString extension = format.Extension();
	if (!extension.IsEmpty()) {
		int32 dot = name.FindLast('.');
		if (dot > 0 && name.Length() - dot <= 6)
			name.Truncate(dot);
		name << "." << extension;
	}
	fSavePanel->SetSaveText(name.String());
	fSavePanel->Show();
}


void
AirViewWindow::_SaveTo(const entry_ref& target, const char* mimeType,
	const std::function<void()>& then)
{
	ExportFormat format;
	if (!_CanEdit() || !find_export_format(mimeType, format))
		return;
	fCanvas->CommitText();
	const DocumentState state = fDocument.State();
	const int64 serial = fDocument.Serial();
	const std::vector<uint8_t> exif = fImage != NULL ? fImage->exif
		: std::vector<uint8_t>();
	const entry_ref ref = target;
	_StartJob(B_TRANSLATE("Saving" B_UTF8_ELLIPSIS), [=]() -> status_t {
		RasterRef image = state.Flattened();
		if (image == NULL)
			return B_NO_MEMORY;
		return save_image(*image, format, ref, exif);
	}, [=](status_t status) {
		if (status != B_OK) {
			BString text(B_TRANSLATE("\"%name%\" could not be saved."));
			text.ReplaceFirst("%name%", ref.name);
			_ShowAlert(text.String(), status);
			return;
		}
		fDocument.MarkSaved(serial);
		ImageLoader::Default().Forget(ref);

		// The document is that file from now on.
		std::shared_ptr<LoadedImage> image(fImage != NULL
			? new LoadedImage(*fImage) : new LoadedImage());
		image->ref = ref;
		image->page = image->pageCount = 1;
		image->isPreview = false;
		image->type = format.name;
		image->mimeType = format.mimeType;
		BEntry entry(&ref, true);
		entry.GetModificationTime(&image->modified);
		entry.GetSize(&image->size);
		fImage = image;
		if (ref != fNavigator.CurrentRef()) {
			fNavigator.SetTo(ref);
			be_roster->AddToRecentDocuments(&ref, kApplicationSignature);
		}
		if (fInspector->Page() == kPageInfo) {
			fInspector->SetInfo(fImage.get(), ref.name, fDocument.Width(),
				fDocument.Height());
		}
		_UpdateCaption();
		if (then != NULL)
			then();
	});
}


RasterRef
AirViewWindow::_SelectedPixels() const
{
	RasterRef image = fDocument.State().Flattened();
	if (image != NULL && fCanvas->HasSelection())
		return crop_raster(*image, fCanvas->Selection());
	return image;
}


void
AirViewWindow::_DragSelection()
{
	RasterRef pixels = _SelectedPixels();
	if (pixels == NULL)
		return;
	BMessage drag(B_SIMPLE_DATA);
	drag.AddInt32("be:actions", B_COPY_TARGET);
	BString name(fNavigator.CurrentRef().name);
	int32 dot = name.FindLast('.');
	if (dot > 0)
		name.Truncate(dot);
	drag.AddString("be:clip_name", name);
	add_export_types(drag, fImage != NULL ? fImage->mimeType.String() : "");

	// what hangs on the pointer is small, and can be seen through
	double scale = std::min(1.0, 160.0 / std::max(pixels->Width(),
		pixels->Height()));
	MutableRasterRef small = resize_raster(*pixels,
		std::max(1, (int)(pixels->Width() * scale)),
		std::max(1, (int)(pixels->Height() * scale)));
	if (small == NULL)
		return;
	const bool hadAlpha = small->HasAlpha();
	small->SetHasAlpha(true);
	for (int y = 0; y < small->Height(); y++) {
		uint32_t* row = small->Row(y);
		for (int x = 0; x < small->Width(); x++) {
			uint32_t alpha = hadAlpha ? row[x] >> 24 : 255;
			row[x] = (row[x] & 0x00ffffff) | ((alpha * 180 / 255) << 24);
		}
	}
	// drawn by app_server, so it needs a bitmap that it knows
	BBitmap* bitmap = new BBitmap(BRect(0, 0, small->Width() - 1,
		small->Height() - 1), 0, B_RGBA32);
	for (int y = 0; y < small->Height(); y++) {
		memcpy((uint8*)bitmap->Bits() + y * bitmap->BytesPerRow(),
			small->Row(y), (size_t)small->Width() * 4);
	}
	fCanvas->SetMouseEventMask(B_POINTER_EVENTS);
	fCanvas->DragMessage(&drag, bitmap, B_OP_ALPHA,
		BPoint(small->Width() / 2, small->Height() / 2), fCanvas);
}


// #pragma mark - full screen and slide show


void
AirViewWindow::Zoom(BPoint, float, float)
{
	PostMessage(kMsgFullScreen);
}


void
AirViewWindow::_ToggleFullScreen()
{
	fFullScreen = !fFullScreen;
	DisableUpdates();
	if (fFullScreen) {
		fWindowFrame = Frame();
		_CancelEffect();
		if (fCanvas->Tool() == kToolCrop)
			_ShowPanel(kPageNone);
	}

	BView* const chrome[] = { fMenuBar, fToolBar, fMarkupBar, fStatusBar,
		fInspector, fScrollBars[0], fScrollBars[1], fScrollCorner };
	const bool wanted[] = { true, fShowToolBar, fShowMarkup, true,
		fInspector->Page() != kPageNone, true, true, true };
	for (size_t i = 0; i < B_COUNT_OF(chrome); i++) {
		bool show = !fFullScreen && wanted[i];
		if (show && chrome[i]->IsHidden(chrome[i]))
			chrome[i]->Show();
		else if (!show && !chrome[i]->IsHidden(chrome[i]))
			chrome[i]->Hide();
	}
	if (!fFloatingBar->IsHidden(fFloatingBar))
		fFloatingBar->Hide();

	if (fFullScreen) {
		SetLook(B_NO_BORDER_WINDOW_LOOK);
		SetFlags(Flags() | B_NOT_RESIZABLE | B_NOT_MOVABLE);
		SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
			// above Deskbar, too
		BRect screen = BScreen(this).Frame();
		MoveTo(screen.LeftTop());
		ResizeTo(screen.Width(), screen.Height());
		Activate();
		delete fIdleRunner;
		BMessage idle(kMsgIdle);
		fIdleRunner = new BMessageRunner(this, &idle, kIdleTime / 2);
	} else {
		SetFeel(B_NORMAL_WINDOW_FEEL);
		SetLook(B_DOCUMENT_WINDOW_LOOK);
		SetFlags(Flags() & ~(B_NOT_RESIZABLE | B_NOT_MOVABLE));
		MoveTo(fWindowFrame.LeftTop());
		ResizeTo(fWindowFrame.Width(), fWindowFrame.Height());
		delete fIdleRunner;
		fIdleRunner = NULL;
	}
	_UpdateTransparency();
	fCanvas->SetFullScreen(fFullScreen);
	Layout(true);
	fCanvas->ZoomToFit(false);
	EnableUpdates();
	fCanvas->MakeFocus(true);
	_UpdateCaption();
	_UpdateControls();
}


void
AirViewWindow::_UpdateCaption()
{
	fCanvas->SetCaption(fFullScreen && fShowCaption && fDocument.HasImage()
		? fNavigator.CurrentRef().name : "");
}


void
AirViewWindow::_StartSlideShow()
{
	BMessage next(kMsgSlideShowNext);
	delete fSlideShow;
	fSlideShow = new BMessageRunner(this, &next, fSlideShowDelay);
	fCanvas->SetFadeImages(true);
	_UpdateControls();
}


void
AirViewWindow::_StopSlideShow()
{
	if (fSlideShow == NULL)
		return;
	delete fSlideShow;
	fSlideShow = NULL;
	fCanvas->SetFadeImages(false);
	_UpdateControls();
}


void
AirViewWindow::WindowActivated(bool active)
{
	BWindow::WindowActivated(active);
	if (active) {
		// the compositor may have been switched on or off meanwhile
		_UpdateTransparency();
	}
}


// #pragma mark - printing


void
AirViewWindow::_PageSetup()
{
	BPrintJob job(fNavigator.CurrentRef().name);
	if (fPrintSettings != NULL)
		job.SetSettings(new BMessage(*fPrintSettings));
	if (job.ConfigPage() == B_OK) {
		delete fPrintSettings;
		fPrintSettings = job.Settings();
	}
}


void
AirViewWindow::_PrepareForPrint()
{
	if (fPrintSettings == NULL) {
		BPrintJob job(fNavigator.CurrentRef().name);
		if (job.ConfigJob() != B_OK)
			return;
				// there is no printer, or it was cancelled
		fPrintSettings = job.Settings();
	}
	fPrintOptions.SetBounds(BRect(0, 0, fDocument.Width() - 1,
		fDocument.Height() - 1));
	fPrintOptions.SetWidth(fDocument.Width());
	new PrintOptionsWindow(BPoint(Frame().left + 30, Frame().top + 50),
		&fPrintOptions, this);
}


// Draws the image for the printer.
class PrintView : public BView {
public:
	PrintView(BBitmap* bitmap, BRect frame)
		:
		BView(frame, "print", B_FOLLOW_NONE, B_WILL_DRAW),
		fBitmap(bitmap)
	{
	}

	virtual void Draw(BRect)
	{
		DrawBitmap(fBitmap, fBitmap->Bounds(), Bounds(),
			B_FILTER_BITMAP_BILINEAR);
	}

private:
	BBitmap*	fBitmap;
};


void
AirViewWindow::_Print(BMessage* message)
{
	status_t status;
	if (message->FindInt32("status", &status) != B_OK || status != B_OK
		|| !fDocument.HasImage())
		return;

	store_setting([&](AppSettings& settings) {
		settings.SetInt32("PO:Option", fPrintOptions.Option());
		settings.SetFloat("PO:ZoomFactor", fPrintOptions.ZoomFactor());
		settings.SetFloat("PO:DPI", fPrintOptions.DPI());
		settings.SetFloat("PO:Width", fPrintOptions.Width());
		settings.SetFloat("PO:Height", fPrintOptions.Height());
	});

	BPrintJob job(fNavigator.CurrentRef().name);
	if (fPrintSettings != NULL)
		job.SetSettings(new BMessage(*fPrintSettings));
	if (job.ConfigJob() != B_OK)
		return;
	delete fPrintSettings;
	fPrintSettings = job.Settings();

	RasterRef image = fDocument.State().Flattened();
	if (image == NULL)
		return;
	BBitmap bitmap(BRect(0, 0, image->Width() - 1, image->Height() - 1), 0,
		B_RGB32);
	if (bitmap.InitCheck() != B_OK) {
		_ShowAlert(B_TRANSLATE("The image could not be printed."),
			B_NO_MEMORY);
		return;
	}
	for (int y = 0; y < image->Height(); y++) {
		uint32_t* row = (uint32_t*)((uint8*)bitmap.Bits()
			+ (size_t)y * bitmap.BytesPerRow());
		// on white paper
		for (int x = 0; x < image->Width(); x++) {
			row[x] = over_premultiplied(premultiply(image->PixelAt(x, y)),
				0xffffffff);
		}
	}

	BRect paper = job.PrintableRect();
	double imageWidth = image->Width();
	double imageHeight = image->Height();
	double width;
	switch (fPrintOptions.Option()) {
		case PrintOptions::kFitToPage:
			width = std::min((double)paper.Width() + 1,
				imageWidth * (paper.Height() + 1) / imageHeight);
			break;
		case PrintOptions::kZoomFactor:
			width = imageWidth * fPrintOptions.ZoomFactor();
			break;
		case PrintOptions::kDPI:
			width = imageWidth * 72 / fPrintOptions.DPI();
			break;
		default:
			width = fPrintOptions.Width();
	}
	BRect frame(0, 0, width - 1, width * imageHeight / imageWidth - 1);
	PrintView* view = new PrintView(&bitmap, frame);
	BWindow* window = new BWindow(frame.OffsetToCopy(-20000, -20000), "print",
		B_NO_BORDER_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL, B_AVOID_FOCUS);
	window->AddChild(view);
	window->Show();
	job.BeginJob();
	if (window->Lock()) {
		job.DrawView(view, view->Bounds(), B_ORIGIN);
		window->Unlock();
	}
	job.SpoolPage();
	job.CommitJob();
	if (window->Lock())
		window->Quit();
}


// #pragma mark - messages


void
AirViewWindow::MessageReceived(BMessage* message)
{
	if (message->what >= kMsgToolBase
		&& message->what <= kMsgToolBase + kToolObscure) {
		fCanvas->SetTool((canvas_tool)(message->what - kMsgToolBase));
		fCanvas->MakeFocus(true);
		_UpdateControls();
		return;
	}

	if (message->WasDropped()) {
		entry_ref ref;
		if (message->FindRef("refs", &ref) == B_OK) {
			// the first here, others in windows of their own
			BMessage others(B_REFS_RECEIVED);
			entry_ref other;
			for (int32 i = 1; message->FindRef("refs", i, &other) == B_OK;
					i++)
				others.AddRef("refs", &other);
			if (others.HasRef("refs"))
				be_app->PostMessage(&others);
			_Leave([=]() {
				fNavigator.SetTo(ref);
				_LoadImage();
			});
			return;
		}
	}

	switch (message->what) {
		// from the workers
		case kMsgImageLoaded:
			_ImageLoaded(message);
			break;

		case kMsgLoadProgress:
		{
			entry_ref ref;
			float percent;
			if (fLoading && message->FindRef("ref", &ref) == B_OK
				&& ref == fNavigator.CurrentRef()
				&& message->FindFloat("percent", &percent) == B_OK) {
				fProgress = (int32)percent;
				_UpdateStatus();
			}
			break;
		}

		case kMsgJobDone:
		{
			status_t result;
			wait_for_thread(fJobThread, &result);
			fJobThread = -1;
			std::shared_ptr<Job> job = fJob;
			fJob.reset();
			if (job != NULL)
				job->finish(job->status);
			_UpdateControls();
			break;
		}

		case kMsgShowWindow:
			_ShowFirstTime(false);
			break;

		// file
		case kMsgOpenWith:
		{
			const char* signature;
			if (message->FindString("signature", &signature) == B_OK) {
				BMessage open(B_REFS_RECEIVED);
				open.AddRef("refs", &fNavigator.CurrentRef());
				be_roster->Launch(signature, &open);
			}
			break;
		}

		case kMsgSave:
			if (fDocument.IsModified())
				_Save(NULL);
			break;

		case kMsgSaveAs:
			_ShowSavePanel(message->GetString("type", "image/png"), NULL);
			break;

		case kMsgSavePanel:
		{
			entry_ref directory;
			const char* name;
			if (message->FindRef("directory", &directory) == B_OK
				&& message->FindString("name", &name) == B_OK) {
				BDirectory folder(&directory);
				BEntry entry(&folder, name);
				entry_ref ref;
				if (entry.GetRef(&ref) == B_OK) {
					std::function<void()> then = fAfterSave;
					fAfterSave = NULL;
					_SaveTo(ref, message->GetString("type", ""), then);
				}
			}
			break;
		}

		case B_CANCEL:
			fAfterSave = NULL;
			break;

		case kMsgPromptReply:
		{
			std::function<void()> then = fAfterPrompt;
			fAfterPrompt = NULL;
			int32 which = message->GetInt32("which", 1);
			if (which == 0) {
				// The document is given up; it must not ask again.
				fDocument.MarkSaved();
				then();
			} else if (which == 2)
				_Save(then);
			break;
		}

		case kMsgMoveToTrash:
			if (fJob != NULL)
				break;
			fDocument.MarkSaved();
			if (fNavigator.MoveFileToTrash())
				_LoadImage();
			else
				PostMessage(B_QUIT_REQUESTED);
			break;

		case kMsgShowInTracker:
		{
			BMessage info('Tinf');
			info.AddRef("refs", &fNavigator.CurrentRef());
			BMessenger("application/x-vnd.Be-TRAK").SendMessage(&info);
			break;
		}

		case kMsgUseAsBackground:
		{
			BMessage background(B_REFS_RECEIVED);
			background.AddRef("refs", &fNavigator.CurrentRef());
			background.AddInt32("placement", 'scpl');
				// understood by Backgrounds: scaled
			be_roster->Launch("application/x-vnd.haiku-backgrounds",
				&background);
			break;
		}

		case kMsgSetRating:
		{
			int32 rating = message->GetInt32("rating", 0);
			BNode node(&fNavigator.CurrentRef());
			if (rating > 0) {
				node.WriteAttr("Media:Rating", B_INT32_TYPE, 0, &rating,
					sizeof(rating));
			} else
				node.RemoveAttr("Media:Rating");
			break;
		}

		case kMsgPageSetup:
			_PageSetup();
			break;
		case kMsgPreparePrint:
			_PrepareForPrint();
			break;
		case kMsgPrint:
			_Print(message);
			break;

		// edit
		case B_UNDO:
		case B_REDO:
			fCanvas->CommitText();
			if (!_CanEdit())
				break;
			if (message->what == B_UNDO ? !fDocument.CanUndo()
					: !fDocument.CanRedo())
				break;
			{
				PyramidRef before = fDocument.State().image;
				if (message->what == B_UNDO)
					fDocument.Undo();
				else
					fDocument.Redo();
				if (before != fDocument.State().image)
					fCanvas->ImageReplaced(false);
				else
					fCanvas->ContentChanged();
			}
			_UpdateControls();
			break;

		case B_COPY:
		{
			RasterRef pixels = _SelectedPixels();
			status_t status = pixels == NULL ? B_NO_MEMORY
				: copy_to_clipboard(*pixels);
			if (status != B_OK) {
				_ShowAlert(B_TRANSLATE("The image could not be copied."),
					status);
			}
			break;
		}

		case B_COPY_TARGET:
		{
			RasterRef pixels = _SelectedPixels();
			if (pixels != NULL)
				answer_drop(message, *pixels);
			break;
		}

		case kMsgDragSelection:
			_DragSelection();
			break;

		case kMsgDeleteAnnotation:
			fCanvas->DeleteSelectedAnnotation();
			break;

		case kMsgSelectionTool:
			fCanvas->SetTool(fCanvas->Tool() == kToolSelection
				? kToolPointer : kToolSelection);
			break;

		case B_SELECT_ALL:
			if (_CanEdit())
				fCanvas->SelectAll();
			break;

		case kMsgClearSelection:
			fCanvas->ClearSelection();
			break;

		// view
		case kMsgZoomIn:
			fCanvas->ZoomIn();
			break;
		case kMsgZoomOut:
			fCanvas->ZoomOut();
			break;
		case kMsgZoomToFit:
			fCanvas->ZoomToFit();
			break;
		case kMsgActualSize:
			fCanvas->SetScale(1);
			break;
		case kMsgSetZoom:
			fCanvas->SetScale(message->GetFloat("zoom", 1));
			break;

		case kMsgEnlargeToFit:
			fEnlarge = !fEnlarge;
			fCanvas->SetEnlargeToFit(fEnlarge);
			store_setting([&](AppSettings& settings) {
				settings.SetBool("EnlargeToFit", fEnlarge);
			});
			break;

		case kMsgSmoothScaling:
			fSmooth = !fSmooth;
			fCanvas->SetSmooth(fSmooth);
			store_setting([&](AppSettings& settings) {
				settings.SetBool("SmoothScaling", fSmooth);
			});
			break;

		case kMsgTranslucent:
			fTranslucent = !fTranslucent;
			_UpdateTransparency();
			store_setting([&](AppSettings& settings) {
				settings.SetBool("Translucent", fTranslucent);
			});
			break;

		case kMsgShowToolBar:
			fShowToolBar = !fShowToolBar;
			if (!fFullScreen) {
				if (fShowToolBar)
					fToolBar->Show();
				else
					fToolBar->Hide();
			}
			store_setting([&](AppSettings& settings) {
				settings.SetBool("ShowToolBar", fShowToolBar);
			});
			break;

		case kMsgFullScreen:
			_ToggleFullScreen();
			break;

		case kMsgLeaveFullScreen:
			_StopSlideShow();
			if (fFullScreen)
				_ToggleFullScreen();
			break;

		case kMsgShowCaption:
			fShowCaption = !fShowCaption;
			_UpdateCaption();
			store_setting([&](AppSettings& settings) {
				settings.SetBool("ShowCaption", fShowCaption);
			});
			break;

		case kMsgShowToolBarIfHidden:
		{
			bool show = fFullScreen && message->GetBool("show", false);
			bool hidden = fFloatingBar->IsHidden(fFloatingBar);
			if (show && hidden) {
				BSize size = fFloatingBar->PreferredSize();
				fFloatingBar->ResizeTo(size.width, size.height);
				fFloatingBar->MoveTo(floorf((fCanvas->Bounds().Width()
					- size.width) / 2), 0);
				fFloatingBar->Show();
			} else if (!show && !hidden) {
				BPoint where;
				uint32 buttons;
				fFloatingBar->GetMouse(&where, &buttons, false);
				if (!fFloatingBar->Bounds().InsetByCopy(-20, -30).Contains(
						where))
					fFloatingBar->Hide();
			}
			break;
		}

		case kMsgIdle:
			// Only the picture is left when nobody moves the mouse.
			if (fFullScreen && idle_time() >= kIdleTime
				&& fFloatingBar->IsHidden(fFloatingBar))
				be_app->ObscureCursor();
			break;

		case kMsgSlideShow:
			if (fSlideShow != NULL)
				_StopSlideShow();
			else
				_StartSlideShow();
			break;

		case kMsgSlideShowNext:
			if (fLoading || fJob != NULL || fDocument.IsModified())
				break;
			if (fNavigator.NextFile() || fNavigator.FirstFile())
				_LoadImage();
			else
				_StopSlideShow();
			break;

		case kMsgSlideShowDelay:
			fSlideShowDelay = message->GetInt64("delay", fSlideShowDelay);
			if (fSlideShow != NULL)
				_StartSlideShow();
			store_setting([&](AppSettings& settings) {
				settings.SetTime("SlideShowDelay", fSlideShowDelay);
			});
			break;

		// go
		case kMsgNextFile:
			_GoToFile(true);
			break;
		case kMsgPreviousFile:
			_GoToFile(false);
			break;
		case kMsgFirstPage:
		case kMsgLastPage:
		case kMsgNextPage:
		case kMsgPreviousPage:
		case kMsgGoToPage:
		{
			int32 page = fNavigator.CurrentPage();
			if (message->what == kMsgFirstPage)
				page = 1;
			else if (message->what == kMsgLastPage)
				page = fNavigator.PageCount();
			else if (message->what == kMsgNextPage)
				page++;
			else if (message->what == kMsgPreviousPage)
				page--;
			else
				page = message->GetInt32("page", page);
			if (page < 1 || page > fNavigator.PageCount()
				|| page == fNavigator.CurrentPage())
				break;
			_Leave([=]() {
				if (fNavigator.GoToPage(page))
					_LoadImage();
			});
			break;
		}

		// image
		case kMsgRotateRight:
			_Turn(kTurnRight, B_TRANSLATE("Rotate right"));
			break;
		case kMsgRotateLeft:
			_Turn(kTurnLeft, B_TRANSLATE("Rotate left"));
			break;
		case kMsgRotateAround:
			_Turn(kTurnAround, B_TRANSLATE("Rotate by 180°"));
			break;
		case kMsgFlipHorizontal:
			_Turn(kFlipHorizontal, B_TRANSLATE("Flip left to right"));
			break;
		case kMsgFlipVertical:
			_Turn(kFlipVertical, B_TRANSLATE("Flip top to bottom"));
			break;

		case kMsgCropToSelection:
			_Crop(fCanvas->Selection());
			break;

		case kMsgResize:
			if (_CanEdit()) {
				(new ResizeWindow(this, fDocument.Width(),
					fDocument.Height()))->Show();
			}
			break;

		case kMsgApplyResize:
		{
			int32 width = message->GetInt32("width", 0);
			int32 height = message->GetInt32("height", 0);
			if (width > 0 && height > 0 && width <= 30000 && height <= 30000) {
				_ChangePixels(B_TRANSLATE("Resize"), true,
					[=](const Raster& image) {
						return resize_raster(image, width, height);
					}, [=](DocumentState&) {
						fCanvas->ClearSelection();
					});
			}
			break;
		}

		case kMsgAutoEnhance:
			_AutoEnhance();
			break;

		case kMsgResetAdjustments:
			if (_CanEdit() && !fDocument.State().adjustments.IsNeutral()) {
				DocumentState state = fDocument.State();
				state.adjustments = Adjustments();
				fDocument.Change(state, B_TRANSLATE("Reset adjustments"));
				fCanvas->ContentChanged();
				_UpdateControls();
			}
			break;

		case kMsgAdjustmentsChanged:
		case kMsgAdjustmentsDone:
			if (_CanEdit()) {
				DocumentState state = fDocument.State();
				Adjustments wanted = fInspector->GetAdjustments();
				if (!(wanted == state.adjustments)) {
					state.adjustments = wanted;
					fDocument.Change(state, B_TRANSLATE("Adjust"), fMergeKey);
					fCanvas->ContentChanged();
				}
			}
			if (message->what == kMsgAdjustmentsDone) {
				// the next movement is another step
				fMergeKey++;
				_UpdateControls();
			}
			break;

		// panels
		case kMsgShowMarkup:
			_SetMarkupVisible(!fShowMarkup);
			break;
		case kMsgShowAdjust:
			_TogglePanel(kPageAdjust);
			break;
		case kMsgShowEffects:
			_TogglePanel(kPageEffects);
			break;
		case kMsgShowInfo:
			_TogglePanel(kPageInfo);
			break;
		case kMsgShowCrop:
			if (fInspector->Page() == kPageCrop || _CanEdit()) {
				_SetMarkupVisible(false);
				_TogglePanel(kPageCrop);
			}
			break;

		case kMsgChooseEffect:
			if (_CanEdit()) {
				if (fFullScreen)
					_ToggleFullScreen();
				_SetMarkupVisible(false);
				_ShowPanel(kPageEffects);
				Effect effect;
				effect.SetTo((effect_type)message->GetInt32("effect", 0),
					fCanvas->Selection(), fDocument.Width(),
					fDocument.Height());
				fCanvas->SetEffect(effect);
				_UpdateControls();
			}
			break;

		case kMsgEffectChanged:
		{
			Effect effect = fCanvas->CurrentEffect();
			effect.SetStrength(fInspector->EffectStrength());
			effect.SetSize(fInspector->EffectSize());
			fCanvas->SetEffect(effect);
			fInspector->SetEffect(effect, _CanEdit());
			break;
		}

		case kMsgApplyEffect:
			_ApplyEffect();
			break;
		case kMsgCancelEffect:
			_CancelEffect();
			break;

		case kMsgSetCropAspect:
		{
			double width = message->GetInt32("width", 0);
			double height = message->GetInt32("height", 0);
			if (width < 0) {
				width = fDocument.Width();
				height = fDocument.Height();
			}
			fCanvas->SetCropAspect(height > 0 ? width / height : 0);
			break;
		}

		case kMsgApplyCrop:
		{
			PixelRect area = fCanvas->CropArea();
			_ShowPanel(kPageNone);
			_Crop(area);
			break;
		}

		case kMsgCancelCrop:
			_ShowPanel(kPageNone);
			break;

		// annotations
		case kMsgChooseColor:
		{
			BPopUpMenu* menu = new BPopUpMenu("colors", false, false);
			for (const NamedColor& entry : kColors) {
				BMessage* choose = new BMessage(kMsgSetColor);
				choose->AddInt32("color", entry.color);
				BMenuItem* item = new ColorItem(
					B_TRANSLATE_NOCOLLECT(entry.name), entry.color, choose);
				item->SetMarked(entry.color == fCanvas->Style().color);
				menu->AddItem(item);
			}
			_PopUp(menu, kMsgChooseColor);
			break;
		}

		case kMsgSetColor:
		{
			AnnotationStyle style = fCanvas->Style();
			style.color = message->GetInt32("color", style.color)
				| 0xff000000;
			_SetStyle(style);
			break;
		}

		case kMsgChooseStrokeWidth:
		case kMsgChooseFontSize:
		{
			const bool stroke = message->what == kMsgChooseStrokeWidth;
			const char* const widths[] = { B_TRANSLATE("Very thin"),
				B_TRANSLATE("Thin"), B_TRANSLATE("Medium"),
				B_TRANSLATE("Thick"), B_TRANSLATE("Very thick") };
			const char* const sizes[] = { B_TRANSLATE("Very small"),
				B_TRANSLATE("Small"), B_TRANSLATE("Medium"),
				B_TRANSLATE("Large"), B_TRANSLATE("Very large") };
			BPopUpMenu* menu = new BPopUpMenu("sizes", false, false);
			for (int32 i = 0; i < 5; i++) {
				BMessage* choose = new BMessage(stroke ? kMsgSetStrokeWidth
					: kMsgSetFontSize);
				choose->AddInt32("step", i);
				BMenuItem* item = new BMenuItem(stroke ? widths[i] : sizes[i],
					choose);
				item->SetMarked(i == (stroke ? fStrokeStep : fFontStep));
				menu->AddItem(item);
			}
			_PopUp(menu, message->what);
			break;
		}

		case kMsgSetStrokeWidth:
			_SetStrokeStep(message->GetInt32("step", 2));
			break;

		case kMsgSetFontSize:
			_SetFontStep(message->GetInt32("step", 2));
			break;

		case kMsgSetFilled:
		{
			AnnotationStyle style = fCanvas->Style();
			style.filled = !style.filled;
			_SetStyle(style);
			break;
		}

		// from the canvas
		case kMsgViewChanged:
			_UpdateStatus();
			break;
		case kMsgToolChanged:
			_UpdateColorIcon();
			_UpdateControls();
			break;
		case kMsgSelectionChanged:
			_UpdateStatus();
			_EnableItem(kMsgCropToSelection,
				_CanEdit() && fCanvas->HasSelection());
			_EnableItem(kMsgClearSelection, fCanvas->HasSelection());
			fInspector->SetCrop(fCanvas->CropArea(),
				_CanEdit() && fCanvas->Tool() == kToolCrop);
			break;
		case kMsgDocumentChanged:
			if (fInspector->Page() == kPageInfo) {
				fInspector->SetInfo(fImage.get(),
					fNavigator.CurrentRef().name, fDocument.Width(),
					fDocument.Height());
			}
			_UpdateControls();
			break;

		case B_COLORS_UPDATED:
		case B_FONTS_UPDATED:
			BWindow::MessageReceived(message);
			_UpdateIcons();
			fInspector->UpdateColors();
			_UpdateControls();
			break;

		default:
			BWindow::MessageReceived(message);
	}
}


bool
AirViewWindow::QuitRequested()
{
	if (fJob != NULL) {
		// closes when what it does is done
		BMessage again(B_QUIT_REQUESTED);
		BMessageRunner::StartSending(this, &again, 200000, 1);
		return false;
	}
	if (fSavePanel != NULL && fSavePanel->IsShowing()) {
		fSavePanel->Window()->Activate();
		return false;
	}
	fCanvas->CommitText();
	if (fDocument.IsModified()) {
		_Leave([=]() { PostMessage(B_QUIT_REQUESTED); });
		return false;
	}
	_SaveFrame();
	return true;
}
