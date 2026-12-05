/*
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 */

/*	The touch layout of the Backgrounds preferences, for air/OS Mobile, after
	the iPhone's Wallpaper settings: a preview of the screen with the
	background, and under it (beside it on a landscape tablet) where the
	background goes, the picture, its placement, the icon label outline, the
	desktop colour, and Apply and Revert. The picture is chosen from a grid
	of thumbnails (the pictures in use and those that come with the system)
	or with the file panel; the colour from a palette. Every row works the
	desktop view's controls, so the settings are saved as on the desktop.
*/


#include "BackgroundsView.h"

#include <Bitmap.h>
#include <Catalog.h>
#include <Directory.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <GroupLayout.h>
#include <Path.h>
#include <Screen.h>
#include <TranslationUtils.h>

#include <map>
#include <vector>

#include "ImageFilePanel.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Backgrounds mobile"


using namespace BMobileKit::Settings;


static const uint32 kMobileOpen = 'mbOp';		// "page", "title"
static const uint32 kMobileMenu = 'mbMn';		// "menu", "item"
static const uint32 kMobilePicture = 'mbPc';	// "path", or "none"
static const uint32 kMobileChoose = 'mbCh';
static const uint32 kMobileOtherFolder = 'mbFo';
static const uint32 kMobileOutline = 'mbOl';
static const uint32 kMobileColor = 'mbCl';		// "color"
static const uint32 kMobileCommand = 'mbCm';	// "command"
static const uint32 kMobilePreviewResized = 'mbPr';


static BMessage*
open_message(const char* page, const char* title)
{
	BMessage* message = new BMessage(kMobileOpen);
	message->AddString("page", page);
	message->AddString("title", title);
	return message;
}


static BMessage*
command_message(uint32 command)
{
	BMessage* message = new BMessage(kMobileCommand);
	message->AddInt32("command", command);
	return message;
}


static float
screen_ratio()
{
	BRect frame = BScreen().Frame();
	if (!frame.IsValid() || frame.Height() <= 0)
		return 4.0f / 3.0f;
	return (frame.Width() + 1) / (frame.Height() + 1);
}


/*!	A small copy of the picture at `path`, for the grid; kept for as long
	as the panel runs. NULL when it cannot be read.
*/
static BBitmap*
thumbnail(const BString& path)
{
	static std::map<BString, BBitmap*> sThumbnails;
	auto found = sThumbnails.find(path);
	if (found != sThumbnails.end())
		return found->second;

	BBitmap* thumbnail = NULL;
	BBitmap* full = BTranslationUtils::GetBitmap(path.String());
	if (full != NULL && full->IsValid()) {
		BRect bounds = full->Bounds();
		float scale = std::min(1.0f, 360.0f
			/ std::max(bounds.Width() + 1, bounds.Height() + 1));
		BRect frame(0, 0, std::max(0.0f, floorf((bounds.Width() + 1) * scale)
			- 1), std::max(0.0f, floorf((bounds.Height() + 1) * scale) - 1));
		thumbnail = new BBitmap(frame, B_BITMAP_ACCEPTS_VIEWS, B_RGB32);
		BView* view = new BView(frame, "thumbnail", B_FOLLOW_NONE, 0);
		thumbnail->AddChild(view);
		if (thumbnail->Lock()) {
			view->SetHighColor(255, 255, 255);
			view->FillRect(frame);
			view->SetDrawingMode(B_OP_ALPHA);
			view->DrawBitmap(full, bounds, frame, B_FILTER_BITMAP_BILINEAR);
			view->Sync();
			thumbnail->RemoveChild(view);
			thumbnail->Unlock();
		}
		delete view;
	}
	delete full;
	sThumbnails[path] = thumbnail;
	return thumbnail;
}


