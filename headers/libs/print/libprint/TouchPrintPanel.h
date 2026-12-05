/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _TOUCH_PRINT_PANEL_H_
#define _TOUCH_PRINT_PANEL_H_

#include <GroupView.h>

class BButton;
class BWindow;

// Ask the shell for the panel's usable frame before assembling the controls.
bool PrepareTouchPrintPanel(BWindow* window);

// A single scrollable column with the title and dialog buttons kept in view.
class TouchPrintPanel : public BGroupView {
public:
	TouchPrintPanel(const char* title, BButton* cancel, BButton* ok);
	void AddSetting(BView* view);

	virtual void AllAttached();

private:
	BGroupView* fSettings;
};

#endif
