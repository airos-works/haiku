/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "FoldersView.h"

#include <string.h>

#include <Catalog.h>
#include <ControlLook.h>
#include <Window.h>

#include <CloudStorage.h>

#include "Utilities.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "FoldersView"


enum folder_kind {
	kFolder,
	// stands for the folders of a folder that was not opened yet
	kPlaceholder,
	// in place of the list when it could not be read
	kNote
};


class FolderItem : public BListItem {
public:
	FolderItem(folder_kind kind, const char* path, const char* name,
		uint32 level)
		:
		BListItem(level, false),
		fKind(kind),
		fPath(path),
		fName(name),
		fChecked(true),
		fLoaded(false),
		fRequested(false),
		fBaseline(0)
	{
	}

	virtual void Update(BView* owner, const BFont* font)
	{
		BListItem::Update(owner, font);
		font_height height;
		font->GetHeight(&height);
		float padding = floorf(be_control_look->DefaultLabelSpacing() / 2);
		SetHeight(ceilf(height.ascent + height.descent) + 2 * padding + 2);
		fBaseline = padding + 1 + ceilf(height.ascent);
	}

	BRect BoxFrame(BRect frame) const
	{
		float size = floorf(frame.Height() * 0.62f);
		BRect box(frame.left + 2, 0, frame.left + 2 + size, 0);
		box.top = frame.top + floorf((frame.Height() - size) / 2);
		box.bottom = box.top + size;
		return box;
	}

	virtual void DrawItem(BView* owner, BRect frame, bool complete)
	{
		rgb_color background = ui_color(IsSelected()
			? B_LIST_SELECTED_BACKGROUND_COLOR : B_LIST_BACKGROUND_COLOR);
		owner->SetLowColor(background);
		owner->FillRect(frame, B_SOLID_LOW);
		rgb_color text = ui_color(IsSelected()
			? B_LIST_SELECTED_ITEM_TEXT_COLOR : B_LIST_ITEM_TEXT_COLOR);

		if (fKind != kFolder) {
			owner->SetHighColor(mix_color(text, background, 110));
			owner->DrawString(fName, BPoint(frame.left + 4,
				frame.top + fBaseline));
			return;
		}

		BRect box = BoxFrame(frame);
		uint32 flags = 0;
		if (fChecked) {
			flags |= fPartial ? BControlLook::B_PARTIALLY_ACTIVATED
				: BControlLook::B_ACTIVATED;
		}
		if (!fEnabledByParents)
			flags |= BControlLook::B_DISABLED;
		rgb_color base = ui_color(B_PANEL_BACKGROUND_COLOR);
		be_control_look->DrawCheckBox(owner, box, box, base, flags);

		owner->SetHighColor(fEnabledByParents
			? text : mix_color(text, background, 130));
		owner->DrawString(fName, BPoint(box.right
			+ be_control_look->DefaultLabelSpacing(), frame.top + fBaseline));
	}

	folder_kind	fKind;
	BString		fPath;		// "/Pictures/Raw"
	BString		fName;
	bool		fChecked;
	bool		fLoaded;
	bool		fRequested;
	// drawn as it will sync: a folder inside an unchecked one does not
	bool		fEnabledByParents = true;
	// checked, but something inside is not
	bool		fPartial = false;
	float		fBaseline;
};


// #pragma mark -


FoldersView::FoldersView(const char* name)
	:
	BOutlineListView(name, B_SINGLE_SELECTION_LIST),
	fModification(NULL),
	fRootLoaded(false)
{
}


FoldersView::~FoldersView()
{
	delete fModification;
	_Clear();
}


BSize
FoldersView::MinSize()
{
	return BSize(be_plain_font->StringWidth("M") * 20,
		be_plain_font->Size() * 9);
}


void
FoldersView::AttachedToWindow()
{
	BOutlineListView::AttachedToWindow();
}


void
FoldersView::SetModificationMessage(BMessage* message)
{
	delete fModification;
	fModification = message;
}


void
FoldersView::_Clear()
{
	// The outline's items, in any order: none refers to another.
	for (int32 i = FullListCountItems() - 1; i >= 0; i--)
		delete FullListItemAt(i);
	MakeEmpty();
}


void
FoldersView::SetAccount(const char* id, const BStringList& excluded)
{
	_Clear();
	fAccount = id != NULL ? id : "";
	fInitial = excluded;
	fRootLoaded = false;
	if (fAccount.IsEmpty())
		return;
	FolderItem* note = new FolderItem(kPlaceholder, "", B_TRANSLATE(
		"Reading the folders" B_UTF8_ELLIPSIS), 0);
	AddItem(note);
	_Request(NULL);
}


