/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */
#ifndef PLAYGROUND_H
#define PLAYGROUND_H


#include <MobileKit.h>

#include <StringView.h>
#include <TextView.h>

#include <vector>


using namespace BMobileKit;


enum {
	kLog = 'pLog',			// "name": a control did something; shown in
							// the strip at the top
	kOpenDemo = 'pOpn',		// "tab", "demo"
	kStatus = 'pSts'		// "text": show this in the strip
};


// A page of the playground: a title, a column of controls that scrolls,
// and the messages of its controls. Messages it does not handle go to the
// window, which shows them in the event strip.
class DemoPage : public NavigationPage {
public:
								DemoPage(const char* title);

			BGroupView*			Content() const { return fContent; }
			ScrollView*			Scroller() const { return fScroll; }

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

protected:
	// Returns true for a message the page handled itself.
	virtual	bool				Handle(BMessage* message) { return false; }

			// a header, a note, a labelled row, a row of views
			void				AddSection(const char* title);
			BTextView*			AddNote(const char* text);
			void				AddRow(const char* label, BView* view);
			void				AddView(BView* view);
			void				Status(const char* format, ...);

private:
			BGroupView*			fContent;
			ScrollView*			fScroll;
			bool				fGlued = false;
};


typedef NavigationPage* (*DemoMaker)();

struct Demo {
	const char*		title;
	const char*		detail;
	Glyph			glyph;
	DemoMaker		make;
};


// A new BMessage(kLog) naming the control.
BMessage* Log(const char* name);

// Points the BInvokers (and the kit's views with targets) under root that
// have no target yet at handler.
void TargetAll(BView* root, BHandler* handler);

// A small picture drawn in code, for the icon APIs.
BBitmap* MakeSampleIcon(float size, bool colour);

void AddControlDemos(std::vector<Demo>& demos);
void AddInteractionDemos(std::vector<Demo>& demos);
int RunVisualMatrix(const char* directory);
void AddListDemos(std::vector<Demo>& demos);
void AddNavigationDemos(std::vector<Demo>& demos);
void AddInputDemos(std::vector<Demo>& demos);
void AddSystemDemos(std::vector<Demo>& demos);


#endif // PLAYGROUND_H