/*!	The screen with the background on it: a dark bezel the shape of the
	screen, as large as fits. A tap on it posts `message`.
*/
class MobilePreview : public BView {
public:
	MobilePreview(BMessage* message)
		:
		BView("preview", B_WILL_DRAW | B_FRAME_EVENTS
			| B_FULL_UPDATE_ON_RESIZE),
		fMessage(message)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		fScreen = new BView(BRect(0, 0, 9, 9), "screen", B_FOLLOW_NONE,
			B_WILL_DRAW);
		AddChild(fScreen);
	}

	virtual ~MobilePreview()
	{
		delete fMessage;
	}

	BView* Screen() const { return fScreen; }

	virtual BSize MinSize()
	{
		return BSize(TargetSize() * 3, TargetSize() * 3);
	}

	virtual void FrameResized(float width, float height)
	{
		BRect frame = _ScreenFrame();
		if (frame != fScreen->Frame()) {
			fScreen->MoveTo(frame.LeftTop());
			fScreen->ResizeTo(frame.Width(), frame.Height());
			// the picture is laid out for a size
			Window()->PostMessage(kMobilePreviewResized);
		}
		Invalidate();
	}

	virtual void AttachedToWindow()
	{
		FrameResized(Bounds().Width(), Bounds().Height());
	}

	virtual void Draw(BRect update)
	{
		BRect screen = _ScreenFrame();
		float bezel = _Bezel();
		BRect outer = screen.InsetByCopy(-bezel, -bezel);
		SetHighColor(34, 34, 38);
		FillRoundRect(outer, bezel * 1.6f, bezel * 1.6f);
		SetHighColor(80, 80, 88);
		StrokeRoundRect(outer, bezel * 1.6f, bezel * 1.6f);
	}

	virtual void MouseUp(BPoint where)
	{
		if (fMessage != NULL && _ScreenFrame().InsetByCopy(-_Bezel(),
				-_Bezel()).Contains(where)) {
			Window()->PostMessage(fMessage);
		}
	}

private:
	float _Bezel() const { return std::max(4.0f, TargetSize() * 0.2f); }

	BRect _ScreenFrame() const
	{
		BRect bounds = Bounds();
		float margin = be_plain_font->Size() + _Bezel();
		float width = bounds.Width() - 2 * margin;
		float height = bounds.Height() - 2 * margin;
		float ratio = screen_ratio();
		if (width / ratio > height)
			width = height * ratio;
		else
			height = width / ratio;
		width = std::max(8.0f, floorf(width));
		height = std::max(8.0f, floorf(height));
		BRect frame(0, 0, width - 1, height - 1);
		frame.OffsetTo(floorf((bounds.Width() - width) / 2),
			floorf((bounds.Height() - height) / 2));
		return frame;
	}

	BView* fScreen;
	BMessage* fMessage;
};


namespace {


/*!	The first page: the preview and the table, one over the other, or side
	by side when the window is wide.
*/
class RootContent : public BView {
public:
	RootContent(MobilePreview* preview, BView* table)
		:
		BView("root content", B_FRAME_EVENTS),
		fPreview(preview),
		fTable(table)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
		AddChild(preview);
		AddChild(table);
	}

	virtual BSize MinSize()
	{
		return BSize(TargetSize() * 5, TargetSize() * 6);
	}

	virtual BSize MaxSize()
	{
		return BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED);
	}

	virtual void AttachedToWindow()
	{
		_Arrange();
	}

	virtual void FrameResized(float width, float height)
	{
		_Arrange();
	}

private:
	// (laid out by hand: the split changes with the shape of the window)
	void _Arrange()
	{
		BRect bounds = Bounds();
		float width = bounds.Width() + 1;
		float height = bounds.Height() + 1;
		BRect preview, table;
		if (width > height * 1.15f) {
			float split = floorf(width * 0.52f);
			preview.Set(0, 0, split - 1, height - 1);
			table.Set(split, 0, width - 1, height - 1);
		} else {
			float previewHeight = floorf(std::min(height * 0.42f,
				width / screen_ratio() + TargetSize()));
			preview.Set(0, 0, width - 1, previewHeight - 1);
			table.Set(0, previewHeight, width - 1, height - 1);
		}
		_Place(fPreview, preview);
		_Place(fTable, table);
	}

	static void _Place(BView* view, BRect frame)
	{
		if (view->Frame() == frame)
			return;
		view->MoveTo(frame.LeftTop());
		view->ResizeTo(frame.Width(), frame.Height());
	}

	MobilePreview* fPreview;
	BView* fTable;
};


