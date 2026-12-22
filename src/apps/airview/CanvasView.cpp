/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "CanvasView.h"

#include <math.h>
#include <string.h>

#include <algorithm>

#include <Application.h>
#include <Bitmap.h>
#include <Catalog.h>
#include <Font.h>
#include <Message.h>
#include <MessageQueue.h>
#include <MessageRunner.h>
#include <Screen.h>
#include <TextView.h>
#include <Window.h>

#include "AirViewWindow.h"
#include "Constants.h"
#include "ImageExport.h"
#include "Parallel.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Canvas"


enum {
	kMsgRender		= 'rndr',
	kMsgAnimate		= 'anim',
	kMsgRenderFine	= 'fine'
};

static const bigtime_t kFrameTime = 1000000 / 60;
static const bigtime_t kZoomTime = 160000;
static const bigtime_t kFadeTime = 350000;
static const bigtime_t kFineDelay = 80000;
static const double kMaxScale = 64;
static const double kPixelScale = 6;
	// from here on pixels are shown as squares

// parts of a rectangle that can be dragged
enum {
	kPartNone		= 0,
	kPartLeft		= 1,
	kPartRight		= 2,
	kPartTop		= 4,
	kPartBottom		= 8,
	kPartInside		= 16
};

static const uint32 kHandleColor = 0xff2f7fe0;


static annotation_type
annotation_for(canvas_tool tool)
{
	return (annotation_type)(tool - kToolArrow + kArrow);
}


static bool
is_drawing_tool(canvas_tool tool)
{
	return tool >= kToolArrow;
}


static const char*
name_of(annotation_type type)
{
	switch (type) {
		case kArrow:
			return B_TRANSLATE("Add arrow");
		case kLine:
			return B_TRANSLATE("Add line");
		case kRectangle:
			return B_TRANSLATE("Add rectangle");
		case kEllipse:
			return B_TRANSLATE("Add ellipse");
		case kPen:
			return B_TRANSLATE("Draw");
		case kHighlighter:
			return B_TRANSLATE("Highlight");
		case kText:
			return B_TRANSLATE("Add text");
		case kCounter:
			return B_TRANSLATE("Add number");
		case kObscure:
			return B_TRANSLATE("Hide details");
	}
	return "";
}


// #pragma mark - TextEditor


// Text is written where it will be. Enter ends it, Shift+Enter starts a new
// line, Escape drops it.
class CanvasView::TextEditor : public BTextView {
public:
	TextEditor(CanvasView* canvas)
		:
		BTextView(BRect(0, 0, 40, 20), "text editor", BRect(0, 0, 40, 20),
			B_FOLLOW_NONE, B_WILL_DRAW),
		fCanvas(canvas)
	{
		SetStylable(false);
		SetWordWrap(false);
		SetInsets(2, 0, 2, 0);
	}

	virtual void KeyDown(const char* bytes, int32 numBytes)
	{
		// Either key ends the text. Undo takes it away again.
		if (numBytes == 1 && (bytes[0] == B_ESCAPE || (bytes[0] == B_ENTER
				&& (modifiers() & (B_SHIFT_KEY | B_OPTION_KEY)) == 0))) {
			BMessage message(kMsgSetTool);
			message.AddBool("cancel text", false);
			fCanvas->Looper()->PostMessage(&message, fCanvas);
			return;
		}
		BTextView::KeyDown(bytes, numBytes);
	}

protected:
	virtual void InsertText(const char* text, int32 length, int32 offset,
		const text_run_array* runs)
	{
		BTextView::InsertText(text, length, offset, runs);
		fCanvas->_LayoutText();
	}

	virtual void DeleteText(int32 from, int32 to)
	{
		BTextView::DeleteText(from, to);
		fCanvas->_LayoutText();
	}

private:
	CanvasView*	fCanvas;
};


// #pragma mark - CanvasScrollBar


CanvasScrollBar::CanvasScrollBar(orientation which, CanvasView* canvas)
	:
	BScrollBar(which == B_HORIZONTAL ? "horizontal" : "vertical", NULL, 0, 0,
		which),
	fCanvas(canvas)
{
}


void
CanvasScrollBar::ValueChanged(float value)
{
	fCanvas->ScrollToValue(Orientation(), value);
	BScrollBar::ValueChanged(value);
}


// #pragma mark - CanvasView


CanvasView::CanvasView(Document* document)
	:
	BView("canvas", B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE
		| B_TRANSPARENT_BACKGROUND),
	fDocument(document),
	fHorizontalBar(NULL),
	fVerticalBar(NULL),
	fUpdatingBars(false),
	fDeviceScale(1),
	fFit(true),
	fEnlarge(false),
	fSmooth(true),
	fTranslucent(false),
	fFullScreen(false),
	fFrame(NULL),
	fFadeImages(false),
	fFadeStart(0),
	fContentDirty(true),
	fContentFine(false),
	fRenderPending(false),
	fAnimationStart(0),
	fAnimationRunner(NULL),
	fFineRunner(NULL),
	fTool(kToolPointer),
	fCropAspect(0),
	fEditing(false),
	fSelected(-1),
	fTextEditor(NULL),
	fTextIndex(-1),
	fDragMode(kDragNone),
	fDragMoved(false),
	fDragPart(0),
	fMouseInside(false),
	fLastMouseMove(0)
{
	fAt.scale = 1;
	fAt.x = fAt.y = 0;
	fFrom = fTo = fAt;
	SetViewColor(B_TRANSPARENT_COLOR);
}


CanvasView::~CanvasView()
{
	delete fAnimationRunner;
	delete fFineRunner;
	fFrameRaster.reset();
	delete fFrame;
}


void
CanvasView::SetScrollBars(BScrollBar* horizontal, BScrollBar* vertical)
{
	fHorizontalBar = horizontal;
	fVerticalBar = vertical;
}


void
CanvasView::AttachedToWindow()
{
	BView::AttachedToWindow();
	_UpdateSize();
	SetEventMask(0);
}


BSize
CanvasView::MinSize()
{
	return BSize(160, 120);
}


BSize
CanvasView::MaxSize()
{
	return BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED);
}


BSize
CanvasView::PreferredSize()
{
	return BSize(480, 360);
}


// #pragma mark - what is shown


void
CanvasView::ImageReplaced(bool isNew, double growth)
{
	_EndText(false);
	fEditing = false;
	fSelected = -1;
	fDragMode = kDragNone;
	if (isNew) {
		fSelection = PixelRect();
		fEffect = Effect();
		if (fFadeImages && fContent != NULL) {
			fFadeFrom = fContent->Clone();
			fFadeStart = system_time();
			if (fAnimationRunner == NULL && Window() != NULL) {
				fAnimationRunner = new BMessageRunner(BMessenger(this),
					new BMessage(kMsgAnimate), kFrameTime);
			}
		}
	}
	fSelection = fSelection.Intersect(PixelRect(0, 0, fDocument->Width(),
		fDocument->Height()));
	if (fTool == kToolCrop) {
		fCrop = RectF(0, 0, fDocument->Width(), fDocument->Height());
		SetCropAspect(fCropAspect);
	}
	if (isNew || fFit) {
		fFit = true;
		_MoveTo(_FitPosition(), false);
	} else {
		Position at = fTo;
		at.scale /= growth;
		_MoveTo(_Constrained(at), false);
	}
	_InvalidateContent();
	_Notify(kMsgSelectionChanged);
}


void
CanvasView::ContentChanged()
{
	if (!fEditing && fSelected
			>= (int)fDocument->State().annotations.size())
		fSelected = -1;
	_InvalidateContent();
}


void
CanvasView::SetCaption(const char* text)
{
	if (fCaption == text)
		return;
	fCaption = text;
	_InvalidateOverlays();
}


void
CanvasView::SetTranslucent(bool translucent)
{
	if (fTranslucent == translucent)
		return;
	fTranslucent = translucent;
	_InvalidateContent();
}


void
CanvasView::SetFullScreen(bool fullScreen)
{
	fFullScreen = fullScreen;
	fLastMouseMove = system_time();
	_InvalidateContent();
}


void
CanvasView::SetSmooth(bool smooth)
{
	fSmooth = smooth;
	_InvalidateContent();
}


void
CanvasView::SetEnlargeToFit(bool enlarge)
{
	fEnlarge = enlarge;
	if (fFit)
		ZoomToFit();
}


// #pragma mark - geometry


PixelRect
CanvasView::_Bounds() const
{
	return fContent != NULL ? fContent->Bounds() : PixelRect();
}


Viewport
CanvasView::_View() const
{
	Viewport view;
	view.scale = fAt.scale;
	view.left = -fAt.x / fAt.scale;
	view.top = -fAt.y / fAt.scale;
	return view;
}


