/*
 * Copyright 2003-2015, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Adrian Oanca <adioanca@cotty.iren.ro>
 *		Axel Dörfler, axeld@pinc-software.de
 */
#ifndef VIEW_PRIVATE_H
#define VIEW_PRIVATE_H


#include <Font.h>
#include <InterfaceDefs.h>
#include <Point.h>
#include <Rect.h>
#include <Region.h>
#include <ServerProtocolStructs.h>
#include <View.h>


const static uint32 kDeleteReplicant = 'JAHA';

const static uint32 kWorkspacesViewFlag = 0x40000000UL;
	// was/is _B_RESERVED1_ in View.h

enum {
	B_VIEW_FONT_BIT				= 0x00000001,
	B_VIEW_HIGH_COLOR_BIT		= 0x00000002,
	B_VIEW_DRAWING_MODE_BIT		= 0x00000004,
	B_VIEW_CLIP_REGION_BIT		= 0x00000008,
	B_VIEW_LINE_MODES_BIT		= 0x00000010,
	B_VIEW_BLENDING_BIT			= 0x00000020,
	B_VIEW_SCALE_BIT			= 0x00000040,
	B_VIEW_FONT_ALIASING_BIT	= 0x00000080,
	B_VIEW_FRAME_BIT			= 0x00000100,
	B_VIEW_ORIGIN_BIT			= 0x00000200,
	B_VIEW_PEN_SIZE_BIT			= 0x00000400,
	B_VIEW_PEN_LOCATION_BIT		= 0x00000800,
	B_VIEW_LOW_COLOR_BIT		= 0x00008000,
	B_VIEW_VIEW_COLOR_BIT		= 0x00010000,
	B_VIEW_PATTERN_BIT			= 0x00020000,
	B_VIEW_TRANSFORM_BIT		= 0x00040000,
	B_VIEW_FILL_RULE_BIT		= 0x00080000,
	B_VIEW_WHICH_VIEW_COLOR_BIT	= 0x00100000,
	B_VIEW_WHICH_LOW_COLOR_BIT	= 0x00200000,
	B_VIEW_WHICH_HIGH_COLOR_BIT	= 0x00400000,
	B_VIEW_PARENT_COMPOSITE_BIT	= 0x00800000,

	B_VIEW_ALL_BITS				= 0x00ffffff,

	// these used for archiving only
	B_VIEW_RESIZE_BIT			= 0x00001000,
	B_VIEW_FLAGS_BIT			= 0x00002000,
	B_VIEW_EVENT_MASK_BIT		= 0x00004000
};


struct ViewLineArrayInfo;


class BView::Private {
public:
								Private(BView* view)
									:
									fView(view)
								{
								}

			int16				ShowLevel()
									{ return fView->fShowLevel; }

			// defined in View.cpp
			bool				WillLayout();
			bool				MinMaxValid();

			BLayoutItem*		LayoutItemAt(int32 index);
			int32				CountLayoutItems();
			void				RegisterLayoutItem(BLayoutItem* item);
			void				DeregisterLayoutItem(BLayoutItem* item);

			// The view has B_PULSE_NEEDED set, but its Pulse() has nothing to
			// do for now: the window does without pulses, if no other view
			// needs them. Defined in View.cpp
			void				SetPulseIdle(bool idle);
			// Changes the rate of the window's pulses, but does not start any,
			// as BWindow::SetPulseRate() does. Defined in View.cpp
			void				ChangePulseRate(bigtime_t rate);

			bool				RemoveSelf()
									{ return fView->_RemoveSelf(); }

			// GetMouse() that says whether the app_server answered: when it
			// did not (it is gone or restarting), location and buttons are
			// 0, which is no mouse state to act on
			status_t			GetMouse(BPoint* location, uint32* buttons,
									bool checkMessageQueue = true)
									{ return fView->_GetMouse(location, buttons,
										checkMessageQueue); }

			// The lines of a frame's rings, nested from frame inwards, see
			// ViewFrameLineArrayInfo; defined in View.cpp
			void				StrokeFrameLineArray(BRect frame,
									int32 rings, uint32 borders,
									uint32 uniformRings, uint32 flags,
									const ViewLineArrayInfo* lines,
									int32 count);

			// Shows the view bitmap at each of the destinations, drawn only
			// within the clipping rectangle that goes with it (in view
			// coordinates); the view color fills what none of them covers.
			// Defined in View.cpp
			status_t			SetViewBitmapPlacements(const BBitmap* bitmap,
									BRect source, const BRect* destinations,
									const BRect* clips, int32 count,
									uint32 options);