/*!	The pictures as thumbnails to tap, the shape of the screen, with their
	names; first "None", last "Choose a picture…" for the file panel.
*/
class PictureGrid : public BView {
public:
	struct Tile {
		BString path;		// empty: no picture; "-": the file panel
		BString name;
	};

	PictureGrid()
		:
		BView("pictures", B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE
			| B_FRAME_EVENTS),
		fPressed(-1)
	{
		SetViewUIColor(B_LIST_BACKGROUND_COLOR);
	}

	void SetTiles(const std::vector<Tile>& tiles, const BString& selected,
		rgb_color color)
	{
		fTiles = tiles;
		fSelected = selected;
		fColor = color;
		InvalidateLayout();
		Invalidate();
	}

	virtual bool HasHeightForWidth() { return true; }

	virtual void GetHeightForWidth(float width, float* min, float* max,
		float* preferred)
	{
		int32 columns = _Columns(width);
		int32 rows = (fTiles.size() + columns - 1) / columns;
		float height = rows * _TileHeight(width) + 2 * _Inset();
		if (min != NULL)
			*min = height;
		if (max != NULL)
			*max = height;
		if (preferred != NULL)
			*preferred = height;
	}

	virtual BSize MinSize()
	{
		return BSize(TargetSize() * 4, TargetSize() * 3);
	}

	virtual void Draw(BRect update)
	{
		float width = Bounds().Width();
		BFont font(be_plain_font);
		SetFont(&font);
		font_height fontHeight;
		font.GetHeight(&fontHeight);
		for (size_t i = 0; i < fTiles.size(); i++) {
			BRect cell = _Cell(i, width);
			if (!cell.Intersects(update))
				continue;
			const Tile& tile = fTiles[i];
			BRect picture = _Picture(cell);
			bool selected = tile.path == fSelected && tile.path != "-";

			if (tile.path == "-") {
				// the file panel
				SetHighUIColor(B_LIST_BACKGROUND_COLOR, B_DARKEN_1_TINT);
				FillRoundRect(picture, 6, 6);
				float glyph = std::min(picture.Width(), picture.Height()) / 3;
				BRect rect(0, 0, glyph, glyph);
				rect.OffsetTo(picture.left + (picture.Width() - glyph) / 2,
					picture.top + (picture.Height() - glyph) / 2);
				DrawGlyph(this, B_GLYPH_ADD, rect,
					ui_color(B_CONTROL_HIGHLIGHT_COLOR));
			} else if (tile.path.Length() == 0) {
				// the colour alone
				SetHighColor(fColor);
				FillRoundRect(picture, 6, 6);
			} else {
				BBitmap* bitmap = thumbnail(tile.path);
				SetHighColor(fColor);
				FillRoundRect(picture, 6, 6);
				if (bitmap != NULL) {
					// fill the tile, the way most pictures are shown
					BRect source = bitmap->Bounds();
					float ratio = (picture.Width() + 1)
						/ (picture.Height() + 1);
					float sourceRatio = (source.Width() + 1)
						/ (source.Height() + 1);
					if (sourceRatio > ratio) {
						float width = (source.Height() + 1) * ratio;
						source.left = floorf((source.Width() + 1 - width) / 2);
						source.right = source.left + width - 1;
					} else {
						float height = (source.Width() + 1) / ratio;
						source.top = floorf((source.Height() + 1 - height) / 2);
						source.bottom = source.top + height - 1;
					}
					DrawBitmap(bitmap, source, picture,
						B_FILTER_BITMAP_BILINEAR);
				}
			}
			SetHighUIColor(B_LIST_ITEM_TEXT_COLOR, B_LIGHTEN_1_TINT);
			StrokeRoundRect(picture, 6, 6);
			if ((int32)i == fPressed) {
				SetHighColor(0, 0, 0, 60);
				SetDrawingMode(B_OP_ALPHA);
				FillRoundRect(picture, 6, 6);
				SetDrawingMode(B_OP_COPY);
			}
			if (selected) {
				SetHighUIColor(B_CONTROL_HIGHLIGHT_COLOR);
				SetPenSize(3);
				StrokeRoundRect(picture.InsetByCopy(-3, -3), 8, 8);
				SetPenSize(1);
				float size = TargetSize() * 0.5f;
				BRect badge(picture.right - size - 4, picture.bottom - size - 4,
					picture.right - 4, picture.bottom - 4);
				FillEllipse(badge);
				DrawGlyph(this, B_GLYPH_CHECK, badge.InsetByCopy(size * 0.2f,
					size * 0.2f), make_color(255, 255, 255));
			}

			BString name(tile.name);
			font.TruncateString(&name, B_TRUNCATE_END, cell.Width());
			SetHighUIColor(B_LIST_ITEM_TEXT_COLOR);
			SetLowUIColor(B_LIST_BACKGROUND_COLOR);
			float x = cell.left + (cell.Width() - StringWidth(name)) / 2;
			DrawString(name, BPoint(floorf(x), floorf(picture.bottom
				+ fontHeight.ascent + be_plain_font->Size() * 0.6f)));
		}
	}