PointF
CanvasView::_FromView(BPoint view) const
{
	return PointF(view.x * fDeviceScale, view.y * fDeviceScale);
}


PointF
CanvasView::_ToImage(BPoint view) const
{
	PointF output = _FromView(view);
	return PointF((output.x - fAt.x) / fAt.scale,
		(output.y - fAt.y) / fAt.scale);
}


PointF
CanvasView::_ToOutput(PointF image) const
{
	return PointF(image.x * fAt.scale + fAt.x, image.y * fAt.scale + fAt.y);
}


// Makes the frame fit the view. Returns whether that was needed.
bool
CanvasView::_UpdateSize()
{
	if (Window() == NULL)
		return false;
	double scale = BScreen(Window()).DeviceScale();
	if (scale <= 0)
		scale = 1;
	BRect bounds = Bounds();
	int width = std::max(1, (int)ceil((bounds.Width() + 1) * scale));
	int height = std::max(1, (int)ceil((bounds.Height() + 1) * scale));
	if (fContent != NULL && fContent->Width() == width
		&& fContent->Height() == height && fDeviceScale == scale)
		return false;

	if (fFrame != NULL)
		Sync();
	fDeviceScale = scale;
	fFrameRaster.reset();
	delete fFrame;
	fFrame = new BBitmap(BRect(0, 0, width - 1, height - 1), 0, B_RGBA32);
	fContent = create_raster(width, height, true);
	fFadeFrom.reset();
	if (fFrame->InitCheck() != B_OK || fContent == NULL) {
		delete fFrame;
		fFrame = NULL;
		fContent.reset();
		return false;
	}
	fFrameRaster.reset(new Raster(width, height, fFrame->BytesPerRow() / 4,
		(uint32_t*)fFrame->Bits(), true, std::shared_ptr<void>()));

	_MoveTo(fFit ? _FitPosition() : _Constrained(fTo), false);
	fContentDirty = true;
	return true;
}


double
CanvasView::_FitScale() const
{
	PixelRect bounds = _Bounds();
	if (bounds.IsEmpty() || !fDocument->HasImage())
		return 1;
	double margin = 0;
	if (fTool == kToolCrop || fEffect.type == kEffectPerspective) {
		// the handles at the edges must be in reach
		margin = std::min(24 * fDeviceScale, bounds.Width() / 6.0);
	}
	double scale = std::min((bounds.Width() - 2 * margin)
			/ fDocument->Width(),
		(bounds.Height() - 2 * margin) / fDocument->Height());
	scale = std::max(scale, 0.001);
	return fEnlarge ? std::min(scale, kMaxScale) : std::min(scale, 1.0);
}


CanvasView::Position
CanvasView::_FitPosition() const
{
	Position position;
	position.scale = _FitScale();
	position.x = position.y = 0;
	return _Constrained(position);
}


// Keeps the image in sight: centered if it is smaller than the view, without
// a gap at the edges otherwise. Whole pixels keep it sharp.
CanvasView::Position
CanvasView::_Constrained(Position position) const
{
	PixelRect bounds = _Bounds();
	double width = fDocument->Width() * position.scale;
	double height = fDocument->Height() * position.scale;
	if (width <= bounds.Width())
		position.x = (bounds.Width() - width) / 2;
	else {
		position.x = std::min(0.0, std::max(bounds.Width() - width,
			position.x));
	}
	if (height <= bounds.Height())
		position.y = (bounds.Height() - height) / 2;
	else {
		position.y = std::min(0.0, std::max(bounds.Height() - height,
			position.y));
	}
	position.x = floor(position.x + 0.5);
	position.y = floor(position.y + 0.5);
	return position;
}


// The point of the image under the anchor stays there.
CanvasView::Position
CanvasView::_ZoomedAt(double scale, PointF anchor) const
{
	double least = std::min(_FitScale(), 1.0 / 16);
	scale = std::min(kMaxScale, std::max(least, scale));
	Position position;
	position.scale = scale;
	position.x = anchor.x - (anchor.x - fTo.x) * scale / fTo.scale;
	position.y = anchor.y - (anchor.y - fTo.y) * scale / fTo.scale;
	return _Constrained(position);
}


void
CanvasView::_StopAnimation()
{
	fAnimationStart = 0;
	if (fFadeFrom == NULL) {
		delete fAnimationRunner;
		fAnimationRunner = NULL;
	}
}


void
CanvasView::_MoveTo(const Position& position, bool animate)
{
	fFrom = fAt;
	fTo = position;
	if (animate && Window() != NULL && !Window()->IsHidden()
		&& fDocument->HasImage() && fFrom.scale != fTo.scale) {
		fAnimationStart = system_time();
		if (fAnimationRunner == NULL) {
			fAnimationRunner = new BMessageRunner(BMessenger(this),
				new BMessage(kMsgAnimate), kFrameTime);
		}
	} else {
		fAt = fTo;
		_StopAnimation();
	}
	_ViewChanged();
}


void
CanvasView::_ScrollBy(double dx, double dy)
{
	if (fAnimationStart != 0)
		_MoveTo(fTo, false);
	Position position = fTo;
	position.x -= dx;
	position.y -= dy;
	position = _Constrained(position);
	if (position.x != fTo.x || position.y != fTo.y)
		_MoveTo(position, false);
}


void
CanvasView::_ViewChanged()
{
	_UpdateScrollBars();
	_LayoutText();
	_InvalidateContent();
	_Notify(kMsgViewChanged);
}


void
CanvasView::_UpdateScrollBars()
{
	if (fHorizontalBar == NULL || fVerticalBar == NULL)
		return;
	fUpdatingBars = true;
	PixelRect bounds = _Bounds();
	for (int i = 0; i < 2; i++) {
		BScrollBar* bar = i == 0 ? fHorizontalBar : fVerticalBar;
		double size = (i == 0 ? fDocument->Width() : fDocument->Height())
			* fTo.scale / fDeviceScale;
		double visible = (i == 0 ? bounds.Width() : bounds.Height())
			/ fDeviceScale;
		double range = std::max(0.0, floor(size - visible + 0.5));
		bar->SetRange(0, range);
		bar->SetProportion(size > 0 ? std::min(1.0, visible / size) : 1);
		bar->SetSteps(20, std::max(20.0, visible * 0.9));
		bar->SetValue(range > 0 ? -(i == 0 ? fTo.x : fTo.y) / fDeviceScale
			: 0);
	}
	fUpdatingBars = false;
}


void
CanvasView::ScrollToValue(orientation which, float value)
{
	if (fUpdatingBars)
		return;
	double wanted = -value * fDeviceScale;
	if (which == B_HORIZONTAL)
		_ScrollBy(fTo.x - wanted, 0);
	else
		_ScrollBy(0, fTo.y - wanted);
}


// #pragma mark - zooming


static const double kSteps[] = { 1.0 / 32, 1.0 / 16, 1.0 / 8, 1.0 / 6,
	1.0 / 4, 1.0 / 3, 1.0 / 2, 2.0 / 3, 1, 1.5, 2, 3, 4, 6, 8, 12, 16, 24, 32,
	48, 64 };


void
CanvasView::ZoomIn()
{
	for (double step : kSteps) {
		if (step > fTo.scale * 1.01) {
			SetScale(step);
			return;
		}
	}
}


void
CanvasView::ZoomOut()
{
	for (int i = B_COUNT_OF(kSteps) - 1; i >= 0; i--) {
		if (kSteps[i] < fTo.scale * 0.99) {
			SetScale(kSteps[i]);
			return;
		}
	}
}


void
CanvasView::SetScale(double scale)
{
	if (!fDocument->HasImage())
		return;
	PixelRect bounds = _Bounds();
	PointF anchor(bounds.Width() / 2.0, bounds.Height() / 2.0);
	fFit = false;
	_MoveTo(_ZoomedAt(scale, anchor), true);
}


void
CanvasView::ZoomToFit(bool animate)
{
	fFit = true;
	_MoveTo(_FitPosition(), animate);
}


BSize
CanvasView::PreferredSizeForImage(BSize limit) const
{
	double width = fDocument->Width() / fDeviceScale;
	double height = fDocument->Height() / fDeviceScale;
	if (width <= 0 || height <= 0)
		return BSize(480, 360);
	double scale = std::min(1.0, std::min(limit.width / width,
		limit.height / height));
	return BSize(ceil(width * scale) - 1, ceil(height * scale) - 1);
}


// #pragma mark - drawing


void
CanvasView::_InvalidateContent()
{
	fContentDirty = true;
	_InvalidateOverlays();
}


void
CanvasView::_InvalidateOverlays()
{
	// Drawn after everything that is waiting now was handled: a fast mouse
	// moves many times between two frames.
	if (fRenderPending || Looper() == NULL)
		return;
	fRenderPending = Looper()->PostMessage(kMsgRender, this) == B_OK;
}


