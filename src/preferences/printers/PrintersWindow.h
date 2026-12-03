/*
 * Copyright 2001-2010, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Michael Pfeiffer
 */
#ifndef _PRINTERS_WINDOW_H
#define _PRINTERS_WINDOW_H


#include <Box.h>
#include <String.h>
#include <Window.h>

#include <MobilePrefsKit.h>


class PrintersWindow;
class PrinterListView;
class JobListView;
class Job;
class SpoolFolder;
class PrinterItem;
class ScreenSettings;


class PrintersWindow : public BWindow {
public:
				PrintersWindow(ScreenSettings *settings);
	virtual		~PrintersWindow();

	void		MessageReceived(BMessage* msg);
	bool		QuitRequested();

	void		PrintTestPage(PrinterItem* printer);

	void		AddJob(SpoolFolder* folder, Job* job);
	void		RemoveJob(SpoolFolder* folder, Job* job);
	void		UpdateJob(SpoolFolder* folder, Job* job);

	virtual	void	FrameResized(float width, float height);

private:
	ScreenSettings*	fSettings;
	void		_BuildGUI();
	bool		_IsSelected(PrinterItem* printer);
	void		_UpdatePrinterButtons();
	void		_UpdateJobButtons();

	typedef BWindow Inherited;

	PrinterListView*	fPrinterListView;
	BButton*	fMakeDefault;
	BButton*	fRemove;
	BButton*	fPrintTestPage;

	JobListView*	fJobListView;
	BButton*	fRestart;
	BButton*    fCancel;

	BBox*		fJobsBox;

	PrinterItem*	fSelectedPrinter;

	bool		fAddingPrinter;

	// Touch presentation (PrintersWindowMobile.cpp)
	void		_SetMobileView(bool mobile);
	void		_RebuildMobile();
	BView*		_BuildMobileView();
	BView*		_BuildMobilePrinter(bool phone);
	void		_ShowMobilePrinter(const char* name);
	void		_SelectPrinter(const char* name);
	void		_UpdateMobile();
	bool		_HandleMobileMessage(BMessage* message);

	BPrivate::MobilePrefs::WindowPresentation fPresentation;
	BMobileKit::NavigationView* fMobileNavigation;
	BMobileKit::TableView* fMobileList;
	BMobileKit::TableView* fMobileDetail;
	BString		fMobilePrinter;
	BString		fMobileListState;
	BMessageRunner*	fMobileRunner;
};

#endif	// _PRINTERS_WINDOW_H