	virtual void MouseDown(BPoint where)
	{
		fPressed = _IndexAt(where);
		Invalidate();
		SetMouseEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
	}

	virtual void MouseUp(BPoint where)
	{
		int32 index = _IndexAt(where);
		int32 pressed = fPressed;
		fPressed = -1;
		Invalidate();
		if (index < 0 || index != pressed)
			return;
		const Tile& tile = fTiles[index];
		if (tile.path == "-") {
			Window()->PostMessage(kMobileChoose);
			return;
		}
		BMessage message(kMobilePicture);
		if (tile.path.Length() == 0)
			message.AddBool("none", true);
		else
			message.AddString("path", tile.path);
		Window()->PostMessage(&message);
	}

private:
	float _Inset() const { return be_plain_font->Size(); }

	int32 _Columns(float width) const
	{
		int32 columns = (int32)((width - 2 * _Inset()) / (TargetSize() * 3.4f));
		return std::max((int32)2, std::min((int32)6, columns));
	}

	float _CellWidth(float width) const
	{
		return floorf((width - 2 * _Inset()) / _Columns(width));
	}

	float _TileHeight(float width) const
	{
		float pictureWidth = _CellWidth(width) - _Inset();
		float pictureHeight = std::min(pictureWidth / screen_ratio(),
			pictureWidth * 1.4f);
		return ceilf(pictureHeight + be_plain_font->Size() * 3);
	}

	BRect _Cell(int32 index, float width) const
	{
		int32 columns = _Columns(width);
		float cellWidth = _CellWidth(width);
		float height = _TileHeight(width);
		BRect cell(0, 0, cellWidth - 1, height - 1);
		cell.OffsetTo(_Inset() + (index % columns) * cellWidth,
			_Inset() + (index / columns) * height);
		return cell;
	}

	BRect _Picture(BRect cell) const
	{
		float inset = _Inset() / 2;
		BRect picture(cell.left + inset, cell.top + inset, cell.right - inset,
			cell.bottom - be_plain_font->Size() * 2.5f);
		return picture;
	}

	int32 _IndexAt(BPoint where) const
	{
		float width = Bounds().Width();
		for (size_t i = 0; i < fTiles.size(); i++) {
			if (_Cell(i, width).Contains(where))
				return i;
		}
		return -1;
	}

	std::vector<Tile> fTiles;
	BString fSelected;
	rgb_color fColor;
	int32 fPressed;
};


}	// namespace


ListNavigator*
BackgroundsView::CreateMobileView()
{
	fMobile = new ListNavigator("mobile", false);
	fMobile->SetRoot(_NewMobilePage("root",
		B_TRANSLATE_SYSTEM_NAME("Backgrounds")));
	fMobile->Hide();
	return fMobile;
}


