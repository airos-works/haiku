/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef AIR_VIEW_WINDOW_H
#define AIR_VIEW_WINDOW_H


#include <functional>

#include <Mime.h>
#include <NumberFormat.h>
#include <Window.h>

#include "Document.h"
#include "ImageFileNavigator.h"
#include "ImageLoader.h"
#include "Inspector.h"
#include "PrintOptionsWindow.h"
#include "VectorIcons.h"


class BButton;
class BFilePanel;
class BMenu;
class BMenuBar;
class BMenuField;
class BMenuItem;
class BMessageRunner;
class BStringView;
class CanvasView;


namespace BPrivate {
class BToolBar;
}


class AirViewWindow : public BWindow {
public:
								AirViewWindow(BRect frame,
									const entry_ref& ref,
									const BMessenger& trackerMessenger);
	virtual						~AirViewWindow();

	virtual	void				MessageReceived(BMessage* message);
	virtual	void				MenusBeginning();
	virtual	bool				QuitRequested();
	virtual	void				Zoom(BPoint origin, float width,
									float height);
	virtual	void				WindowActivated(bool active);

			void				ShowContextMenu(BPoint screenPoint);

	static	TextOutliner*		Outliner();
									// for all windows

private:
	struct Job {
		std::function<status_t()>	work;
			// in a thread of its own
		std::function<void(status_t)> finish;
			// back in the window
		status_t					status;
		BMessenger					window;
	};

			// building
			BMenuBar*			_BuildMenuBar();
			void				_BuildToolBars();
			void				_AddTool(BPrivate::BToolBar* bar,
									uint32 command,
									const VectorIcons::Data& icon,
									const char* label,
									const char* shortcut = NULL);
			void				_UpdateIcons();
			void				_RestoreSettings();
			void				_SaveFrame();

			// controls
			void				_UpdateControls();
			void				_UpdateTitle();
			void				_UpdateStatus();
			void				_UpdateColorIcon();
			void				_EnableItem(uint32 command, bool enabled);
			void				_MarkItem(uint32 command, bool marked);
			void				_ShowPanel(inspector_page page);
			void				_TogglePanel(inspector_page page);
			void				_SetMarkupVisible(bool visible);
			void				_ShowAlert(const char* text,
									status_t status = B_OK);
			BButton*			_FindButton(uint32 command) const;
			void				_PopUp(BMenu* menu, uint32 command);

			// images
			void				_LoadImage();
			void				_ImageLoaded(BMessage* message);
			void				_Leave(const std::function<void()>& then);
									// after changes were saved or dropped
			void				_GoToFile(bool next);
			void				_ShowFirstTime(bool hasImage);
			bool				_CanEdit() const;

			// changes
			void				_StartJob(const char* label,
									const std::function<status_t()>& work,
									const std::function<void(status_t)>&
										finish);
	static	int32				_JobEntry(void* job);
			void				_ChangePixels(const char* action,
									bool flatten,
									const std::function<MutableRasterRef(
										const Raster&)>& change,
									const std::function<void(DocumentState&)>&
										adapt = NULL);
			void				_Turn(int32 what, const char* action);
			void				_Crop(const PixelRect& area);
			void				_ApplyEffect();
			void				_CancelEffect();
			void				_AutoEnhance();
			void				_SetStyle(const AnnotationStyle& style);
			void				_SetStrokeStep(int32 step);
			void				_SetFontStep(int32 step);
			double				_ImageUnit() const;

			// files
			void				_Save(const std::function<void()>& then);
			void				_ShowSavePanel(const char* mimeType,
									const std::function<void()>& then);
			void				_SaveTo(const entry_ref& ref,
									const char* mimeType,
									const std::function<void()>& then);
			void				_BuildSaveAsMenu();
			void				_DragSelection();
			RasterRef			_SelectedPixels() const;

			void				_ToggleFullScreen();
			void				_StartSlideShow();
			void				_StopSlideShow();
			void				_UpdateCaption();
			void				_UpdateTransparency();

			void				_PageSetup();
			void				_PrepareForPrint();
			void				_Print(BMessage* message);

private:
			ImageFileNavigator	fNavigator;
			Document			fDocument;
			LoadedImageRef		fImage;
				// the file that the document came from
			bool				fLoading;
			int32				fProgress;
			std::shared_ptr<Job> fJob;
			thread_id			fJobThread;
			BString				fActivity;
			std::function<void()> fAfterPrompt;
			std::function<void()> fAfterSave;
			bool				fDiscard;
			bool				fWasShown;
			bool				fWasSized;
			BRect				fFirstFrame;

			CanvasView*			fCanvas;
			Inspector*			fInspector;
			BMenuBar*			fMenuBar;
			BMenu*				fOpenWithMenu;
			BMenu*				fSaveAsMenu;
			BMenu*				fPageMenu;
			BMenu*				fDelayMenu;
			BMenu*				fRatingMenu;
			BMenuItem*			fUndoItem;
			BMenuItem*			fRedoItem;
			BPrivate::BToolBar*	fToolBar;
			BPrivate::BToolBar*	fMarkupBar;
			BPrivate::BToolBar*	fFloatingBar;
				// in full screen
			BView*				fStatusBar;
			BStringView*		fStatus;
			BMenuField*			fZoomField;
			BView*				fScrollBars[2];
			BView*				fScrollCorner;

			struct ToolIcon {
				BPrivate::BToolBar*	bar;
				uint32				command;
				VectorIcons::Data	icon;
			};
			std::vector<ToolIcon> fIcons;

			BFilePanel*			fSavePanel;
			BMessage*			fPrintSettings;
			PrintOptions		fPrintOptions;

			bool				fFullScreen;
			BRect				fWindowFrame;
			inspector_page		fPanelBefore;
			bool				fShowToolBar;
			bool				fShowMarkup;
			bool				fShowCaption;
			bool				fSmooth;
			bool				fEnlarge;
			bool				fTranslucent;
			BMessageRunner*		fSlideShow;
			BMessageRunner*		fIdleRunner;
			bigtime_t			fSlideShowDelay;

			int32				fStrokeStep;
			int32				fFontStep;
			int					fMergeKey;
			BNumberFormat		fNumberFormat;
};


#endif	// AIR_VIEW_WINDOW_H