void
FoldersView::_Request(FolderItem* parent)
{
	if (parent != NULL) {
		if (parent->fRequested)
			return;
		parent->fRequested = true;
	}
	BMessage request(kCloudListFolders);
	request.AddString("id", fAccount);
	request.AddString("path", parent != NULL ? parent->fPath.String() : "");
	// The answer comes to MessageReceived() when the service's list is in.
	CloudServer().SendMessage(&request, this);
}


FolderItem*
FoldersView::_FindItem(const char* path) const
{
	for (int32 i = 0; i < FullListCountItems(); i++) {
		FolderItem* item = dynamic_cast<FolderItem*>(FullListItemAt(i));
		if (item != NULL && item->fKind == kFolder && item->fPath == path)
			return item;
	}
	return NULL;
}


bool
FoldersView::_IsEffectivelyChecked(const FolderItem* item) const
{
	// Superitem() is not const, though it changes nothing
	FoldersView* self = const_cast<FoldersView*>(this);
	const BListItem* current = item;
	while (current != NULL) {
		const FolderItem* folder = dynamic_cast<const FolderItem*>(current);
		if (folder != NULL && folder->fKind == kFolder && !folder->fChecked)
			return false;
		current = self->Superitem(current);
	}
	return true;
}


void
FoldersView::_Loaded(BMessage* reply)
{
	if (fAccount != reply->GetString("id", ""))
		return;
	status_t status = reply->GetInt32("error", B_OK);
	BString parentPath(reply->GetString("path", ""));
	while (parentPath.Length() > 0 && parentPath.EndsWith("/"))
		parentPath.Truncate(parentPath.Length() - 1);
	if (parentPath.Length() > 0 && parentPath[0] != '/')
		parentPath.Prepend("/");

	FolderItem* parent = NULL;
	if (!parentPath.IsEmpty()) {
		parent = _FindItem(parentPath);
		if (parent == NULL)
			return;
	}
	// an answer to a question of before the view was filled anew
	if (parent != NULL ? parent->fLoaded : fRootLoaded)
		return;
	if (status == B_CANCELED) {
		if (parent != NULL)
			parent->fRequested = false;
		return;
	}

	// out with what stood in for the list
	int32 count = parent != NULL ? CountItemsUnder(parent, true)
		: FullListCountItems();
	for (int32 i = count - 1; i >= 0; i--) {
		BListItem* item = parent != NULL ? ItemUnderAt(parent, true, i)
			: FullListItemAt(i);
		FolderItem* folder = dynamic_cast<FolderItem*>(item);
		if (folder != NULL && folder->fKind != kFolder) {
			RemoveItem(item);
			delete item;
		}
	}

	uint32 level = parent != NULL ? parent->OutlineLevel() + 1 : 0;
	if (status != B_OK) {
		BString text(reply->GetString("message", ""));
		if (text.IsEmpty())
			text = B_TRANSLATE("The folders could not be read.");
		FolderItem* note = new FolderItem(kNote, "", text, level);
		if (parent != NULL)
			AddUnder(note, parent);
		else
			AddItem(note);
		if (parent != NULL)
			parent->fRequested = false;
		return;
	}
	if (parent != NULL)
		parent->fLoaded = true;
	else
		fRootLoaded = true;

	BStringList names;
	const char* name;
	for (int32 i = 0; reply->FindString("folder", i, &name) == B_OK; i++)
		names.Add(name);
	names.Sort(true);

	if (names.IsEmpty() && parent == NULL) {
		AddItem(new FolderItem(kNote, "", B_TRANSLATE(
			"The account has no folders yet. Files at its top always sync."),
			0));
		return;
	}

	// AddUnder puts an item first among its siblings: last name first
	for (int32 i = names.CountStrings() - 1; i >= 0; i--) {
		BString path(parentPath);
		path << "/" << names.StringAt(i);
		FolderItem* item = new FolderItem(kFolder, path, names.StringAt(i),
			level);
		item->fChecked = !fInitial.HasString(path);
		if (parent != NULL)
			AddUnder(item, parent);
		else
			AddItem(item, 0);
		item->fEnabledByParents = parent == NULL
			|| _IsEffectivelyChecked(parent);
		// what is in it is read when it is opened
		AddUnder(new FolderItem(kPlaceholder, "", B_TRANSLATE(
			"Reading the folders" B_UTF8_ELLIPSIS), level + 1), item);
		Collapse(item);
	}
}