void
CanvasView::_Render()
{
	fRenderPending = false;
	if (fContent == NULL && !_UpdateSize())
		return;
	PixelRect dirty = fDrawnOverlays.Unite(_OverlayBounds());
	if (fContentDirty) {
		_RenderContent(false);
		dirty = _Bounds();
		if (_CanBeFiner())
			_ScheduleFine();
	}
	_Compose(dirty);
	_Push(dirty);
}


// Whether what was drawn in a hurry differs from the best there is
bool
CanvasView::_CanBeFiner() const
{
	if (!fSmooth || !fDocument->HasImage() || fContentFine)
		return false;
	if (fEffect.IsDistortion() && !fEffect.IsNeutral())
		return false;
	return fAt.scale < kPixelScale && fAt.scale != 1;
}


void
CanvasView::_ScheduleFine()
{
	delete fFineRunner;
	fFineRunner = new BMessageRunner(BMessenger(this),
		new BMessage(kMsgRenderFine), kFineDelay, 1);
}


void
CanvasView::_RenderContent(bool fine)
{
	fContentDirty = false;
	fContentFine = fine;
	PixelRect bounds = _Bounds();

	rgb_color panel = ui_color(B_PANEL_BACKGROUND_COLOR);
	int brightness = panel.Brightness();
	uint32 matte;
	if (fFullScreen)
		matte = 0xff000000;
	else if (fTranslucent)
		matte = brightness < 128 ? 0xa0202020 : 0xa0d0d0d0;
	else {
		rgb_color color = tint_color(panel, brightness < 128
			? B_DARKEN_1_TINT : B_DARKEN_2_TINT);
		matte = make_pixel(color.red, color.green, color.blue);
	}

	if (!fDocument->HasImage()) {
		for (int y = 0; y < bounds.bottom; y++) {
			uint32_t* row = fContent->Row(y);
			std::fill(row, row + bounds.right, matte);
		}
		return;
	}

	const DocumentState& state = fDocument->State();
	const Viewport view = _View();
	RenderOptions options;
	options.matte = matte;
	options.checkerSize = std::max(1, (int)(8 * fDeviceScale + 0.5));
	if (brightness < 128) {
		options.checker[0] = 0xff5a5a5a;
		options.checker[1] = 0xff484848;
	}
	if (fAt.scale >= kPixelScale || (!fSmooth && fAt.scale > 1))
		options.quality = kRenderPixels;
	else
		options.quality = fine ? kRenderFine : kRenderFast;

	Adjuster adjuster(state.adjustments);
	if (state.adjustments.HasColorChange())
		options.adjuster = &adjuster;
	bool hasEffect = !fEffect.IsNeutral();
	if (hasEffect && fEffect.IsDistortion())
		options.distortion = &fEffect.distortion;
	double sharpness = state.adjustments.sharpness;
	if (sharpness > 0 || (hasEffect && !fEffect.IsDistortion())) {
		options.filter = [&](Raster& pixels, const PixelRect& area) {
			if (hasEffect && !fEffect.IsDistortion()) {
				PixelRect where = pixels.Bounds();
				const PixelRect& wanted = fEffect.area;
				if (!wanted.IsEmpty()) {
					where = PixelRect(
						(int)floor(view.FromImageX(wanted.left) + 0.5),
						(int)floor(view.FromImageY(wanted.top) + 0.5),
						(int)floor(view.FromImageX(wanted.right) + 0.5),
						(int)floor(view.FromImageY(wanted.bottom) + 0.5));
				} else
					where = view.ImageFrame(fDocument->Width(),
						fDocument->Height());
				where.left -= area.left;
				where.right -= area.left;
				where.top -= area.top;
				where.bottom -= area.top;
				fEffect.ApplyTo(pixels, where, view.scale);
			}
			if (sharpness > 0) {
				sharpen_area(pixels, pixels.Bounds(), sharpness * 1.5,
					2 * view.scale);
			}
		};
	}
	render_view(*state.image, view, options, *fContent, bounds);

	// what is drawn on it ends where the image ends
	AnnotationTarget target = { *fContent, view.ImageFrame(fDocument->Width(),
		fDocument->Height()).Intersect(bounds), view };
	const std::vector<AnnotationRef>& annotations = fEditing ? fLive
		: state.annotations;
	for (size_t i = 0; i < annotations.size(); i++) {
		if (fTextEditor != NULL && (int)i == fTextIndex)
			continue;
		annotations[i]->Draw(target);
	}
}


void
CanvasView::_Compose(const PixelRect& dirty)
{
	if (fFrame == NULL)
		return;
	PixelRect area = dirty.Intersect(_Bounds());
	if (area.IsEmpty())
		return;

	// app_server may still read the last frame
	Sync();

	uint32_t mix = 256;
	if (fFadeFrom != NULL) {
		double part = (double)(system_time() - fFadeStart) / kFadeTime;
		if (part < 1)
			mix = (uint32_t)(256 * part);
		else
			fFadeFrom.reset();
	}
	parallel_for(area.Height(), 64, [&](int from, int to) {
		for (int y = area.top + from; y < area.top + to; y++) {
			const uint32_t* in = fContent->Row(y) + area.left;
			uint32_t* out = fFrameRaster->Row(y) + area.left;
			if (mix < 256) {
				const uint32_t* old = fFadeFrom->Row(y) + area.left;
				for (int x = 0; x < area.Width(); x++)
					out[x] = mix_pixels(old[x], in[x], mix);
			} else
				memcpy(out, in, (size_t)area.Width() * 4);
		}
	});
	_DrawOverlays(area);
	fDrawnOverlays = _OverlayBounds();
}


// Hands the finished part of the frame to app_server.
void
CanvasView::_Push(const PixelRect& dirty)
{
	PixelRect area = dirty.Intersect(_Bounds());
	if (fFrame == NULL || area.IsEmpty() || Window() == NULL)
		return;
	PushState();
	if (area.Width() < fFrame->Bounds().IntegerWidth() + 1
		|| area.Height() < fFrame->Bounds().IntegerHeight() + 1) {
		ClipToRect(BRect(floor(area.left / fDeviceScale),
			floor(area.top / fDeviceScale),
			ceil(area.right / fDeviceScale),
			ceil(area.bottom / fDeviceScale)));
	}
	SetDrawingMode(B_OP_COPY);
	DrawBitmapAsync(fFrame, fFrame->Bounds(), fFrame->Bounds(),
		B_DEVICE_PIXEL_BITMAP);
	PopState();
	Flush();
}


void
CanvasView::Draw(BRect updateRect)
{
	_UpdateSize();
	if (fContent == NULL)
		return;
	if (fContentDirty) {
		_RenderContent(false);
		_Compose(_Bounds());
		if (_CanBeFiner())
			_ScheduleFine();
	}
	SetDrawingMode(B_OP_COPY);
	DrawBitmapAsync(fFrame, fFrame->Bounds(), fFrame->Bounds(),
		B_DEVICE_PIXEL_BITMAP);
}


void
CanvasView::FrameResized(float width, float height)
{
	BView::FrameResized(width, height);
	if (_UpdateSize())
		_InvalidateContent();
}


// #pragma mark - overlays


static PixelRect
grown_rect(const RectF& rect, double by)
{
	return PixelRect((int)floor(rect.left - by), (int)floor(rect.top - by),
		(int)ceil(rect.right + by), (int)ceil(rect.bottom + by));
}


PixelRect
CanvasView::_OverlayBounds() const
{
	const double margin = 8 * fDeviceScale;
	PixelRect bounds;
	if (!fDocument->HasImage())
		return bounds;
	if (fTool == kToolCrop) {
		// everything around it is dimmed
		return _Bounds();
	}
	if (!fSelection.IsEmpty()) {
		bounds = bounds.Unite(grown_rect(RectF(
			_ToOutput(PointF(fSelection.left, fSelection.top)),
			_ToOutput(PointF(fSelection.right, fSelection.bottom))), margin));
	}
	if (fSelected >= 0) {
		const std::vector<AnnotationRef>& annotations = fEditing ? fLive
			: fDocument->State().annotations;
		if (fSelected < (int)annotations.size()) {
			RectF area = annotations[fSelected]->Bounds();
			bounds = bounds.Unite(grown_rect(RectF(
				_ToOutput(PointF(area.left, area.top)),
				_ToOutput(PointF(area.right, area.bottom))), margin));
		}
	}
	if (fEffect.IsDistortion())
		return _Bounds();
	if (!fCaption.IsEmpty())
		bounds = bounds.Unite(_CaptionFrame());
	return bounds.Intersect(_Bounds());
}