void
BackgroundsView::SetMobile(bool mobile)
{
	fMobileShown = mobile;
	if (!mobile)
		return;
	fMobile->PopToRoot();
	_RefreshMobile();
	_UpdateMobilePreview();
}


void
BackgroundsView::_RefreshMobile()
{
	if (!fMobileShown || fMobile == NULL)
		return;
	fMobile->ForEachPage([this](ListPage* page) { _BuildMobilePage(page); });
}


void
BackgroundsView::_UpdateMobilePreview()
{
	if (!fMobileShown || fMobilePreview == NULL || fCurrent == NULL)
		return;

	BView* screen = fMobilePreview->Screen();
	screen->ClearViewBitmap();

	BMenuItem* marked = fImageMenu->FindMarked();
	int32 index = marked != NULL
		? ((BGImageMenuItem*)marked)->ImageIndex() : -1;
	if (index >= 0 && GetImage(index) != NULL
		&& GetImage(index)->GetBitmap() != NULL) {
		BackgroundImage::BackgroundImageInfo info(0, index,
			_FindPlacementMode(), BPoint(atoi(fXPlacementText->Text()),
				atoi(fYPlacementText->Text())),
			fIconLabelOutline->Value() == B_CONTROL_ON, 0, 0);
		fCurrent->Show(&info, screen);
	}
	screen->SetViewColor(fPicker->ValueAsColor());
	screen->Invalidate();
}


ListPage*
BackgroundsView::_NewMobilePage(const char* id, const char* title)
{
	BString name(id);
	ListPage* page;
	if (name == "root") {
		TableView* table = new TableView("table");
		fMobilePreview = new MobilePreview(open_message("picture",
			B_TRANSLATE("Picture")));
		page = new ListPage(id, title, new RootContent(fMobilePreview,
			Scroll("scroll", table)), table);
		page->AddBarView(new BMobileKit::MetalButton("apply",
			B_TRANSLATE("Apply"), command_message(kMsgApplySettings)));
	} else if (name == "picture") {
		page = new ListPage(id, title, Scroll("scroll", new PictureGrid()));
	} else if (name == "color") {
		page = new ListPage(id, title, Scroll("scroll",
			new ColorPalette(new BMessage(kMobileColor))));
	} else
		page = new ListPage(id, title);
	return page;
}