/*!	A checked folder with an unchecked one somewhere inside shows that. */
void
FoldersView::_UpdatePartial()
{
	BStringList excluded;
	GetExcluded(excluded);
	for (int32 i = 0; i < FullListCountItems(); i++) {
		FolderItem* item = dynamic_cast<FolderItem*>(FullListItemAt(i));
		if (item == NULL || item->fKind != kFolder)
			continue;
		BString prefix(item->fPath);
		prefix << "/";
		bool partial = false;
		for (int32 j = 0; j < excluded.CountStrings() && !partial; j++)
			partial = excluded.StringAt(j).StartsWith(prefix);
		if (partial != item->fPartial) {
			item->fPartial = partial;
			InvalidateItem(IndexOf(item));
		}
	}
}


void
FoldersView::MessageReceived(BMessage* message)
{
	// the server's answer to kCloudListFolders
	if (message->what == kCloudListFolders && message->HasInt32("error")) {
		_Loaded(message);
		_UpdatePartial();
		return;
	}
	BOutlineListView::MessageReceived(message);
}


void
FoldersView::ExpandOrCollapse(BListItem* super, bool expand)
{
	BOutlineListView::ExpandOrCollapse(super, expand);
	FolderItem* item = dynamic_cast<FolderItem*>(super);
	if (expand && item != NULL && item->fKind == kFolder && !item->fLoaded)
		_Request(item);
}


void
FoldersView::_Toggle(FolderItem* item)
{
	if (item == NULL || item->fKind != kFolder)
		return;
	// A folder in an unchecked one cannot sync on its own.
	BListItem* super = Superitem(item);
	if (super != NULL
		&& !_IsEffectivelyChecked(dynamic_cast<FolderItem*>(super))) {
		return;
	}
	item->fChecked = !item->fChecked;
	for (int32 i = 0; i < FullListCountItems(); i++) {
		FolderItem* other = dynamic_cast<FolderItem*>(FullListItemAt(i));
		if (other == NULL || other->fKind != kFolder)
			continue;
		BListItem* parent = Superitem(other);
		other->fEnabledByParents = parent == NULL
			|| _IsEffectivelyChecked(dynamic_cast<FolderItem*>(parent));
	}
	_UpdatePartial();
	Invalidate();
	if (fModification != NULL) {
		BMessage copy(*fModification);
		Window()->PostMessage(&copy);
	}
}


void
FoldersView::MouseDown(BPoint where)
{
	int32 index = IndexOf(where);
	FolderItem* item = dynamic_cast<FolderItem*>(ItemAt(index));
	if (item != NULL && item->fKind == kFolder) {
		BRect frame = ItemFrame(index);
		// past the outline's latch, where the item draws its box
		float indent = (item->OutlineLevel() + 1)
			* be_control_look->DefaultItemSpacing();
		frame.left += indent;
		BRect box = item->BoxFrame(frame);
		box.InsetBy(-3, -3);
		if (box.Contains(where)) {
			Select(index);
			_Toggle(item);
			return;
		}
	}
	BOutlineListView::MouseDown(where);
}


void
FoldersView::KeyDown(const char* bytes, int32 numBytes)
{
	if (numBytes == 1 && bytes[0] == B_SPACE) {
		_Toggle(dynamic_cast<FolderItem*>(ItemAt(CurrentSelection())));
		return;
	}
	BOutlineListView::KeyDown(bytes, numBytes);
}


void
FoldersView::GetExcluded(BStringList& excluded) const
{
	excluded.MakeEmpty();
	BStringList seen;
	for (int32 i = 0; i < FullListCountItems(); i++) {
		FolderItem* item = dynamic_cast<FolderItem*>(FullListItemAt(i));
		if (item == NULL || item->fKind != kFolder)
			continue;
		seen.Add(item->fPath);
		// the topmost unchecked folder of a branch says it all
		if (!item->fChecked && item->fEnabledByParents)
			excluded.Add(item->fPath);
	}
	// What was unchecked in folders the tree has not read stays so, unless
	// a folder above it is unchecked now.
	for (int32 i = 0; i < fInitial.CountStrings(); i++) {
		BString path = fInitial.StringAt(i);
		if (seen.HasString(path))
			continue;
		bool covered = false;
		for (int32 j = 0; j < excluded.CountStrings() && !covered; j++) {
			BString prefix = excluded.StringAt(j);
			prefix << "/";
			covered = path.StartsWith(prefix);
		}
		if (!covered)
			excluded.Add(path);
	}
	excluded.Sort();
}


bool
FoldersView::IsModified() const
{
	BStringList now;
	GetExcluded(now);
	BStringList initial(fInitial);
	initial.Sort();
	if (now.CountStrings() != initial.CountStrings())
		return true;
	for (int32 i = 0; i < now.CountStrings(); i++) {
		if (now.StringAt(i) != initial.StringAt(i))
			return true;
	}
	return false;
}