void
CanvasView::_DrawHandle(PathFiller& path, PointF where, const PixelRect& clip,
	bool round)
{
	double size = 5 * fDeviceScale;
	if (round) {
		path.AddEllipse(where.x, where.y, size, size);
		path.Fill(*fFrameRaster, clip, 0xffffffff);
		path.AddEllipseFrame(where.x, where.y, size, size,
			1.5 * fDeviceScale);
	} else {
		size -= fDeviceScale;
		path.AddRect(where.x - size, where.y - size, where.x + size,
			where.y + size);
		path.Fill(*fFrameRaster, clip, 0xffffffff);
		path.AddFrame(where.x - size, where.y - size, where.x + size,
			where.y + size, 0, 1.5 * fDeviceScale);
	}
	path.Fill(*fFrameRaster, clip, kHandleColor);
}


static void
add_dashes(PathFiller& path, PointF from, PointF to, double width,
	double length, bool odd)
{
	double total = hypot(to.x - from.x, to.y - from.y);
	if (total <= 0)
		return;
	double dx = (to.x - from.x) / total;
	double dy = (to.y - from.y) / total;
	for (double at = odd ? length : 0; at < total; at += 2 * length) {
		double end = std::min(total, at + length);
		path.AddLine(PointF(from.x + dx * at, from.y + dy * at),
			PointF(from.x + dx * end, from.y + dy * end), width, false);
	}
}


void
CanvasView::_DrawOverlays(const PixelRect& clip)
{
	if (!fDocument->HasImage())
		return;
	Raster& frame = *fFrameRaster;
	PathFiller path;
	const double unit = fDeviceScale;

	if (!fSelection.IsEmpty()) {
		// Dashes in both tones are seen on every picture. Only what is in
		// sight is drawn: at a large scale there would be many.
		PointF a = _ToOutput(PointF(fSelection.left, fSelection.top));
		PointF b = _ToOutput(PointF(fSelection.right, fSelection.bottom));
		const double far = 40;
		PixelRect bounds = _Bounds();
		a.x = std::max(-far, floor(a.x)) + unit / 2;
		a.y = std::max(-far, floor(a.y)) + unit / 2;
		b.x = std::min(bounds.right + far, floor(b.x)) - unit / 2;
		b.y = std::min(bounds.bottom + far, floor(b.y)) - unit / 2;
		for (int i = 0; i < 2; i++) {
			add_dashes(path, a, PointF(b.x, a.y), unit, 4 * unit, i == 1);
			add_dashes(path, PointF(b.x, a.y), b, unit, 4 * unit, i == 1);
			add_dashes(path, PointF(a.x, b.y), b, unit, 4 * unit, i == 1);
			add_dashes(path, a, PointF(a.x, b.y), unit, 4 * unit, i == 1);
			path.Fill(frame, clip, i == 0 ? 0xff000000 : 0xffffffff);
		}
	}

	if (fSelected >= 0 && fTextEditor == NULL) {
		const std::vector<AnnotationRef>& annotations = fEditing ? fLive
			: fDocument->State().annotations;
		if (fSelected < (int)annotations.size()) {
			const Annotation& annotation = *annotations[fSelected];
			if (annotation.CountHandles() < 2) {
				RectF area = annotation.Bounds();
				PointF a = _ToOutput(PointF(area.left, area.top));
				PointF b = _ToOutput(PointF(area.right, area.bottom));
				path.AddFrame(a.x, a.y, b.x, b.y, 3 * unit, unit);
				path.Fill(frame, clip, kHandleColor);
			}
			for (int i = 0; i < annotation.CountHandles(); i++) {
				_DrawHandle(path, _ToOutput(annotation.HandleAt(i)), clip,
					true);
			}
		}
	}

	if (fTool == kToolCrop) {
		PixelRect image = _View().ImageFrame(fDocument->Width(),
			fDocument->Height());
		PointF a = _ToOutput(PointF(fCrop.left, fCrop.top));
		PointF b = _ToOutput(PointF(fCrop.right, fCrop.bottom));
		a = PointF(floor(a.x + 0.5), floor(a.y + 0.5));
		b = PointF(floor(b.x + 0.5), floor(b.y + 0.5));
		path.AddRect(image.left, image.top, image.right, a.y);
		path.AddRect(image.left, b.y, image.right, image.bottom);
		path.AddRect(image.left, a.y, a.x, b.y);
		path.AddRect(b.x, a.y, image.right, b.y);
		path.Fill(frame, clip, 0x99000000);
		// thirds help to compose
		for (int i = 1; i < 3; i++) {
			double x = floor(a.x + (b.x - a.x) * i / 3);
			double y = floor(a.y + (b.y - a.y) * i / 3);
			path.AddRect(x, a.y, x + unit, b.y);
			path.AddRect(a.x, y, b.x, y + unit);
		}
		path.Fill(frame, clip, 0x60ffffff);
		path.AddFrame(a.x - unit, a.y - unit, b.x + unit, b.y + unit, 0,
			2 * unit);
		path.Fill(frame, clip, 0xffffffff);
		double middleX = (a.x + b.x) / 2;
		double middleY = (a.y + b.y) / 2;
		const PointF handles[] = { a, PointF(middleX, a.y), PointF(b.x, a.y),
			PointF(b.x, middleY), b, PointF(middleX, b.y), PointF(a.x, b.y),
			PointF(a.x, middleY) };
		for (const PointF& handle : handles)
			_DrawHandle(path, handle, clip, false);
	}

	if (fEffect.IsDistortion()) {
		const Distortion& distortion = fEffect.distortion;
		switch (fEffect.type) {
			case kEffectBulge:
			case kEffectSwirl:
			case kEffectRipple:
			{
				PointF center = _ToOutput(PointF(distortion.centerX,
					distortion.centerY));
				double radius = distortion.radius * fAt.scale;
				path.AddEllipseFrame(center.x, center.y, radius + unit,
					radius + unit, 3 * unit);
				path.Fill(frame, clip, 0x60000000);
				path.AddEllipseFrame(center.x, center.y, radius, radius,
					unit);
				path.Fill(frame, clip, 0xffffffff);
				_DrawHandle(path, center, clip, true);
				break;
			}
			case kEffectPerspective:
			{
				PointF corners[4];
				for (int i = 0; i < 4; i++) {
					corners[i] = _ToOutput(PointF(distortion.corners[i][0],
						distortion.corners[i][1]));
				}
				for (int i = 0; i < 4; i++) {
					path.AddLine(corners[i], corners[(i + 1) % 4],
						1.5 * unit);
				}
				path.Fill(frame, clip, 0xffffffff);
				for (int i = 0; i < 4; i++)
					_DrawHandle(path, corners[i], clip, true);
				break;
			}
			case kEffectPush:
				if (fMouseInside) {
					PointF center = _FromView(fMouse);
					double radius = distortion.radius * fAt.scale;
					path.AddEllipseFrame(center.x, center.y, radius + unit,
						radius + unit, 3 * unit);
					path.Fill(frame, clip, 0x60000000);
					path.AddEllipseFrame(center.x, center.y, radius, radius,
						unit);
					path.Fill(frame, clip, 0xffffffff);
				}
				break;
			default:
				break;
		}
	}

	if (!fCaption.IsEmpty())
		_DrawCaption(clip);
}


PixelRect
CanvasView::_CaptionFrame() const
{
	TextOutliner* outliner = AirViewWindow::Outliner();
	double size = be_plain_font->Size() * 1.15 * fDeviceScale;
	double width = outliner->TextWidth(fCaption.String(), size);
	PixelRect bounds = _Bounds();
	int left = (int)((bounds.Width() - width) / 2 - size);
	int bottom = (int)(bounds.bottom - size * 2);
	return PixelRect(left, (int)(bottom - size * 2.2),
		(int)(left + width + size * 2) + 1, bottom + 1);
}


void
CanvasView::_DrawCaption(const PixelRect& clip)
{
	PixelRect frame = _CaptionFrame();
	double size = be_plain_font->Size() * 1.15 * fDeviceScale;
	PathFiller path;
	path.AddRect(frame.left, frame.top, frame.right, frame.bottom,
		frame.Height() / 2.0);
	path.Fill(*fFrameRaster, clip, 0xa8101010);
	double ascent, descent, leading;
	TextOutliner* outliner = AirViewWindow::Outliner();
	outliner->GetHeight(size, ascent, descent, leading);
	outliner->AddText(path, fCaption.String(), PointF(frame.left + size,
		(frame.top + frame.bottom + ascent - descent) / 2.0), size);
	path.Fill(*fFrameRaster, clip, 0xffffffff);
}


// #pragma mark - tools