			// Sends a view bitmap by its server token, and keeps it in the
			// view's state on success (-1 clears it); defined in View.cpp
			status_t			SendViewBitmap(int32 token, BRect source,
									BRect destination, uint32 followFlags,
									uint32 options);
			status_t			SendViewBitmapPlacements(int32 token,
									BRect source, const BRect* destinations,
									const BRect* clips, int32 count,
									uint32 options);

			// After the window was created anew in a restarted app_server:
			// sets the view bitmaps of this view and its children again,
			// with their bitmaps' new tokens. Defined in View.cpp
			void				ReconnectViewBitmaps();
			// The app_server deleted this view and its children, and their
			// view bitmaps with them. Defined in View.cpp
			void				ForgetViewBitmaps();

private:
			BView* fView;
};


namespace BPrivate {


class PortLink;


enum system_font_source {
	kNoSystemFont = 0,
	kPlainSystemFont,
	kBoldSystemFont,
	kFixedSystemFont,
	kMenuSystemFont
};


class ViewState {
	public:
		ViewState();
		~ViewState();

		inline bool IsValid(uint32 bit) const;
		inline bool IsAllValid() const;

		void UpdateServerFontState(BPrivate::PortLink &link);
		void UpdateServerState(BPrivate::PortLink &link);

		void UpdateFrom(BPrivate::PortLink &link);

		void SetViewBitmap(int32 token, BRect source, BRect destination,
			uint32 followFlags, uint32 options);
		bool SetViewBitmapPlacements(int32 token, BRect source,
			const BRect* destinations, const BRect* clips, int32 count,
			uint32 options);

	public:
		BPoint				pen_location;
		float				pen_size;

		rgb_color			high_color;
		rgb_color			low_color;

		// This one is not affected by pop state/push state
		rgb_color			view_color;
		color_which			which_view_color;
		float				which_view_color_tint;

		// these are cached values
		color_which			which_low_color;
		float				which_low_color_tint;

		color_which			which_high_color;
		float				which_high_color_tint;

		::pattern			pattern;

		::drawing_mode		drawing_mode;
		// The user clipping of the base state (outside of PushState()), as
		// ConstrainClippingRegion() set it or the app_server told it, sent
		// along when the view is created in the app_server.
		BRegion				clipping_region;
		bool				clipping_region_used;
		// PushState() calls not popped yet
		int32				push_depth;

		// transformation
		BPoint				origin;
		float				scale;
		BAffineTransform	transform;

		// composite transformation stack
		BPoint				parent_composite_origin;
		float				parent_composite_scale;
		BAffineTransform	parent_composite_transform;

		// line modes
		join_mode			line_join;
		cap_mode			line_cap;
		float				miter_limit;

		// fill rule
		int32				fill_rule;

		// alpha blending
		source_alpha		alpha_source_mode;
		alpha_function		alpha_function_mode;

		// fonts
		BFont				font;
		uint16				font_flags;
		uint8				font_family_source;
		uint8				font_size_source;
			// which system font these follow, one of system_font_source
		bool				font_own_face;
		bool				font_aliasing;
			// font aliasing. Used for printing only!

		// flags used for synchronization with app_server
		uint32				valid_flags;
		// flags used for archiving
		uint32				archiving_flags;

		// maintain our own rect as seen from the app while printing
		BRect				print_rect;

		// The view bitmap as last set (token -1: none), so that a window
		// created anew in a restarted app_server can show it again.
		int32				view_bitmap_token;
		BRect				view_bitmap_source;
		BRect				view_bitmap_destination;
		uint32				view_bitmap_follow_flags;
		uint32				view_bitmap_options;
		// SetViewBitmapPlacements(): destination and clipping rectangle of
		// each placement, in turn (NULL for a plain view bitmap)
		BRect*				view_bitmap_placements;
		int32				view_bitmap_placement_count;

		// see BView::Private::SetPulseIdle()
		bool				pulse_idle;

	private:
		// owns view_bitmap_placements
		ViewState(const ViewState&);
		ViewState& operator=(const ViewState&);
};


inline bool
ViewState::IsValid(uint32 bit) const
{
	return valid_flags & bit;
}


inline bool
ViewState::IsAllValid() const
{
	return (valid_flags & B_VIEW_ALL_BITS & ~B_VIEW_CLIP_REGION_BIT)
		== (B_VIEW_ALL_BITS & ~B_VIEW_CLIP_REGION_BIT);
}


}	// namespace BPrivate


struct _array_data_{
		// the max number of points in the array
	uint32				maxCount;
		// the current number of points in the array
	uint32				count;
		// the array of points
	ViewLineArrayInfo*	array;
};


#endif	/* VIEW_PRIVATE_H */