void
BackgroundsView::_BuildMobilePage(ListPage* page)
{
	if (fCurrent == NULL)
		return;

	BMenuItem* markedImage = fImageMenu->FindMarked();
	int32 imageIndex = markedImage != NULL
		? ((BGImageMenuItem*)markedImage)->ImageIndex() : -1;
	bool hasImage = imageIndex >= 0 && GetImage(imageIndex) != NULL;

	if (page->Is("picture")) {
		PictureGrid* grid = dynamic_cast<PictureGrid*>(
			page->FindView("pictures"));
		if (grid == NULL)
			return;

		// the pictures in use, and those that come with the system
		std::vector<PictureGrid::Tile> tiles;
		std::vector<PictureGrid::Tile> pictures;
		std::vector<BString> paths;
		for (int32 i = 0; i < fImageList.CountItems(); i++) {
			BPath path = fImageList.ItemAt(i)->GetPath();
			paths.push_back(path.Path());
			pictures.push_back({ path.Path(), path.Leaf() });
		}
		static const directory_which kArtwork[] = {
			B_USER_NONPACKAGED_DATA_DIRECTORY,
			B_USER_DATA_DIRECTORY,
			B_SYSTEM_NONPACKAGED_DATA_DIRECTORY,
			B_SYSTEM_DATA_DIRECTORY
		};
		for (directory_which which : kArtwork) {
			BPath path;
			if (find_directory(which, &path) != B_OK
				|| path.Append("artwork") != B_OK) {
				continue;
			}
			BDirectory directory(path.Path());
			BEntry entry;
			while (directory.GetNextEntry(&entry, true) == B_OK) {
				BPath file;
				if (!entry.IsFile() || entry.GetPath(&file) != B_OK)
					continue;
				BString filePath(file.Path());
				if (std::find(paths.begin(), paths.end(), filePath)
						!= paths.end()) {
					continue;
				}
				paths.push_back(filePath);
				pictures.push_back({ filePath, file.Leaf() });
			}
		}
		for (PictureGrid::Tile& picture : pictures) {
			// the name without its extension
			int32 dot = picture.name.FindLast('.');
			if (dot > 0)
				picture.name.Truncate(dot);
		}
		std::sort(pictures.begin(), pictures.end(),
			[](const PictureGrid::Tile& a, const PictureGrid::Tile& b) {
				return a.name.ICompare(b.name) < 0;
			});
		tiles.push_back({ "", B_TRANSLATE("None") });
		tiles.insert(tiles.end(), pictures.begin(), pictures.end());
		tiles.push_back({ "-", B_TRANSLATE("Choose" B_UTF8_ELLIPSIS) });

		BString selected;
		if (hasImage)
			selected = GetImage(imageIndex)->GetPath().Path();
		grid->SetTiles(tiles, selected, fPicker->ValueAsColor());
		return;
	}
	if (page->Is("color"))
		return;

	TableView* table = page->Table();
	if (table == NULL)
		return;
	table->RemoveRows();

	if (page->Is("where")) {
		AddHeader(table, B_TRANSLATE("Set the background of"));
		AddMenuChoices(table, fWorkspaceMenu, kMobileMenu, kMsgOtherFolder);
		AddLinkRow(table, B_TRANSLATE("Other folder" B_UTF8_ELLIPSIS), NULL,
			new BMessage(kMobileOtherFolder), B_ROW_NO_ACCESSORY)->SetGlyph(
				BMobileKit::B_GLYPH_FOLDER);
		return;
	}
	if (page->Is("placement")) {
		AddHeader(table, B_TRANSLATE("Placement"));
		AddMenuChoices(table, fPlacementMenu, kMobileMenu);
		return;
	}

	// the first page
	if (BControl* apply = dynamic_cast<BControl*>(page->FindView("apply")))
		apply->SetEnabled(fApply->IsEnabled());

	BMenuItem* where = fWorkspaceMenu->FindMarked();
	AddHeader(table, B_TRANSLATE("Background"));
	AddLinkRow(table, B_TRANSLATE("Applies to"),
		where != NULL ? where->Label() : "",
		open_message("where", B_TRANSLATE("Applies to")));
	AddLinkRow(table, B_TRANSLATE("Picture"),
		markedImage != NULL ? markedImage->Label() : "",
		open_message("picture", B_TRANSLATE("Picture")));
	if (hasImage) {
		BMenuItem* placement = fPlacementMenu->FindMarked();
		AddLinkRow(table, B_TRANSLATE("Placement"),
			placement != NULL ? placement->Label() : "",
			open_message("placement", B_TRANSLATE("Placement")));
		if (_FindPlacementMode() == BackgroundImage::kAtOffset) {
			BString offset;
			offset.SetToFormat("%d, %d", atoi(fXPlacementText->Text()),
				atoi(fYPlacementText->Text()));
			AddLinkRow(table, B_TRANSLATE("Position"), offset, NULL);
		}
	}
	AddSwitch(table, B_TRANSLATE("Icon label outline"),
		B_TRANSLATE("An outline makes icon names easier to read"),
		fIconLabelOutline->Value() == B_CONTROL_ON,
		new BMessage(kMobileOutline));

	if (fPicker->IsEnabled()) {
		AddHeader(table, B_TRANSLATE("Colour"));
		rgb_color color = fPicker->ValueAsColor();
		BString hex;
		hex.SetToFormat("#%02X%02X%02X", color.red, color.green, color.blue);
		TableRow* row = AddLinkRow(table, B_TRANSLATE("Desktop colour"), hex,
			open_message("color", B_TRANSLATE("Desktop colour")));
		BBitmap* swatch = SwatchBitmap(color);
		row->SetIcon(swatch);
		delete swatch;
	}

	if (fApply->IsEnabled() || fRevert->IsEnabled()) {
		AddHeader(table, B_TRANSLATE("Changes"));
		if (fApply->IsEnabled()) {
			AddLinkRow(table, B_TRANSLATE("Apply"),
				B_TRANSLATE("Set this background"),
				command_message(kMsgApplySettings), B_ROW_NO_ACCESSORY);
		}
		if (fRevert->IsEnabled()) {
			AddLinkRow(table, B_TRANSLATE("Revert"),
				B_TRANSLATE("Back to the background in use"),
				command_message(kMsgRevertSettings), B_ROW_NO_ACCESSORY);
		}
	}
}