void
CanvasView::SetTool(canvas_tool tool)
{
	if (fTool == tool)
		return;
	CommitText();
	bool margins = fTool == kToolCrop || tool == kToolCrop;
	fTool = tool;
	fSelected = -1;
	if (tool == kToolCrop) {
		fCrop = fSelection.IsEmpty()
			? RectF(0, 0, fDocument->Width(), fDocument->Height())
			: RectF(fSelection.left, fSelection.top, fSelection.right,
				fSelection.bottom);
		fSelection = PixelRect();
		SetCropAspect(fCropAspect);
	} else if (tool != kToolSelection && is_drawing_tool(tool))
		fSelection = PixelRect();
	if (margins && fFit)
		ZoomToFit();
	_UpdateCursor(fMouse);
	_InvalidateContent();
	_Notify(kMsgToolChanged);
	_Notify(kMsgSelectionChanged);
}


void
CanvasView::SetStyle(const AnnotationStyle& style)
{
	fStyle = style;
	if (fTextEditor != NULL) {
		_LayoutText();
		return;
	}
	if (fSelected < 0)
		return;
	fLive = _Annotations();
	if (fSelected >= (int)fLive.size())
		return;
	if (fLive[fSelected]->Style() == style)
		return;
	AnnotationRef changed(fLive[fSelected]->Clone());
	changed->SetStyle(style);
	fLive[fSelected] = changed;
	_CommitAnnotations(B_TRANSLATE("Change style"));
}


std::vector<AnnotationRef>
CanvasView::_Annotations() const
{
	return fEditing ? fLive : fDocument->State().annotations;
}


void
CanvasView::_CommitAnnotations(const char* action)
{
	DocumentState state = fDocument->State();
	state.annotations = fLive;
	fEditing = false;
	fDocument->Change(state, action);
	_InvalidateContent();
	_Notify(kMsgDocumentChanged);
}


void
CanvasView::DeleteSelectedAnnotation()
{
	if (fSelected < 0)
		return;
	fLive = _Annotations();
	if (fSelected < (int)fLive.size())
		fLive.erase(fLive.begin() + fSelected);
	fSelected = -1;
	_CommitAnnotations(B_TRANSLATE("Delete annotation"));
}


// The one on top
int
CanvasView::_AnnotationAt(PointF image) const
{
	const std::vector<AnnotationRef>& annotations
		= fDocument->State().annotations;
	double tolerance = 5 * fDeviceScale / fAt.scale;
	for (int i = (int)annotations.size() - 1; i >= 0; i--) {
		if (annotations[i]->HitTest(image, tolerance))
			return i;
	}
	return -1;
}


int
CanvasView::_NextCounter() const
{
	int count = 1;
	for (const AnnotationRef& annotation : fDocument->State().annotations) {
		if (annotation->Type() == kCounter)
			count++;
	}
	return count;
}


void
CanvasView::SelectAll()
{
	if (!fDocument->HasImage())
		return;
	if (fTool != kToolSelection)
		SetTool(kToolSelection);
	fSelection = PixelRect(0, 0, fDocument->Width(), fDocument->Height());
	_InvalidateOverlays();
	_Notify(kMsgSelectionChanged);
}


void
CanvasView::ClearSelection()
{
	if (fSelection.IsEmpty())
		return;
	fSelection = PixelRect();
	_InvalidateOverlays();
	_Notify(kMsgSelectionChanged);
}


PixelRect
CanvasView::CropArea() const
{
	return PixelRect((int)floor(fCrop.left + 0.5), (int)floor(fCrop.top + 0.5),
		(int)floor(fCrop.right + 0.5), (int)floor(fCrop.bottom + 0.5));
}


void
CanvasView::SetCropAspect(double aspect)
{
	fCropAspect = aspect;
	if (aspect > 0 && fTool == kToolCrop) {
		// the largest that fits into what was chosen
		double width = fCrop.Width();
		double height = fCrop.Height();
		double newWidth = std::min(width, height * aspect);
		double newHeight = newWidth / aspect;
		fCrop.left += (width - newWidth) / 2;
		fCrop.top += (height - newHeight) / 2;
		fCrop.right = fCrop.left + newWidth;
		fCrop.bottom = fCrop.top + newHeight;
	}
	_InvalidateOverlays();
	_Notify(kMsgSelectionChanged);
}


void
CanvasView::SetEffect(const Effect& effect)
{
	bool margins = (effect.type == kEffectPerspective)
		!= (fEffect.type == kEffectPerspective);
	fEffect = effect;
	if (margins && fFit)
		ZoomToFit();
	_UpdateCursor(fMouse);
	_InvalidateContent();
}


// #pragma mark - text


void
CanvasView::_BeginText(PointF where, int existing)
{
	_EndText(true);
	const std::vector<AnnotationRef>& annotations
		= fDocument->State().annotations;
	BString text;
	fTextPosition = where;
	fTextIndex = existing;
	if (existing >= 0 && existing < (int)annotations.size()) {
		const TextAnnotation* annotation
			= dynamic_cast<const TextAnnotation*>(annotations[existing].get());
		if (annotation == NULL)
			return;
		text = annotation->Text().c_str();
		fTextPosition = annotation->Position();
		fStyle = annotation->Style();
	}
	fSelected = -1;
	fTextEditor = new TextEditor(this);
	AddChild(fTextEditor);
	fTextEditor->SetText(text.String());
	_LayoutText();
	fTextEditor->MakeFocus(true);
	fTextEditor->SelectAll();
	_InvalidateContent();
}


void
CanvasView::_LayoutText()
{
	if (fTextEditor == NULL || fTextEditor->Parent() == NULL)
		return;
	double scale = fAt.scale / fDeviceScale;
	BFont font(be_bold_font);
	font.SetSize(std::max(4.0, fStyle.fontSize * scale));
	rgb_color color = make_color((fStyle.color >> 16) & 0xff,
		(fStyle.color >> 8) & 0xff, fStyle.color & 0xff);
	rgb_color background = pixel_luma(fStyle.color) > 128
		? make_color(50, 50, 50) : make_color(255, 255, 255);
	fTextEditor->SetFontAndColor(&font, B_FONT_ALL, &color);
	fTextEditor->SetViewColor(background);
	fTextEditor->SetLowColor(background);

	float width = 0;
	int32 lines = fTextEditor->CountLines();
	for (int32 i = 0; i < lines; i++)
		width = std::max(width, fTextEditor->LineWidth(i));
	width += font.Size() + 4;
	float height = fTextEditor->TextHeight(0, std::max((int32)0, lines - 1));
	font_height metrics;
	font.GetHeight(&metrics);
	height = std::max(height, ceilf(metrics.ascent + metrics.descent
		+ metrics.leading));
	PointF at = _ToOutput(fTextPosition);
	fTextEditor->MoveTo(roundf(at.x / fDeviceScale) - 2,
		roundf(at.y / fDeviceScale));
	fTextEditor->ResizeTo(ceilf(width), ceilf(height));
	fTextEditor->SetTextRect(BRect(0, 0, ceilf(width), ceilf(height)));
	fTextEditor->Invalidate();
}


void
CanvasView::_EndText(bool commit)
{
	if (fTextEditor == NULL)
		return;
	TextEditor* editor = fTextEditor;
	fTextEditor = NULL;
	BString text(editor->Text());
	editor->RemoveSelf();
	delete editor;
	int index = fTextIndex;
	fTextIndex = -1;

	if (commit) {
		AnnotationRef annotation(new TextAnnotation(fStyle, fTextPosition,
			text.String()));
		fLive = fDocument->State().annotations;
		if (index >= 0 && index < (int)fLive.size()) {
			const TextAnnotation* old
				= dynamic_cast<const TextAnnotation*>(fLive[index].get());
			if (!annotation->IsUsable()) {
				fLive.erase(fLive.begin() + index);
				_CommitAnnotations(B_TRANSLATE("Delete text"));
			} else if (old == NULL || old->Text() != text.String()
				|| old->Style().color != fStyle.color
				|| old->Style().fontSize != fStyle.fontSize
				|| old->Style().filled != fStyle.filled) {
				fLive[index] = annotation;
				_CommitAnnotations(B_TRANSLATE("Edit text"));
			}
		} else if (annotation->IsUsable()) {
			fLive.push_back(annotation);
			_CommitAnnotations(name_of(kText));
		}
	}
	MakeFocus(true);
	_InvalidateContent();
}


void
CanvasView::CommitText()
{
	_EndText(true);
}


// #pragma mark - dragging rectangles


