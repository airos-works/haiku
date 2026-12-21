/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Icons made by airicon.py in every place a window shows them: a tool bar, a
 * menu, buttons, and a view that draws them itself. tests/build-gallery.sh
 * makes the icons and builds it.
 */


#include <Application.h>
#include <Button.h>
#include <LayoutBuilder.h>
#include <MenuBar.h>
#include <ToolBar.h>
#include <Window.h>

#include "IconData.h"
#include "VectorIcons.h"


static const uint32 kMsgCommand = 'cmnd';

// One table for the menu and the tool bar: they can't disagree.
struct Command {
	const char*			label;
	VectorIcons::Data	icon;
	char				shortcut;
	bool				inToolBar;
	bool				enabled;
};

static const Command kCommands[] = {
	{ "Open…", kFolderOpenIcon, 'O', true, true },
	{ "Save", kContentSaveIcon, 'S', true, true },
	{ "Undo", kUndoIcon, 'Z', true, true },
	{ "Redo", kRedoIcon, 0, true, false },
	{ "Find…", kMagnifyIcon, 'F', true, true },
	{ "Move to Trash", kTrashCanIcon, 'T', true, true },
	{ "Settings…", kCogIcon, ',', false, true },
};


// A view of its own that shows a badge and a program icon.
class PictureView : public BView {
public:
	PictureView()
		:
		BView("pictures", B_WILL_DRAW),
		fBadge(VectorIcons::CreateBitmap(kBadgeIcon, VectorIcons::Size(32))),
		fSmall(VectorIcons::CreateBitmap(kAppIcon, VectorIcons::Size(16))),
		fLarge(VectorIcons::CreateBitmap(kAppIcon, VectorIcons::Size(48)))
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		SetExplicitMinSize(BSize(VectorIcons::Size(128),
			VectorIcons::Size(48)));
	}

	virtual ~PictureView()
	{
		delete fBadge;
		delete fSmall;
		delete fLarge;
	}

	virtual void Draw(BRect updateRect)
	{
		VectorIcons::Draw(this, fBadge, BPoint(0, 0));
		VectorIcons::Draw(this, fSmall, BPoint(VectorIcons::Size(40), 0));
		VectorIcons::Draw(this, fLarge, BPoint(VectorIcons::Size(64), 0));
	}

private:
	BBitmap*	fBadge;
	BBitmap*	fSmall;
	BBitmap*	fLarge;
};


class GalleryWindow : public BWindow {
public:
	GalleryWindow()
		:
		BWindow(BRect(80, 80, 480, 300), "Icon gallery", B_TITLED_WINDOW,
			B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE)
	{
		BMenuBar* menuBar = new BMenuBar("menu");
		BMenu* menu = new BMenu("Document");
		fToolBar = new BToolBar();
		for (size_t i = 0; i < B_COUNT_OF(kCommands); i++) {
			const Command& command = kCommands[i];
			BMessage* message = new BMessage(kMsgCommand + i);
			BMenuItem* item = new VectorIcons::MenuItem(command.label, message,
				command.icon, command.shortcut);
			item->SetEnabled(command.enabled);
			menu->AddItem(item);
			if (command.inToolBar) {
				// the pictures follow in _UpdateIcons()
				fToolBar->AddAction(kMsgCommand + i, this, NULL,
					command.label);
				fToolBar->SetActionEnabled(kMsgCommand + i, command.enabled);
			}
		}
		menuBar->AddItem(menu);
		fToolBar->AddGlue();

		fOpen = new BButton("open", "Open…", new BMessage(kMsgCommand));
		fDelete = new BButton("delete", "Move to Trash",
			new BMessage(kMsgCommand + 5));
		fDelete->SetEnabled(false);
		_UpdateIcons();

		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.Add(menuBar)
			.Add(fToolBar)
			.AddGroup(B_VERTICAL, B_USE_DEFAULT_SPACING)
				.SetInsets(B_USE_WINDOW_SPACING)
				.AddGroup(B_HORIZONTAL)
					.Add(fOpen)
					.Add(fDelete)
					.AddGlue()
				.End()
				.Add(new PictureView())
				.AddGlue()
			.End();
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what == B_COLORS_UPDATED) {
			BWindow::MessageReceived(message);
			_UpdateIcons();
			return;
		}
		BWindow::MessageReceived(message);
	}

private:
	void _SetIcon(BButton* button, const VectorIcons::Data& icon, int32 size)
	{
		if (button == NULL)
			return;
		BBitmap* bitmap = VectorIcons::CreateSymbol(icon, size,
			ui_color(B_CONTROL_TEXT_COLOR));
		button->SetIcon(bitmap);
		delete bitmap;
	}

	void _UpdateIcons()
	{
		for (size_t i = 0; i < B_COUNT_OF(kCommands); i++) {
			if (kCommands[i].inToolBar) {
				_SetIcon(fToolBar->FindButton(kMsgCommand + i),
					kCommands[i].icon, VectorIcons::Size(24));
			}
		}
		_SetIcon(fOpen, kFolderOpenIcon, VectorIcons::Size(16));
		_SetIcon(fDelete, kTrashCanIcon, VectorIcons::Size(16));
	}

	BToolBar*	fToolBar;
	BButton*	fOpen;
	BButton*	fDelete;
};


int
main()
{
	BApplication application("application/x-vnd.airOS-IconGallery");
	(new GalleryWindow())->Show();
	application.Run();
	return 0;
}