bool
BackgroundsView::MobileMessage(BMessage* message)
{
	switch (message->what) {
		case kMobileOpen:
		{
			ListPage* page = _NewMobilePage(message->GetString("page", ""),
				message->GetString("title", ""));
			fMobile->Push(page);
			_BuildMobilePage(page);
			return true;
		}

		case kMobileMenu:
			// marks the item and invokes it; its message comes to this view
			InvokeMenuChoice(message);
			fMobile->Back(fMobile->TopPage());
			return true;

		case kMobilePicture:
		{
			if (message->GetBool("none", false)) {
				fImageMenu->ItemAt(0)->SetMarked(true);
				BMessage none(kMsgNoImage);
				MessageReceived(&none);
			} else {
				// as if the picture came from the file panel
				entry_ref ref;
				if (get_ref_for_path(message->GetString("path", ""), &ref)
						!= B_OK) {
					return true;
				}
				BMessage refs(B_REFS_RECEIVED);
				refs.AddRef("refs", &ref);
				BMenuItem* marked = fImageMenu->FindMarked();
				if (fCurrent != NULL && fCurrent->IsDesktop()
					&& (marked == NULL || fImageMenu->IndexOf(marked) == 0)) {
					// a first picture fills the screen, as on a phone
					refs.AddInt32("placement", kMsgScalePlacement);
				}
				RefsReceived(&refs);
			}
			fMobile->Back(fMobile->TopPage());
			return true;
		}

		case kMobileChoose:
		{
			if (fMobilePanel == NULL) {
				BMessenger messenger(this);
				fMobilePanel = new BFilePanel(B_OPEN_PANEL, &messenger, NULL,
					B_FILE_NODE, false, NULL, new ImageFilter(true));
				fMobilePanel->SetButtonLabel(B_DEFAULT_BUTTON,
					B_TRANSLATE("Select"));
				entry_ref directory;
				fPanel->GetPanelDirectory(&directory);
				fMobilePanel->SetPanelDirectory(&directory);
			}
			fMobilePanel->Show();
			fMobile->Back(fMobile->TopPage());
			return true;
		}

		case kMobileOtherFolder:
			fFolderPanel->Show();
			fMobile->Back(fMobile->TopPage());
			return true;

		case kMobileOutline:
		{
			fIconLabelOutline->SetValue(
				fIconLabelOutline->Value() == B_CONTROL_ON
					? B_CONTROL_OFF : B_CONTROL_ON);
			BMessage changed(kMsgIconLabelOutline);
			MessageReceived(&changed);
			return true;
		}

		case kMobileColor:
		{
			const rgb_color* color;
			ssize_t size;
			if (message->FindData("color", B_RGB_COLOR_TYPE,
					(const void**)&color, &size) != B_OK) {
				return true;
			}
			fPicker->SetValue(*color);
			BMessage changed(kMsgUpdateColor);
			MessageReceived(&changed);
			fMobile->Back(fMobile->TopPage());
			return true;
		}

		case kMobileCommand:
		{
			BMessage command(message->GetInt32("command", 0));
			MessageReceived(&command);
			return true;
		}

		case kMobilePreviewResized:
			_UpdateMobilePreview();
			return true;
	}
	return false;
}