/*static*/ int
CanvasView::_HitRect(const RectF& rect, PointF where, double tolerance)
{
	if (!rect.Grown(tolerance).Contains(where))
		return kPartNone;
	int part = 0;
	if (fabs(where.x - rect.left) <= tolerance)
		part |= kPartLeft;
	else if (fabs(where.x - rect.right) <= tolerance)
		part |= kPartRight;
	if (fabs(where.y - rect.top) <= tolerance)
		part |= kPartTop;
	else if (fabs(where.y - rect.bottom) <= tolerance)
		part |= kPartBottom;
	return part != 0 ? part : kPartInside;
}


// The rectangle after its part was dragged, inside of the image, and with
// the wanted shape
/*static*/ RectF
CanvasView::_DragRect(const RectF& start, int part, PointF from, PointF to,
	double aspect, double width, double height)
{
	double dx = to.x - from.x;
	double dy = to.y - from.y;
	RectF rect = start;
	if (part == kPartInside) {
		dx = std::min(width - start.right, std::max(-start.left, dx));
		dy = std::min(height - start.bottom, std::max(-start.top, dy));
		return RectF(start.left + dx, start.top + dy, start.right + dx,
			start.bottom + dy);
	}
	const double least = std::min(1.0, std::min(width, height));
	if ((part & kPartLeft) != 0) {
		rect.left = std::min(rect.right - least, std::max(0.0,
			rect.left + dx));
	}
	if ((part & kPartRight) != 0) {
		rect.right = std::max(rect.left + least, std::min(width,
			rect.right + dx));
	}
	if ((part & kPartTop) != 0) {
		rect.top = std::min(rect.bottom - least, std::max(0.0,
			rect.top + dy));
	}
	if ((part & kPartBottom) != 0) {
		rect.bottom = std::max(rect.top + least, std::min(height,
			rect.bottom + dy));
	}
	if (aspect <= 0)
		return rect;

	// The side that stays is the anchor; the other direction follows.
	bool horizontal = (part & (kPartLeft | kPartRight)) != 0;
	bool vertical = (part & (kPartTop | kPartBottom)) != 0;
	double newWidth = rect.Width();
	double newHeight = rect.Height();
	if (horizontal && (!vertical || newWidth / newHeight > aspect))
		newHeight = newWidth / aspect;
	else
		newWidth = newHeight * aspect;
	double roomX = (part & kPartLeft) != 0 ? rect.right
		: (part & kPartRight) != 0 ? width - rect.left
		: 2 * std::min((rect.left + rect.right) / 2,
			width - (rect.left + rect.right) / 2);
	double roomY = (part & kPartTop) != 0 ? rect.bottom
		: (part & kPartBottom) != 0 ? height - rect.top
		: 2 * std::min((rect.top + rect.bottom) / 2,
			height - (rect.top + rect.bottom) / 2);
	double shrink = std::min(1.0, std::min(roomX / newWidth,
		roomY / newHeight));
	newWidth *= shrink;
	newHeight *= shrink;
	if ((part & kPartLeft) != 0)
		rect.left = rect.right - newWidth;
	else if ((part & kPartRight) != 0)
		rect.right = rect.left + newWidth;
	else {
		double center = (rect.left + rect.right) / 2;
		rect.left = center - newWidth / 2;
		rect.right = center + newWidth / 2;
	}
	if ((part & kPartTop) != 0)
		rect.top = rect.bottom - newHeight;
	else if ((part & kPartBottom) != 0)
		rect.bottom = rect.top + newHeight;
	else {
		double center = (rect.top + rect.bottom) / 2;
		rect.top = center - newHeight / 2;
		rect.bottom = center + newHeight / 2;
	}
	return rect;
}


// #pragma mark - mouse


static BCursorID
cursor_for_part(int part)
{
	switch (part) {
		case kPartLeft:
		case kPartRight:
			return B_CURSOR_ID_RESIZE_EAST_WEST;
		case kPartTop:
		case kPartBottom:
			return B_CURSOR_ID_RESIZE_NORTH_SOUTH;
		case kPartLeft | kPartTop:
		case kPartRight | kPartBottom:
			return B_CURSOR_ID_RESIZE_NORTH_WEST_SOUTH_EAST;
		case kPartRight | kPartTop:
		case kPartLeft | kPartBottom:
			return B_CURSOR_ID_RESIZE_NORTH_EAST_SOUTH_WEST;
		case kPartInside:
			return B_CURSOR_ID_MOVE;
	}
	return B_CURSOR_ID_SYSTEM_DEFAULT;
}


void
CanvasView::_UpdateCursor(BPoint where)
{
	BCursorID id = B_CURSOR_ID_SYSTEM_DEFAULT;
	PointF image = _ToImage(where);
	double tolerance = 7 * fDeviceScale / fAt.scale;
	if (!fDocument->HasImage())
		id = B_CURSOR_ID_SYSTEM_DEFAULT;
	else if (fDragMode == kDragPan)
		id = B_CURSOR_ID_GRABBING;
	else if (fEffect.IsDistortion())
		id = B_CURSOR_ID_CROSS_HAIR;
	else if (fTool == kToolCrop)
		id = cursor_for_part(_HitRect(fCrop, image, tolerance));
	else if (fTool == kToolSelection) {
		int part = fSelection.IsEmpty() ? kPartNone
			: _HitRect(RectF(fSelection.left, fSelection.top,
				fSelection.right, fSelection.bottom), image, tolerance);
		id = part == kPartNone ? B_CURSOR_ID_CROSS_HAIR
			: part == kPartInside ? B_CURSOR_ID_GRAB : cursor_for_part(part);
	} else if (fTool == kToolText)
		id = B_CURSOR_ID_I_BEAM;
	else if (is_drawing_tool(fTool))
		id = B_CURSOR_ID_CROSS_HAIR;
	else if (_AnnotationAt(image) >= 0)
		id = B_CURSOR_ID_MOVE;
	else if (fDocument->Width() * fAt.scale > _Bounds().Width()
		|| fDocument->Height() * fAt.scale > _Bounds().Height())
		id = B_CURSOR_ID_GRAB;
	BCursor cursor(id);
	SetViewCursor(&cursor);
}


void
CanvasView::_SetDragMode(drag_mode mode, BPoint where)
{
	fDragMode = mode;
	fDragMoved = false;
	fDragStart = where;
	fDragStartImage = fLastImage = _ToImage(where);
	fDragPosition = fTo;
	if (mode != kDragNone) {
		uint32 options = B_LOCK_WINDOW_FOCUS;
		if (mode != kDragCreate && mode != kDragPush)
			options |= B_NO_POINTER_HISTORY;
		SetMouseEventMask(B_POINTER_EVENTS, options);
	}
	_UpdateCursor(where);
}


