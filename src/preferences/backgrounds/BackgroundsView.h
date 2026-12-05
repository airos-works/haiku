/*
 * Copyright 2002-2009 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Jerome Duval, jerome.duval@free.fr
 */
#ifndef BACKGROUNDS_VIEW_H
#define BACKGROUNDS_VIEW_H


#include <Box.h>
#include <Button.h>
#include <CheckBox.h>
#include <ColorControl.h>
#include <Control.h>
#include <Cursor.h>
#include <Entry.h>
#include <FilePanel.h>
#include <Menu.h>
#include <MenuItem.h>
#include <Message.h>
#include <Picture.h>
#include <Screen.h>
#include <ScrollView.h>
#include <ScrollBar.h>
#include <String.h>
#include <StringView.h>
#include <TextControl.h>
#include <View.h>

#include "BackgroundImage.h"


#include <MobileKit.h>


#define SETTINGS_FILE		"Backgrounds_settings"


const uint32 kMsgApplySettings = 'aply';
const uint32 kMsgRevertSettings = 'rvrt';

const uint32 kMsgUpdateColor = 'upcl';
const uint32 kMsgAllWorkspaces = 'alwk';
const uint32 kMsgCurrentWorkspace = 'crwk';
const uint32 kMsgDefaultFolder = 'dffl';
const uint32 kMsgOtherFolder = 'otfl';
const uint32 kMsgNoImage = 'noim';
const uint32 kMsgOtherImage = 'otim';
const uint32 kMsgImageSelected = 'imsl';
const uint32 kMsgFolderSelected = 'flsl';

const uint32 kMsgCenterPlacement = 'cnpl';
const uint32 kMsgManualPlacement = 'mnpl';
const uint32 kMsgScalePlacement = 'scpl';
const uint32 kMsgTilePlacement = 'tlpl';
const uint32 kMsgIconLabelOutline = 'ilol';

const uint32 kMsgImagePlacement = 'xypl';
const uint32 kMsgUpdatePreviewPlacement = 'pvpl';


class ImageFilePanel;
class MobilePreview;


class BGImageMenuItem : public BMenuItem {
public:
							BGImageMenuItem(const char* label, int32 imageIndex,
								BMessage* message, char shortcut = 0,
								uint32 modifiers = 0);

			int32			ImageIndex() { return fImageIndex; }

private:
			int32			fImageIndex;
};


enum frame_parts {
	FRAME_TOP_LEFT = 0,
	FRAME_TOP,
	FRAME_TOP_RIGHT,
	FRAME_LEFT_SIDE,
	FRAME_RIGHT_SIDE,
	FRAME_BOTTOM_LEFT,
	FRAME_BOTTOM,
	FRAME_BOTTOM_RIGHT,
};


class FramePart : public BView {
public:
								FramePart(int32 part);

	virtual	void				Draw(BRect rect);
			void				SetDesktop(bool isDesktop);

private:
			void				_SetSizeAndAlignment();

			int32				fFramePart;
			bool				fIsDesktop;
};


class Preview : public BControl {
public:
								Preview();

			BPoint				fPoint;
			BRect				fImageBounds;

protected:
	virtual	void				MouseDown(BPoint point);
	virtual	void				MouseUp(BPoint point);
	virtual	void				MouseMoved(BPoint point, uint32 transit,
									const BMessage* message);
	virtual	void				AttachedToWindow();

			BPoint				fOldPoint;
			float				fXRatio;
			float				fYRatio;
			display_mode		fMode;
};


class BackgroundsView : public BBox {
public:
								BackgroundsView();
								~BackgroundsView();

			void				AllAttached();
			void				MessageReceived(BMessage* message);

			void				RefsReceived(BMessage* message);

			void				SaveSettings(BPoint windowPosition);
			void				WorkspaceActivated(uint32 oldWorkspaces,
									bool active);
			int32				AddImage(BPath path);
			Image*				GetImage(int32 imageIndex);

			bool				FoundPositionSetting();

	// the touch layout (BackgroundsMobile.cpp)
			BMobileKit::Settings::ListNavigator* CreateMobileView();
			void				SetMobile(bool mobile);
			bool				MobileMessage(BMessage* message);

protected:
			void				_Save();
			void				_NotifyServer();
			void				_NotifyScreenPreflet();
			void				_LoadSettings();
			void				_LoadDesktopFolder();
			void				_LoadDefaultFolder();
			void				_LoadFolder(bool isDesktop);
			void				_LoadRecentFolder(BPath path);
			void				_UpdateWithCurrent();
			void				_UpdatePreview();
			void				_UpdateButtons();
			void				_SetDesktop(bool isDesktop);
			void				_AddRecentFolder(BPath path,
									bool notifyApp = false);

	static	int32				_NotifyThread(void* data);

			void				_RefreshMobile();
			void				_UpdateMobilePreview();
			void				_BuildMobilePage(
									BMobileKit::Settings::ListPage* page);
			BMobileKit::Settings::ListPage* _NewMobilePage(const char* id,
									const char* title);

			BGImageMenuItem*	_FindImageItem(const int32 imageIndex);

			bool				_AddItem(BGImageMenuItem* item);

			BackgroundImage::Mode	_FindPlacementMode();

			BColorControl*		fPicker;
			BButton*			fApply;
			BButton*			fRevert;
			BCheckBox*			fIconLabelOutline;
			BMenu*				fPlacementMenu;
			BMenu*				fImageMenu;
			BMenu*				fWorkspaceMenu;
			BTextControl*		fXPlacementText;
			BTextControl*		fYPlacementText;
			Preview*			fPreview;
			BFilePanel*			fFolderPanel;
			ImageFilePanel*		fPanel;

			BackgroundImage*	fCurrent;

			BackgroundImage::BackgroundImageInfo*	fCurrentInfo;

			entry_ref			fCurrentRef;
			int32				fLastImageIndex;
			int32				fRecentFoldersLimit;
			BMessage			fSettings;

			BObjectList<BPath, true> fPathList;
			BObjectList<Image, true> fImageList;

			FramePart*			fTopLeft;
			FramePart*			fTop;
			FramePart*			fTopRight;
			FramePart*			fLeft;
			FramePart*			fRight;
			FramePart*			fBottomLeft;
			FramePart*			fBottom;
			FramePart*			fBottomRight;

			bool				fFoundPositionSetting;

			BMobileKit::Settings::ListNavigator* fMobile;
			bool				fMobileShown;
			MobilePreview*		fMobilePreview;
			BFilePanel*			fMobilePanel;
};

#endif	// BACKGROUNDS_VIEW_H
