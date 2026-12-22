/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef CANVAS_VIEW_H
#define CANVAS_VIEW_H


#include <Cursor.h>
#include <ScrollBar.h>
#include <String.h>
#include <View.h>

#include "Document.h"
#include "Effect.h"
#include "Render.h"


class BBitmap;
class BMessageRunner;
class BTextView;


enum canvas_tool {
	kToolPointer = 0,	// moves the image, and picks what is drawn on it
	kToolSelection,
	kToolCrop,
	kToolArrow,			// from here on in the order of annotation_type
	kToolLine,
	kToolRectangle,
	kToolEllipse,
	kToolPen,
	kToolHighlighter,
	kToolText,
	kToolCounter,
	kToolObscure
};


// Shows the image, and is where it is edited. What is seen is put together in
// a bitmap with the pixels of the screen, and pushed as a finished frame: the
// window never shows a half drawn one.
class CanvasView : public BView {
public:
								CanvasView(Document* document);
	virtual						~CanvasView();

			void				SetScrollBars(BScrollBar* horizontal,
									BScrollBar* vertical);

	// what is shown
			void				ImageReplaced(bool isNew,
									double growth = 1);
									// how much larger than before the same
									// picture is now
									// the document has another image; a new
									// one is shown whole, any other stays
									// where it is
			void				ContentChanged();
									// adjustments or annotations changed
			void				SetCaption(const char* text);
			void				SetTranslucent(bool translucent);
			void				SetFullScreen(bool fullScreen);
			void				SetSmooth(bool smooth);
			void				SetEnlargeToFit(bool enlarge);
			void				SetFadeImages(bool fade)
									{ fFadeImages = fade; }

	// zooming; the scale is in screen pixels per image pixel
			double				Scale() const { return fTo.scale; }
			bool				IsFit() const { return fFit; }
			void				ZoomIn();
			void				ZoomOut();
			void				ZoomToFit(bool animate = true);
			void				SetScale(double scale);
			void				ScrollToValue(orientation which, float value);
			BSize				PreferredSizeForImage(BSize limit) const;

	// tools
			canvas_tool			Tool() const { return fTool; }
			void				SetTool(canvas_tool tool);
			const AnnotationStyle& Style() const { return fStyle; }
			void				SetStyle(const AnnotationStyle& style);
									// also of what is selected
			bool				HasSelectedAnnotation() const
									{ return fSelected >= 0; }
			void				DeleteSelectedAnnotation();
			void				CommitText();

			bool				HasSelection() const
									{ return !fSelection.IsEmpty(); }
			PixelRect			Selection() const { return fSelection; }
			void				SelectAll();
			void				ClearSelection();

			PixelRect			CropArea() const;
			void				SetCropAspect(double aspect);
									// width / height, 0 for any

			void				SetEffect(const Effect& effect);
			const Effect&		CurrentEffect() const { return fEffect; }

			PixelRect			MeasureVisible() const;

protected:
	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);
	virtual	void				Draw(BRect updateRect);
	virtual	void				FrameResized(float width, float height);
	virtual	void				KeyDown(const char* bytes, int32 numBytes);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* dragMessage);
	virtual	void				MouseUp(BPoint where);
	virtual	BSize				MinSize();
	virtual	BSize				MaxSize();
	virtual	BSize				PreferredSize();