void
CanvasView::MouseDown(BPoint where)
{
	int32 buttons = B_PRIMARY_MOUSE_BUTTON;
	int32 clicks = 1;
	BMessage* message = Window()->CurrentMessage();
	if (message != NULL) {
		buttons = message->GetInt32("buttons", buttons);
		clicks = message->GetInt32("clicks", clicks);
	}
	if (fTextEditor != NULL) {
		// a click beside it ends writing
		_EndText(true);
		return;
	}
	MakeFocus(true);
	if (!fDocument->HasImage()) {
		if (buttons == B_SECONDARY_MOUSE_BUTTON)
			_ShowContextMenu(where);
		return;
	}
	if (fAnimationStart != 0)
		_MoveTo(fTo, false);

	PointF image = _ToImage(where);
	double tolerance = 7 * fDeviceScale / fAt.scale;

	if ((buttons & B_TERTIARY_MOUSE_BUTTON) != 0) {
		_SetDragMode(kDragPan, where);
		return;
	}
	if ((buttons & B_SECONDARY_MOUSE_BUTTON) != 0) {
		if (fTool == kToolPointer) {
			fSelected = _AnnotationAt(image);
			_InvalidateOverlays();
			_Notify(kMsgToolChanged);
		}
		_ShowContextMenu(where);
		return;
	}

	if (fEffect.IsDistortion()) {
		Distortion& distortion = fEffect.distortion;
		switch (fEffect.type) {
			case kEffectPush:
				_SetDragMode(kDragPush, where);
				return;
			case kEffectPerspective:
			{
				double nearest = 1e9;
				for (int i = 0; i < 4; i++) {
					double distance = hypot(distortion.corners[i][0] - image.x,
						distortion.corners[i][1] - image.y);
					if (distance < nearest) {
						nearest = distance;
						fDragPart = i;
					}
				}
				_SetDragMode(nearest < 30 * fDeviceScale / fAt.scale
					? kDragEffectCorner : kDragPan, where);
				return;
			}
			case kEffectBulge:
			case kEffectSwirl:
			case kEffectRipple:
				_SetDragMode(kDragEffectCenter, where);
				distortion.centerX = image.x;
				distortion.centerY = image.y;
				_InvalidateContent();
				return;
			default:
				_SetDragMode(kDragPan, where);
				return;
		}
	}

	if (fTool == kToolCrop) {
		fDragPart = _HitRect(fCrop, image, tolerance);
		fDragRect = fCrop;
		_SetDragMode(fDragPart != kPartNone ? kDragCrop : kDragPan, where);
		return;
	}

	bool command = (modifiers() & (B_COMMAND_KEY | B_CONTROL_KEY)) != 0;
	if (fTool == kToolSelection || (fTool == kToolPointer && command)) {
		if (!fSelection.IsEmpty()) {
			fDragRect = RectF(fSelection.left, fSelection.top,
				fSelection.right, fSelection.bottom);
			fDragPart = _HitRect(fDragRect, image, tolerance);
			if (fDragPart == kPartInside) {
				// out of the window, to somewhere else
				Window()->PostMessage(kMsgDragSelection);
				return;
			}
			if (fDragPart != kPartNone) {
				_SetDragMode(kDragSelectionEdge, where);
				return;
			}
		}
		if (fTool == kToolPointer)
			SetTool(kToolSelection);
		_SetDragMode(kDragSelect, where);
		fSelection = PixelRect();
		_InvalidateOverlays();
		_Notify(kMsgSelectionChanged);
		return;
	}

	// Handles of what is selected come first, whatever the tool.
	if (fSelected >= 0) {
		const AnnotationRef& annotation
			= fDocument->State().annotations[fSelected];
		for (int i = 0; i < annotation->CountHandles(); i++) {
			PointF handle = annotation->HandleAt(i);
			if (fabs(handle.x - image.x) <= tolerance
				&& fabs(handle.y - image.y) <= tolerance) {
				fDragPart = i;
				fDragOriginal = annotation;
				_SetDragMode(kDragHandle, where);
				return;
			}
		}
	}

	if (is_drawing_tool(fTool)) {
		if (fTool == kToolText) {
			int index = _AnnotationAt(image);
			if (index >= 0 && fDocument->State().annotations[index]->Type()
					!= kText)
				index = -1;
			PointF at = image;
			at.y -= fStyle.fontSize * 0.6;
			_BeginText(at, index);
			return;
		}
		annotation_type type = annotation_for(fTool);
		AnnotationRef annotation;
		if (type == kCounter) {
			annotation.reset(new CounterAnnotation(fStyle, image,
				_NextCounter()));
		} else {
			annotation.reset(Annotation::Create(type, fStyle));
			annotation->SetEndPoints(image, image);
			annotation->AddPoint(image);
		}
		fLive = fDocument->State().annotations;
		fLive.push_back(annotation);
		fEditing = true;
		fSelected = -1;
		_SetDragMode(kDragCreate, where);
		_InvalidateContent();
		return;
	}

	int hit = _AnnotationAt(image);
	if (hit != fSelected) {
		fSelected = hit;
		if (hit >= 0)
			fStyle = fDocument->State().annotations[hit]->Style();
		_InvalidateOverlays();
		_Notify(kMsgToolChanged);
	}
	if (hit >= 0) {
		fDragOriginal = fDocument->State().annotations[hit];
		if (clicks == 2 && fDragOriginal->Type() == kText) {
			_BeginText(image, hit);
			return;
		}
		_SetDragMode(kDragAnnotation, where);
		return;
	}
	if (clicks >= 2 && clicks % 2 == 0) {
		_Notify(kMsgFullScreen);
		return;
	}
	_SetDragMode(kDragPan, where);
}


void
CanvasView::MouseMoved(BPoint where, uint32 transit,
	const BMessage* dragMessage)
{
	fMouse = where;
	fMouseInside = transit != B_EXITED_VIEW && transit != B_OUTSIDE_VIEW;
	fLastMouseMove = system_time();
	if (fEffect.type == kEffectPush)
		_InvalidateOverlays();
	if (fDragMode == kDragNone) {
		if (transit != B_EXITED_VIEW && dragMessage == NULL)
			_UpdateCursor(where);
		if (fFullScreen) {
			BMessage message(kMsgShowToolBarIfHidden);
			message.AddBool("show", ConvertToScreen(where).y
				<= Window()->Frame().top + 15);
			Window()->PostMessage(&message);
		}
		return;
	}

	PointF image = _ToImage(where);
	if (!fDragMoved) {
		// a click with an unsteady hand is still a click
		if (fDragMode != kDragPush && fabs(where.x - fDragStart.x) < 3
			&& fabs(where.y - fDragStart.y) < 3)
			return;
		fDragMoved = true;
	}
	const bool shift = (modifiers() & B_SHIFT_KEY) != 0;
	const double width = fDocument->Width();
	const double height = fDocument->Height();

	switch (fDragMode) {
		case kDragPan:
		{
			Position position = fDragPosition;
			position.x += (where.x - fDragStart.x) * fDeviceScale;
			position.y += (where.y - fDragStart.y) * fDeviceScale;
			position = _Constrained(position);
			if (position.x != fTo.x || position.y != fTo.y)
				_MoveTo(position, false);
			break;
		}

		case kDragSelect:
		{
			PointF start(floor(fDragStartImage.x), floor(fDragStartImage.y));
			PointF end(floor(image.x) + (image.x >= start.x ? 1 : 0),
				floor(image.y) + (image.y >= start.y ? 1 : 0));
			if (shift) {
				double size = std::max(fabs(end.x - start.x),
					fabs(end.y - start.y));
				end.x = start.x + (end.x < start.x ? -size : size);
				end.y = start.y + (end.y < start.y ? -size : size);
			}
			RectF rect(start, end);
			fSelection = PixelRect((int)rect.left, (int)rect.top,
				(int)rect.right, (int)rect.bottom).Intersect(
					PixelRect(0, 0, (int)width, (int)height));
			_InvalidateOverlays();
			_Notify(kMsgSelectionChanged);
			break;
		}

		case kDragSelectionEdge:
		{
			RectF rect = _DragRect(fDragRect, fDragPart, fDragStartImage,
				image, 0, width, height);
			fSelection = PixelRect((int)floor(rect.left + 0.5),
				(int)floor(rect.top + 0.5), (int)floor(rect.right + 0.5),
				(int)floor(rect.bottom + 0.5));
			_InvalidateOverlays();
			_Notify(kMsgSelectionChanged);
			break;
		}

		case kDragCrop:
			fCrop = _DragRect(fDragRect, fDragPart, fDragStartImage, image,
				fCropAspect, width, height);
			_InvalidateOverlays();
			_Notify(kMsgSelectionChanged);
			break;

		case kDragCreate:
		{
			Annotation* annotation = fLive.back().get();
			if (annotation->Type() == kCounter) {
				annotation->MoveBy(image.x - fLastImage.x,
					image.y - fLastImage.y);
			} else {
				PointF end = image;
				if (shift && (annotation->Type() == kArrow
						|| annotation->Type() == kLine)) {
					// in steps of 45°
					double dx = end.x - fDragStartImage.x;
					double dy = end.y - fDragStartImage.y;
					double length = hypot(dx, dy);
					double angle = floor(atan2(dy, dx) / M_PI_4 + 0.5)
						* M_PI_4;
					end.x = fDragStartImage.x + cos(angle) * length;
					end.y = fDragStartImage.y + sin(angle) * length;
				} else if (shift) {
					double size = std::max(fabs(end.x - fDragStartImage.x),
						fabs(end.y - fDragStartImage.y));
					end.x = fDragStartImage.x
						+ (end.x < fDragStartImage.x ? -size : size);
					end.y = fDragStartImage.y
						+ (end.y < fDragStartImage.y ? -size : size);
				}
				annotation->SetEndPoints(fDragStartImage, end);
				annotation->AddPoint(image);
			}
			_InvalidateContent();
			break;
		}

		case kDragAnnotation:
		case kDragHandle:
		{
			AnnotationRef changed(fDragOriginal->Clone());
			if (fDragMode == kDragHandle)
				changed->MoveHandleTo(fDragPart, image);
			else {
				changed->MoveBy(image.x - fDragStartImage.x,
					image.y - fDragStartImage.y);
			}
			fLive = fDocument->State().annotations;
			fLive[fSelected] = changed;
			fEditing = true;
			_InvalidateContent();
			break;
		}

		case kDragEffectCenter:
			fEffect.distortion.centerX = image.x;
			fEffect.distortion.centerY = image.y;
			_InvalidateContent();
			break;

		case kDragEffectCorner:
			fEffect.distortion.corners[fDragPart][0] = std::min(width,
				std::max(0.0, image.x));
			fEffect.distortion.corners[fDragPart][1] = std::min(height,
				std::max(0.0, image.y));
			fEffect.distortion.Prepare();
			_InvalidateContent();
			_Notify(kMsgDocumentChanged);
			break;

		case kDragPush:
			fEffect.distortion.mesh->Push(fLastImage.x, fLastImage.y,
				image.x - fLastImage.x, image.y - fLastImage.y,
				fEffect.distortion.radius);
			_InvalidateContent();
			_Notify(kMsgDocumentChanged);
			break;

		default:
			break;
	}
	fLastImage = image;
}


