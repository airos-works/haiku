/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef ACTION_DRAWER_H
#define ACTION_DRAWER_H

/*	ActionDrawer: pulled down from the status bar. The date, time and
	quick settings above the notifications.
*/

#include "Glyphs.h"
#include "Overlay.h"
#include "NotificationCenter.h"
#include "SystemStatus.h"

#include <vector>


class ActionDrawerView : public OverlayView {
public:
								ActionDrawerView(BRect frame);
	virtual						~ActionDrawerView();

	virtual void MessageReceived(BMessage* message);
			void SetNotifications(const std::vector<NoticeRow>& rows);

	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* dragMessage);
	virtual	void				MouseUp(BPoint where);

			void				Open();
			void				Close();
			void				SetKeyboardShown(bool shown);

protected:
	virtual	void				RenderContent(BView* view);
	virtual	void				AnimationDone(bool opened);

private:
	enum Tile { kTileNetwork, kTileKeyboard, kTileScreenshot, kTileSettings,
		kTileRotation, kTileCount };
	enum Control { kBrightness, kVolume, kOutput, kControlCount };

			void				_StopSettings();
			void				_ShowOutputs();
			bool				_SetLevel(float x);
			void				_DrawControls(BView* view, float offset) const;
			BRect				_ControlFrame(int32 control) const;
			BRect				_TrackFrame(int32 control) const;
			int32				_ControlAt(BPoint point) const;
			bool				_Compact() const;
			bool				_Short() const;

			BRect				_TileFrame(int32 tile) const;
			int32				_TileAt(BPoint where) const;
			float				_PanelHeight() const;
			float				_ContentLeft() const;
			float				_ContentWidth() const;

			BRect				_NoticeArea() const;
			BRect				_ClearFrame() const;
			int64				_NoticeAt(BPoint point) const;
			void				_Scroll(float position);
			BMessenger			fSettings;
			BMessenger			fSheet;
			int64				fRevision = 0;
			int32				fControl = -1;
			int32				fLevels[2] = { -1, -1 };
			std::vector<BMessage> fOutputs;
			BString				fOutputName;
			bool				fOutputFailed = false;
			std::vector<NoticeRow> fRows;
			float				fScroll = 0;
			float				fStartScroll = 0;
			float				fSwipe = 0;
			int64				fPressedNotice = -1;
			bool				fListDrag = false;
			bool				fClearPressed = false;
			SystemStatus		fStatus;
			bool				fKeyboardShown;
			bool				fRotationLocked = false;
			bool				fTracking;
			BPoint				fDownPoint;
			int32				fPressed;
};


#endif	// ACTION_DRAWER_H