private:
	class TextEditor;
	friend class TextEditor;

	struct Position {
		double	scale;
		double	x;
		double	y;
			// of the left top corner of the image, in screen pixels
	};

	enum drag_mode {
		kDragNone = 0,
		kDragPan,
		kDragSelect,
		kDragSelectionEdge,
		kDragCreate,
		kDragAnnotation,
		kDragHandle,
		kDragCrop,
		kDragEffectCenter,
		kDragEffectCorner,
		kDragPush
	};

			// geometry
			Viewport			_View() const;
			PointF				_ToOutput(PointF image) const;
			PointF				_ToImage(BPoint view) const;
			PointF				_FromView(BPoint view) const;
			PixelRect			_Bounds() const;
			bool				_UpdateSize();
			double				_FitScale() const;
			Position			_FitPosition() const;
			Position			_Constrained(Position position) const;
			Position			_ZoomedAt(double scale, PointF anchor) const;
			void				_MoveTo(const Position& position,
									bool animate);
			void				_ScrollBy(double dx, double dy);
			void				_ViewChanged();
			void				_UpdateScrollBars();
			void				_StopAnimation();

			// drawing
			void				_InvalidateContent();
			void				_InvalidateOverlays();
			void				_Render();
			void				_RenderContent(bool fine);
			bool				_CanBeFiner() const;
			void				_ScheduleFine();
			void				_Compose(const PixelRect& dirty);
			void				_Push(const PixelRect& dirty);
			PixelRect			_OverlayBounds() const;
			void				_DrawOverlays(const PixelRect& clip);
			void				_DrawHandle(PathFiller& path, PointF where,
									const PixelRect& clip, bool round);
			void				_DrawCaption(const PixelRect& clip);
			PixelRect			_CaptionFrame() const;

			// editing
			std::vector<AnnotationRef> _Annotations() const;
			void				_CommitAnnotations(const char* action);
			int					_AnnotationAt(PointF image) const;
			int					_NextCounter() const;
			void				_BeginText(PointF where, int existing);
			void				_EndText(bool commit);
			void				_LayoutText();
			void				_Notify(uint32 what);
			void				_UpdateCursor(BPoint where);
			void				_SetDragMode(drag_mode mode, BPoint where);
			void				_WheelChanged(BMessage* message);
			void				_ShowContextMenu(BPoint where);

	static	int					_HitRect(const RectF& rect, PointF where,
									double tolerance);
	static	RectF				_DragRect(const RectF& start, int part,
									PointF from, PointF to, double aspect,
									double width, double height);

			Document*			fDocument;
			BScrollBar*			fHorizontalBar;
			BScrollBar*			fVerticalBar;
			bool				fUpdatingBars;

			double				fDeviceScale;
			Position			fAt;
				// what is shown; on the way from fFrom to fTo
			Position			fFrom;
			Position			fTo;
			bool				fFit;
			bool				fEnlarge;
			bool				fSmooth;
			bool				fTranslucent;
			bool				fFullScreen;
			BString				fCaption;

			BBitmap*			fFrame;
			MutableRasterRef	fFrameRaster;
			MutableRasterRef	fContent;
			MutableRasterRef	fFadeFrom;
			bool				fFadeImages;
			bigtime_t			fFadeStart;
			bool				fContentDirty;
			bool				fContentFine;
			PixelRect			fDrawnOverlays;
			bool				fRenderPending;
			bigtime_t			fAnimationStart;
			BMessageRunner*		fAnimationRunner;
			BMessageRunner*		fFineRunner;

			canvas_tool			fTool;
			AnnotationStyle		fStyle;
			PixelRect			fSelection;
			RectF				fCrop;
			double				fCropAspect;
			Effect				fEffect;

			bool				fEditing;
				// fLive is shown instead of the document's annotations
			std::vector<AnnotationRef> fLive;
			int					fSelected;
			TextEditor*			fTextEditor;
			PointF				fTextPosition;
			int					fTextIndex;

			drag_mode			fDragMode;
			bool				fDragMoved;
			int					fDragPart;
			BPoint				fDragStart;
			PointF				fDragStartImage;
			PointF				fLastImage;
			Position			fDragPosition;
			RectF				fDragRect;
			AnnotationRef		fDragOriginal;
			BPoint				fMouse;
			bool				fMouseInside;
			bigtime_t			fLastMouseMove;
};


class CanvasScrollBar : public BScrollBar {
public:
								CanvasScrollBar(orientation which,
									CanvasView* canvas);

	virtual	void				ValueChanged(float value);

private:
			CanvasView*			fCanvas;
};


#endif	// CANVAS_VIEW_H