void
CanvasView::MouseUp(BPoint where)
{
	drag_mode mode = fDragMode;
	fDragMode = kDragNone;
	switch (mode) {
		case kDragCreate:
		{
			AnnotationRef annotation = fLive.back();
			if (annotation->IsUsable()) {
				if (annotation->Type() != kPen
					&& annotation->Type() != kHighlighter)
					fSelected = (int)fLive.size() - 1;
				_CommitAnnotations(name_of(annotation->Type()));
				_Notify(kMsgToolChanged);
			} else {
				fEditing = false;
				_InvalidateContent();
			}
			break;
		}

		case kDragAnnotation:
		case kDragHandle:
			if (fEditing) {
				fStyle = fLive[fSelected]->Style();
				_CommitAnnotations(mode == kDragHandle
					? B_TRANSLATE("Resize annotation")
					: B_TRANSLATE("Move annotation"));
				_Notify(kMsgToolChanged);
			}
			break;

		default:
			break;
	}
	fDragOriginal.reset();
	_UpdateCursor(where);
}


void
CanvasView::_ShowContextMenu(BPoint where)
{
	AirViewWindow* window = dynamic_cast<AirViewWindow*>(Window());
	if (window != NULL)
		window->ShowContextMenu(ConvertToScreen(where));
}


void
CanvasView::_WheelChanged(BMessage* message)
{
	float x = message->GetFloat("be:wheel_delta_x", 0);
	float y = message->GetFloat("be:wheel_delta_y", 0);
	float pixelsX = 0;
	float pixelsY = 0;
	bool pixels = message->FindFloat("be:wheel_pixel_delta_x", &pixelsX)
		== B_OK;
	pixels |= message->FindFloat("be:wheel_pixel_delta_y", &pixelsY) == B_OK;
	uint32 keys = modifiers();
	bool zoomKey = (keys & (B_COMMAND_KEY | B_CONTROL_KEY)) != 0;

	// Two fingers move the picture, a wheel zooms: there is no other way to
	// zoom with a mouse, and dragging moves already.
	bool zoom = pixels ? zoomKey : (keys & B_SHIFT_KEY) == 0
		&& (keys & B_CONTROL_KEY) == 0;
	if (zoom) {
		double amount = pixels ? pixelsY / 120 : y;
		if (amount == 0)
			return;
		double scale = fTo.scale * pow(1.25, -amount);
		Position position = _ZoomedAt(scale, _FromView(fMouse));
		if (position.scale == fTo.scale)
			return;
		fFit = false;
		_MoveTo(position, !pixels);
		return;
	}
	if (pixels) {
		_ScrollBy(pixelsX * fDeviceScale, pixelsY * fDeviceScale);
		return;
	}
	if ((keys & B_SHIFT_KEY) != 0 && x == 0)
		std::swap(x, y);
	_ScrollBy(x * 60 * fDeviceScale, y * 60 * fDeviceScale);
}


// #pragma mark - keyboard and messages


void
CanvasView::KeyDown(const char* bytes, int32 numBytes)
{
	if (numBytes != 1) {
		BView::KeyDown(bytes, numBytes);
		return;
	}
	const bool shift = (modifiers() & B_SHIFT_KEY) != 0;
	const double step = 40 * fDeviceScale;
	double dx = 0;
	double dy = 0;
	switch (bytes[0]) {
		case B_LEFT_ARROW:
			dx = -1;
			break;
		case B_RIGHT_ARROW:
			dx = 1;
			break;
		case B_UP_ARROW:
			dy = -1;
			break;
		case B_DOWN_ARROW:
			dy = 1;
			break;
	}
	if (dx != 0 || dy != 0) {
		if (fSelected >= 0) {
			// moves what is selected by a pixel, or by ten
			fLive = _Annotations();
			AnnotationRef moved(fLive[fSelected]->Clone());
			moved->MoveBy(dx * (shift ? 10 : 1), dy * (shift ? 10 : 1));
			fLive[fSelected] = moved;
			_CommitAnnotations(B_TRANSLATE("Move annotation"));
		} else if (shift)
			_ScrollBy(dx * step, dy * step);
		else
			_Notify(dx + dy > 0 ? kMsgNextFile : kMsgPreviousFile);
		return;
	}

	switch (bytes[0]) {
		case B_PAGE_UP:
			_ScrollBy(0, -_Bounds().Height() * 0.9);
			break;
		case B_PAGE_DOWN:
			_ScrollBy(0, _Bounds().Height() * 0.9);
			break;
		case B_BACKSPACE:
			if (fSelected >= 0)
				DeleteSelectedAnnotation();
			else
				_Notify(kMsgPreviousFile);
			break;
		case B_DELETE:
			if (fSelected >= 0)
				DeleteSelectedAnnotation();
			else if (HasSelection())
				ClearSelection();
			else
				_Notify(kMsgMoveToTrash);
			break;
		case B_SPACE:
			_Notify(kMsgSlideShow);
			break;
		case B_ENTER:
			if (fTool == kToolCrop)
				_Notify(kMsgApplyCrop);
			else if (fEffect.type != kEffectNone)
				_Notify(kMsgApplyEffect);
			else
				BView::KeyDown(bytes, numBytes);
			break;
		case B_ESCAPE:
			if (fDragMode == kDragCreate || fDragMode == kDragAnnotation
				|| fDragMode == kDragHandle) {
				fDragMode = kDragNone;
				fEditing = false;
				_InvalidateContent();
			} else if (fTool == kToolCrop)
				_Notify(kMsgCancelCrop);
			else if (fEffect.type != kEffectNone)
				_Notify(kMsgCancelEffect);
			else if (fSelected >= 0) {
				fSelected = -1;
				_InvalidateOverlays();
				_Notify(kMsgToolChanged);
			} else if (HasSelection())
				ClearSelection();
			else if (fTool != kToolPointer)
				SetTool(kToolPointer);
			else
				_Notify(kMsgLeaveFullScreen);
			break;
		case '0':
			ZoomToFit();
			break;
		case '1':
			SetScale(1);
			break;
		case '+':
		case '=':
			ZoomIn();
			break;
		case '-':
			ZoomOut();
			break;
		case '[':
			_Notify(kMsgRotateLeft);
			break;
		case ']':
			_Notify(kMsgRotateRight);
			break;
		default:
			BView::KeyDown(bytes, numBytes);
	}
}


void
CanvasView::_Notify(uint32 what)
{
	if (Window() != NULL)
		Window()->PostMessage(what);
}


void
CanvasView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgRender:
			_Render();
			break;

		case kMsgAnimate:
		{
			if (fAnimationStart != 0) {
				double part = (double)(system_time() - fAnimationStart)
					/ kZoomTime;
				if (part >= 1) {
					fAt = fTo;
					_StopAnimation();
				} else {
					// fast first, and gently into place
					double eased = 1 - pow(1 - part, 3);
					double ratio = fTo.scale / fFrom.scale;
					fAt.scale = fFrom.scale * pow(ratio, eased);
					double way = (fAt.scale - fFrom.scale)
						/ (fTo.scale - fFrom.scale);
					fAt.x = fFrom.x + (fTo.x - fFrom.x) * way;
					fAt.y = fFrom.y + (fTo.y - fFrom.y) * way;
				}
				_LayoutText();
				fContentDirty = true;
			} else if (fFadeFrom == NULL)
				_StopAnimation();
			_Render();
			if (fFadeFrom != NULL) {
				PixelRect all = _Bounds();
				_Compose(all);
				_Push(all);
			}
			break;
		}

		case kMsgRenderFine:
			if (!_CanBeFiner())
				break;
			if (fAnimationRunner != NULL || fDragMode != kDragNone
				|| !Looper()->MessageQueue()->IsEmpty()) {
				_ScheduleFine();
				break;
			}
			_RenderContent(true);
			_Compose(_Bounds());
			_Push(_Bounds());
			break;

		case kMsgSetTool:
			// from the text editor, which can't delete itself
			_EndText(!message->GetBool("cancel text", true));
			break;

		case B_MOUSE_WHEEL_CHANGED:
			if (fDocument->HasImage())
				_WheelChanged(message);
			break;

		case B_COLORS_UPDATED:
			BView::MessageReceived(message);
			_InvalidateContent();
			break;

		case B_COPY_TARGET:
			// somebody took what was dragged out of the window
			Window()->PostMessage(message);
			break;

		default:
			BView::MessageReceived(message);
	}
}
