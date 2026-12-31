/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#include "WindowOverview.h"

#include <algorithm>
#include <math.h>
#include <new>

#include <Message.h>
#include <WindowPrivate.h>

#include "BitmapDrawingEngine.h"
#include "Compositor.h"
#include "CompositorScale.h"
#include "Desktop.h"
#include "DesktopSettings.h"
#include "DesktopTransition.h"
#include "HWInterface.h"
#include "RenderingBuffer.h"
#include "ServerBitmap.h"
#include "ServerFont.h"
#include "ServerWindow.h"
#include "Window.h"
#include "WindowBuffer.h"
#include "Workspace.h"
#include "compositor/GLESCompositor.h"
#include "compositor/VulkanCompositor.h"


static const rgb_color kBackground = {24, 33, 46, 255};
static const bigtime_t kTransitionTime = 190000;


static bool
eligible(Window* window)
{
	return !window->IsHidden() && window->Feel() == B_NORMAL_WINDOW_FEEL
		&& !(window->Flags() & (B_AVOID_FOCUS | B_AVOID_FRONT))
		&& window->TopLayerStackWindow() == window;
}


static bool
available(Desktop* desktop)
{
	if (desktop->IsDirectScreenLocked() || desktop->MouseEventWindow() != NULL)
		return false;

	for (Window* w = desktop->CurrentWindows().LastWindow(); w != NULL;
			w = w->PreviousWindow(desktop->CurrentWorkspace())) {
		if (w->IsHidden())
			continue;
		if (w->IsModal() || w->Feel() == kPasswordWindowFeel
			|| w->Feel() == kWindowScreenFeel || w->Feel() == kMenuWindowFeel)
			return false;
	}
	return true;
}


static Window*
find_window(Desktop* desktop, int32 token)
{
	for (Window* w = desktop->CurrentWindows().LastWindow(); w != NULL;
			w = w->PreviousWindow(desktop->CurrentWorkspace())) {
		if (eligible(w) && w->ServerWindow()->ServerToken() == token)
			return w;
	}
	return NULL;
}


WindowOverview::~WindowOverview()
{
	Close();
}


void
WindowOverview::Close()
{
	atomic_set(&fActive, 0);
	delete fBackdrop;
	fBackdrop = NULL;
	fItems.clear();
	fSpaces.clear();
	fPressed = fPressedSpace = fHoverSpace = -1;
	fDragging = false;
	fDragFrame = BRect();
	fClosing = false;
	fProgress = 0;
	fDirty = true;
}


// Preserve the selection by token, but never hit-test a card or drop
// target left over from a disconnected or rearranged display.
void
WindowOverview::DisplaysChanged()
{
	if (!Active())
		return;
	if (fClosing) {
		Close();
		return;
	}
	fDragging = false;
	fPressed = fHoverSpace = -1;
	fPressedSpace = -2; // Ignore a release from before the change.
	fDragFrame = BRect();
	fItems.clear();
	fSpaces.clear();
	fDirty = true;
}


void
WindowOverview::_Redraw(Desktop* desktop)
{
	fDirty = true;
	RenderingBuffer* buffer = desktop->HWInterface()->DrawingBuffer();
	if (buffer != NULL)
		desktop->GetCompositor()->Composite(BRegion((BRect)buffer->Bounds()));
}


void
WindowOverview::_Activate(Desktop* desktop, int32 token)
{
	Window* window = token >= 0 ? find_window(desktop, token) : NULL;
	if (window != NULL) {
		// Bring the chosen preview to the front without recomputing its
		// grid position when activation changes the desktop's stacking order.
		for (size_t i = 0; i < fItems.size(); i++) {
			if (fItems[i].token == token) {
				std::rotate(fItems.begin(), fItems.begin() + i, fItems.begin() + i + 1);
				break;
			}
		}
		desktop->ActivateWindow(window);
	}
	fDragging = false;
	fDragFrame = BRect();
	if (!fItems.empty() && fProgress > 0) {
		fClosing = true;
		fReturnFrom = fProgress;
		fStart = system_time();
	} else
		Close();
	_Redraw(desktop);
}


void
WindowOverview::_SwitchWorkspace(Desktop* desktop, int32 space)
{
	if (space < 0 || space >= DesktopSettings(desktop).WorkspacesCount())
		return;

	Close();
	_Redraw(desktop);
	desktop->SetWorkspaceAsync(space);
}


void
WindowOverview::_MoveToWorkspace(Desktop* desktop, int32 token, int32 space)
{
	if (space < 0 || space == fWorkspace
		|| space >= DesktopSettings(desktop).WorkspacesCount())
		return;

	Window* window = find_window(desktop, token);
	if (window != NULL) {
		uint32 mask = window->Workspaces() & ~(1u << fWorkspace);
		desktop->SetWindowWorkspaces(window, mask | (1u << space));
	}
}


// Grids can have different origins and column counts. Prefer a card
// straight ahead, then the nearest diagonal one. Tab keeps stacking order.
int32
WindowOverview::_Neighbor(int32 index, int32 character) const
{
	int32 count = fItems.size();
	if (index >= count)
		return 0;
	bool horizontal = character == B_LEFT_ARROW || character == B_RIGHT_ARROW;
	int32 sign = character == B_LEFT_ARROW || character == B_UP_ARROW ? -1 : 1;
	if (!fMultipleDisplays)
		return (index + count + sign * (horizontal ? 1 : fColumns)) % count;

	auto center = [](BRect rect) {
		return BPoint((rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2);
	};
	BPoint origin = center(fItems[index].card);
	int32 best = index;
	float distance = 0;
	for (int32 i = 0; i < count; i++) {
		BPoint offset = center(fItems[i].card) - origin;
		float forward = sign * (horizontal ? offset.x : offset.y);
		if (forward <= 0)
			continue;
		float side = horizontal ? offset.y : offset.x;
		float score = forward * forward + 4 * side * side;
		if (best == index || score < distance) {
			best = i;
			distance = score;
		}
	}
	return best;
}


bool
WindowOverview::Key(Desktop* desktop, BMessage* message, int32 key,
	int32 modifiers, bool toggle)
{
	if (!Active() && !toggle)
		return false;

	if (toggle && message->GetInt32("be:key_repeat", 0) > 0)
		return true;

	if (Active() && (atomic_get(&fCancelled) || desktop->CurrentWorkspace() != fWorkspace
			|| !available(desktop))) {
		Close();
		_Redraw(desktop);
		return false;
	}

	if (fClosing) {
		if (!toggle)
			return false;
		Close();
	}

	if (!Active()) {
		atomic_set(&fCancelled, 0);
		if (!available(desktop))
			return false;
		Window* focus = desktop->FocusWindow();
		fTeam = focus && (modifiers & B_SHIFT_KEY)
			? focus->ServerWindow()->ClientTeam() : -1;
		fSelection = focus ? focus->ServerWindow()->ServerToken() : -1;
		fWorkspace = desktop->CurrentWorkspace();
		fStart = system_time();
		atomic_set(&fActive, 1);
		_Redraw(desktop);
		return true;
	}

	if (message->what != B_KEY_DOWN && message->what != B_UNMAPPED_KEY_DOWN)
		return message->what != B_MODIFIERS_CHANGED;

	int32 count = fItems.size();
	int32 index = 0;
	while (index < count && fItems[index].token != fSelection)
		index++;

	int32 character = message->GetInt32("raw_char", 0);
	if (toggle || character == B_ESCAPE || key == 0x01) {
		_Activate(desktop, -1);
	} else if (character == B_ENTER || character == B_SPACE) {
		_Activate(desktop, fSelection);
	} else if (character >= '0' && character <= '9' && !fDragging
		&& !(modifiers & (B_COMMAND_KEY | B_CONTROL_KEY | B_OPTION_KEY))) {
		// Use the unshifted digit so Shift+number moves just one window.
		if (message->GetInt32("be:key_repeat", 0) == 0) {
			int32 space = character == '0' ? 9 : character - '1';
			if ((modifiers & B_SHIFT_KEY) != 0) {
				if (index < count) {
					_MoveToWorkspace(desktop, fSelection, space);
					_Redraw(desktop);
				}
			} else
				_SwitchWorkspace(desktop, space);
		}
	} else if (count > 0 && !fDragging) {
		switch (character) {
			case B_TAB:
				index += (modifiers & B_SHIFT_KEY) ? -1 : 1;
				break;
			case B_LEFT_ARROW:
			case B_RIGHT_ARROW:
			case B_UP_ARROW:
			case B_DOWN_ARROW:
				index = _Neighbor(index, character);
				break;
			default: return true;
		}
		fSelection = fItems[(index + count) % count].token;
		_Redraw(desktop);
	}
	return true;
}


void
WindowOverview::Mouse(Desktop* desktop, BMessage* message, BPoint where)
{
	if (atomic_get(&fCancelled) || desktop->CurrentWorkspace() != fWorkspace
		|| !available(desktop)) {
		Close();
		_Redraw(desktop);
		return;
	}
	if (fClosing)
		return;
	where.x *= fScale;
	where.y *= fScale;
	int32 token = -1;
	for (const Item& item : fItems) {
		if (item.card.Contains(where))
			token = item.token;
	}
	int32 space = -1;
	for (const Space& target : fSpaces) {
		if (target.frame.Contains(where))
			space = target.index;
	}

	if (message->what == B_MOUSE_DOWN) {
		fPressed = token;
		fPressedSpace = space;
		fDown = where;
		fDragging = false;
	} else if (message->what == B_MOUSE_UP) {
		if (fDragging) {
			_MoveToWorkspace(desktop, fPressed, space);
			fDragging = false;
			fPressed = fPressedSpace = -1;
			_Redraw(desktop);
		} else if (token == fPressed && space == fPressedSpace) {
			if (space >= 0)
				_SwitchWorkspace(desktop, space);
			else
				_Activate(desktop, token);
		} else
			fPressed = fPressedSpace = -1;
		return;
	}

	bool drag = fPressed >= 0 && (fDragging
		|| fabsf(where.x - fDown.x) + fabsf(where.y - fDown.y) > 8 * fScale);
	bool moved = drag && where != fDragPoint;
	fDragPoint = where;
	if (drag != fDragging || space != fHoverSpace
		|| (!drag && token >= 0 && token != fSelection)) {
		if (!drag && token >= 0)
			fSelection = token;
		fDragging = drag;
		fHoverSpace = space;
		_Redraw(desktop);
	} else if (moved && fDragFrame.IsValid()) {
		// Wake the compositor without rebuilding the cached grid.
		desktop->GetCompositor()->Composite(BRegion(fDragFrame));
	}
}


static BRect
drag_frame(BRect source, BPoint point, float scale, int32 width, int32 height)
{
	// Stay below the pointer, leaving the drop target visible. The CPU
	// scaler writes directly to the destination, so keep every edge inside.
	int32 w = source.IntegerWidth() + 1;
	int32 h = source.IntegerHeight() + 1;
	float zoom = std::min(1.0f, std::min(std::min(180 * scale, width / 4.0f) / w,
		std::min(120 * scale, height / 4.0f) / h));
	w = std::max(1, int32(w * zoom));
	h = std::max(1, int32(h * zoom));
	int32 x = std::max(0, std::min(width - w, int32(point.x) - w / 2));
	int32 y = std::max(0, std::min(height - h, int32(point.y + 16 * scale)));
	return BRect(x, y, x + w - 1, y + h - 1);
}


bool
WindowOverview::Prepare(Desktop* desktop, RenderingBuffer* target,
	std::vector<Window*>& windows, BRegion& damage, bool force)
{
	if (atomic_get(&fCancelled) || desktop->CurrentWorkspace() != fWorkspace
		|| !available(desktop))
		return false;

	float t = std::min(1.0f, float(system_time() - fStart) / kTransitionTime);
	if (!(DesktopSettings(desktop).CompositorEffects() & kAnimatePreviews))
		t = 1;
	float remaining = (1 - t) * (1 - t) * (1 - t);
	float scale = desktop->HWInterface()->RenderScaleFactor();
	if (fClosing) {
		if (t >= 1 || fScale != scale || fWidth != (int32)target->Width()
			|| fHeight != (int32)target->Height())
			return false;

		// Keep the last grid fixed and re-resolve every source under the
		// desktop lock. If a window disappears, resume normal composition.
		for (Item& item : fItems) {
			Window* window = find_window(desktop, item.token);
			if (!window || !window->IsBufferReady())
				return false;
			const WindowBuffer& buffer = window->BufferInterface()->Buffer();
			item.source = window->CompositeRegion().Frame() & buffer.Frame();
			if (!item.source.IsValid() || buffer.InitCheck() != B_OK)
				return false;
			item.changed = true;
			windows.push_back(window);
		}
		fProgress = fReturnFrom * remaining;
		damage.Set((BRect)target->Bounds());
		return true;
	}

	if (fWidth != (int32)target->Width() || fHeight != (int32)target->Height()
		|| fScale != scale) {
		fWidth = target->Width();
		fHeight = target->Height();
		fScale = scale;
		fDirty = true;
	}

	bool selected = false;
	BRect dragSource;
	for (Window* w = desktop->CurrentWindows().LastWindow(); w != NULL;
			w = w->PreviousWindow(fWorkspace)) {
		if (!eligible(w) || !w->IsBufferReady()
			|| (fTeam >= 0 && fTeam != w->ServerWindow()->ClientTeam()))
			continue;
		const WindowBuffer& buffer = w->BufferInterface()->Buffer();
		BRect source = w->CompositeRegion().Frame() & buffer.Frame();
		if (!source.IsValid() || buffer.InitCheck() != B_OK)
			continue;

		int32 token = w->ServerWindow()->ServerToken();
		selected |= token == fSelection;
		if (fDragging && token == fPressed)
			dragSource = source;
		size_t index = windows.size();
		windows.push_back(w);
		if (index == fItems.size())
			fItems.push_back(Item());
		Item& item = fItems[index];
		uint64 revision = w->BufferInterface()->Revision();
		item.changed = revision != item.revision || w->EffectsRevision() != item.effects;
		item.effects = w->EffectsRevision();
		item.revision = revision;
		if (item.token != token || item.source != source || item.title != w->Title()) {
			item.token = token;
			item.source = source;
			item.title = w->Title();
			fDirty = true;
		}
	}
	if (!selected && !windows.empty())
		fSelection = fItems.front().token;
	if (windows.size() != fItems.size()) {
		fItems.resize(windows.size());
		fDirty = true;
	}

	if (fDragging && !dragSource.IsValid()) {
		// The window disappeared during the drag.
		fDragging = false;
		fPressed = -1;
		fDirty = true;
	}
	if (fDirty || fSpaceCount != DesktopSettings(desktop).WorkspacesCount()) {
		if (!_Layout(desktop, windows))
			return false;
		fDirty = false;
		fRevision++;
		force = true;
	}
	// After the transition, only redraw previews with new content. A
	// failed direct present must force a redraw even at the same revision.
	force |= Animating();
	if (force)
		damage.Set((BRect)target->Bounds());
	for (Item& item : fItems) {
		item.changed |= force;
		if (item.changed && !force)
			damage.Include(item.preview);
	}
	BRect dragFrame;
	if (fDragging) {
		// Keep the workspace numbers visible even at the very top edge.
		BPoint point = fDragPoint;
		BRect bounds(0, 0, fWidth - 1, fHeight - 1);
		const DisplayInfo* display = desktop->Displays().DisplayNearest(
			BPoint(point.x / scale, point.y / scale));
		if (display && fMultipleDisplays)
			bounds = bounds & compositor_pixels(display->frame, scale);
		if (!bounds.IsValid())
			return false;
		for (const Space& target : fSpaces) {
			if (bounds.Contains(target.frame))
				point.y = std::max(point.y, target.frame.bottom);
		}
		dragFrame = drag_frame(dragSource, point - bounds.LeftTop(), scale,
			bounds.IntegerWidth() + 1, bounds.IntegerHeight() + 1);
		dragFrame.OffsetBy(bounds.LeftTop());
	}

	// Restore the previews under the old and new positions. The thumbnail
	// is translucent, so repaint its background before blending it again.
	if (fDragging && !force && (dragFrame != fDragFrame || damage.CountRects() > 0)) {
		if (fDragFrame.IsValid())
			damage.Include(fDragFrame);
		damage.Include(dragFrame);
		for (Item& item : fItems) {
			if (damage.Intersects(item.preview)) {
				item.changed = true;
				damage.Include(item.preview);
			}
		}
	}
	fDragFrame = dragFrame;
	fProgress = windows.empty() ? 1.0f : 1 - remaining;
	return true;
}


static BRect
box(int32 x, int32 y, int32 width, int32 height)
{
	return BRect(x, y, x + width - 1, y + height - 1);
}


bool
WindowOverview::_Layout(Desktop* desktop, const std::vector<Window*>& windows)
{
	if (fBackdrop == NULL)
		fBackdrop = new(std::nothrow) BitmapDrawingEngine();
	if (!fBackdrop || fBackdrop->SetSize(fWidth, fHeight) != B_OK)
		return false;

	rgb_color desktopColor = desktop->CurrentBackgroundColor();
	fDesktopColor = 0xff000000u | (desktopColor.red << 16)
		| (desktopColor.green << 8) | desktopColor.blue;
	const BRect bounds = box(0, 0, fWidth, fHeight);
	fBackdrop->SetDrawingMode(B_OP_COPY);
	fBackdrop->FillRect(bounds, kBackground);
	fSpaces.clear();
	fSpaceCount = DesktopSettings(desktop).WorkspacesCount();

	// Pick the display containing the largest part of each window. Keep
	// fItems in the same order as windows for drawing and activation.
	const DisplayLayout& layout = desktop->Displays();
	fMultipleDisplays = layout.SoleEnabledIndex() < 0;
	std::vector<Item*> items;
	if (!fMultipleDisplays) {
		for (Item& item : fItems)
			items.push_back(&item);
		return _LayoutDisplay(desktop, bounds, items);
	}

	std::vector<const DisplayInfo*> owners;
	for (Window* window : windows)
		owners.push_back(layout.DisplayFor(window->Frame()));
	for (int32 i = 0; i < layout.CountDisplays(); i++) {
		const DisplayInfo* display = layout.DisplayAt(i);
		if (!display->IsEnabled() || display->IsMirror())
			continue;
		BRect frame = compositor_pixels(display->frame, fScale) & bounds;
		items.clear();
		for (size_t j = 0; j < owners.size(); j++) {
			if (owners[j] == display)
				items.push_back(&fItems[j]);
		}
		if (!frame.IsValid() || !_LayoutDisplay(desktop, frame, items))
			return false;
	}
	return !fSpaces.empty();
}


bool
WindowOverview::_LayoutDisplay(Desktop* desktop, BRect display,
	const std::vector<Item*>& items)
{
	int32 displayWidth = display.IntegerWidth() + 1;
	int32 displayHeight = display.IntegerHeight() + 1;
	BitmapDrawingEngine& engine = *fBackdrop;
	DesktopSettings settings(desktop);
	ServerFont font;
	settings.GetDefaultPlainFont(font);
	font.SetSize(font.Size() * fScale);
	font_height metrics;
	font.GetHeight(metrics);
	int32 unit = ceilf(metrics.ascent + metrics.descent);
	int32 gap = std::max(4, unit / 2);
	int32 border = std::max(2, unit / 7);

	const rgb_color background = kBackground;
	const rgb_color card = {41, 54, 71, 255};
	const rgb_color accent = {255, 206, 67, 255};
	const rgb_color text = {235, 241, 249, 255};
	const rgb_color muted = {178, 196, 216, 255};

	engine.SetDrawingMode(B_OP_COPY);
	engine.SetFont(font);

	auto label = [&](BString title, BRect rect, rgb_color ink, rgb_color paper) {
		if (rect.Width() < unit || rect.Height() < unit - 1)
			return;
		font.TruncateString(&title, B_TRUNCATE_END, rect.Width());
		float width = font.StringWidth(title.String(), title.Length());
		engine.SetHighColor(ink);
		engine.SetLowColor(paper);
		engine.DrawString(title.String(), title.Length(),
			BPoint(roundf((rect.left + rect.right - width) / 2),
				roundf((rect.top + rect.bottom + metrics.ascent - metrics.descent) / 2)));
	};

	// A workspace is represented by its desktop color and window positions.
	// Wrap on smaller displays so each number stays readable.
	int32 count = fSpaceCount;
	if (count < 1 || unit <= 0)
		return false;
	int32 across = std::min(count, std::max(1, (displayWidth - 2 * gap) / (5 * unit)));
	int32 rows = (count + across - 1) / across;
	int32 step = std::min(9 * unit, (displayWidth - gap) / across);
	int32 height = std::min(step * 5 / 8, displayHeight / (4 * rows));
	if (height < unit + gap)
		return false;
	for (int32 i = 0; i < count; i++) {
		int32 row = i / across;
		int32 start = (displayWidth - std::min(across, count - row * across) * step) / 2;
		BRect rect = box(display.left + start + (i % across) * step + gap / 2,
			display.top + unit + row * (height + gap), step - gap, height);
		fSpaces.push_back({rect, i});
		bool active = i == fWorkspace;
		if (active || fHoverSpace == i) {
			engine.FillRect(rect.InsetByCopy(-border, -border),
				fHoverSpace == i ? text : accent);
		}

		Workspace workspace(*desktop, i, true);
		engine.FillRect(rect, workspace.Color());
		Window* window;
		BPoint point;
		while (workspace.GetNextWindow(window, point) == B_OK) {
			if (!eligible(window))
				continue;
			if (point == kInvalidWindowPosition)
				point = window->Frame().LeftTop();
			BRect frame = compositor_pixels(window->Frame().OffsetToCopy(point), fScale);
			BRect mini(rect.left + floorf(frame.left * rect.Width() / fWidth),
				rect.top + floorf(frame.top * rect.Height() / fHeight),
				rect.left + floorf(frame.right * rect.Width() / fWidth),
				rect.top + floorf(frame.bottom * rect.Height() / fHeight));
			mini = mini & rect;
			if (!mini.IsValid())
				continue;
			engine.FillRect(mini, muted);
			engine.StrokeRect(mini, card);
		}
		BRect badge = box(rect.left, rect.bottom - unit - gap + 1,
			2 * unit, unit + gap);
		engine.FillRect(badge, active ? accent : card);
		BString number;
		number << i + 1;
		label(number, badge, active ? background : text, active ? accent : card);
	}

	int32 top = unit + rows * (height + gap) + gap;
	int32 room = displayHeight - top - 3 * unit;
	BRect footer = box(display.left + unit, display.bottom + 1 - 3 * unit,
		displayWidth - 2 * unit, 3 * unit);
	int32 n = items.size();
	if (n == 0) {
		label("No windows here", box(display.left, display.top + top, displayWidth, room),
			text, background);
		label("Click a workspace or press its number     •     Esc to cancel",
			footer, muted, background);
		return true;
	}
	float best = 0;
	for (int32 columns = 1; columns <= n; columns++) {
		int32 lines = (n + columns - 1) / columns;
		float score = std::min(displayWidth / (1.5f * columns),
			float(room / lines - 2 * unit));
		if (score > best) {
			fColumns = columns;
			best = score;
		}
	}
	int32 cellWidth = (displayWidth - 2 * gap) / fColumns;
	int32 cellHeight = room / ((n + fColumns - 1) / fColumns);
	if (best <= 0 || cellWidth < 4 * unit || cellHeight < 4 * unit)
		return false;
	// Paint the shadow into the cached backdrop. Only the perimeter
	// needs softening, and no blur pass is needed on animation frames.
	auto rounded = [&](BRect rect, float radius, rgb_color color) {
		engine.SetHighColor(color);
		engine.DrawRoundRect(rect, radius, radius, true);
	};
	int32 radius = gap + border;
	for (int32 i = 0; i < n; i++) {
		Item& item = *items[i];
		int32 row = i / fColumns;
		int32 inRow = std::min(fColumns, n - row * fColumns);
		int32 x = display.left + (displayWidth - inRow * cellWidth) / 2
			+ (i % fColumns) * cellWidth;
		BRect cell = box(x, display.top + top + row * cellHeight, cellWidth, cellHeight);
		int32 w = item.source.IntegerWidth() + 1;
		int32 h = item.source.IntegerHeight() + 1;
		float zoom = std::min(1.0f, std::min((cellWidth - 4.0f * gap) / w,
			(cellHeight - 4.0f * gap - 2 * unit) / h));
		int32 pw = std::max(1, int32(w * zoom));
		int32 ph = std::max(1, int32(h * zoom));
		item.preview = box(x + (cellWidth - pw) / 2,
			cell.top + (cellHeight - ph - 2 * unit) / 2, pw, ph);
		int32 width = std::max(pw + 2 * gap, std::min(16 * unit, cellWidth - 2 * gap));
		item.card = box(x + (cellWidth - width) / 2, item.preview.top - gap,
			width, ph + 2 * gap + 2 * unit);
		bool selected = item.token == fSelection;
		BRect outer = item.card;
		int32 curve = radius;
		if (selected) {
			outer.InsetBy(-border, -border);
			curve += border;
		}
		int32 offset = gap / 2;
		BRect shadow = outer.OffsetByCopy(0, offset);
		int32 spread = gap - border;
		engine.SetPenSize(2);
		for (int32 d = spread; d >= -offset; d--) {
			float strength = 1 - float(std::max(d, 0)) / spread;
			float k = 1 - 0.7f * strength * strength;
			rgb_color shade = {uint8(background.red * k), uint8(background.green * k),
				uint8(background.blue * k), 255};
			engine.SetHighColor(shade);
			engine.DrawRoundRect(shadow.InsetByCopy(-d, -d), curve + d, curve + d, false);
		}
		engine.SetPenSize(1);
		rounded(outer, curve, selected ? accent : card);
		BRect caption = item.card;
		caption.top = caption.bottom - 2 * unit + 1;
		if (selected) {
			BRect inset = item.card;
			inset.bottom = caption.top + radius;
			rounded(inset, radius, card);
			BRect join = caption;
			join.bottom = inset.bottom;
			engine.FillRect(join, accent);
		}
		label(item.title, caption.InsetByCopy(gap, 0), selected ? background : text,
			selected ? accent : card);
	}

	BString hint("Number to switch     •     Shift+number to move     •     Enter to activate"
		"     •     Esc to cancel");
	if (fDragging) {
		if (fHoverSpace >= 0 && fHoverSpace != fWorkspace)
			hint.SetTo("Release to move to workspace ") << fHoverSpace + 1;
		else
			hint = "Drag to another workspace     •     Release here to cancel";
	}
	label(hint, footer, fDragging ? accent : muted, background);
	return true;
}


bool
WindowOverview::Draw(RenderingBuffer* target, const std::vector<Window*>& windows,
	const BRegion& damage, VulkanCompositor* gpu, uint32& commands, GLESCompositor* gl)
{
	typedef VulkanCompositor GPU;
	UtilityBitmap* bitmap = fBackdrop->Bitmap();
	uint32 alpha = uint32(255 * fProgress + 0.5f);
	if (gl) {
		BRect frame(0, 0, fWidth - 1, fHeight - 1);
		if (!gl->Surface(INT64_MAX, frame, bitmap->Bits(), bitmap->BytesPerRow(),
				fRevision, 0, BRect()))
			return false;
		if (alpha == 255) {
			if (!gl->Window(damage, 255))
				return false;
		} else {
			// The transition updates the entire desktop.
			rgb_color color = {uint8(fDesktopColor >> 16), uint8(fDesktopColor >> 8),
				uint8(fDesktopColor), 255};
			if (!gl->Fill(damage, color) || !gl->Scale(frame, frame, alpha))
				return false;
		}
	} else if (gpu != NULL) {
		VulkanSourcePlan plan(*gpu);
		plan.Add(UINT64_MAX, fWidth, fHeight);
		uint64 pixels = uint64(fWidth) * fHeight;
		for (Window* window : windows) {
			const WindowBuffer& buffer = window->BufferInterface()->Buffer();
			BRect frame = buffer.Frame();
			plan.Add(buffer.Area(), frame.IntegerWidth() + 1, frame.IntegerHeight() + 1);
			pixels += uint64(frame.IntegerWidth() + 1) * (frame.IntegerHeight() + 1);
		}
		GPU::Draw base = {};
		base.op = GPU::WINDOW;
		base.pitch = fWidth;
		base.alpha = alpha;
		if (!gpu->FitsDesktopFrame(uint64(fWidth) * fHeight, pixels)
			|| !gpu->Begin(fWidth, fHeight, pixels, false, &plan)
			|| !gpu->Surface(UINT64_MAX, fRevision, bitmap->Bits(), fWidth, fHeight,
				bitmap->BytesPerRow(), base.offset))
			return false;
		if (alpha < 255) {
			// A transition always covers the complete output.
			GPU::Draw fill = base;
			fill.op = GPU::FILL;
			fill.color = fDesktopColor;
			if (!gpu->Dispatch(fill))
				return false;
			commands++;
			gpu->Barrier();
		}
		for (int32 i = 0; i < damage.CountRects(); i++) {
			BRect r = damage.RectAt(i);
			GPU::Draw rect = base;
			rect.x = r.left;
			rect.y = r.top;
			rect.width = r.IntegerWidth() + 1;
			rect.height = r.IntegerHeight() + 1;
			rect.offset += rect.y * rect.pitch + rect.x;
			if (++commands > 2048 || !gpu->Dispatch(rect))
				return false;
		}
		gpu->Barrier();
	} else {
		for (int32 i = 0; i < damage.CountRects(); i++) {
			clipping_rect r = damage.RectAtInt(i);
			for (int32 y = r.top; y <= r.bottom; y++) {
				const uint32* src = (const uint32*)(bitmap->Bits()
					+ y * bitmap->BytesPerRow());
				uint32* dst = (uint32*)((uint8*)target->Bits()
					+ y * target->BytesPerRow());
				if (alpha == 255) {
					memcpy(dst + r.left, src + r.left, (r.right - r.left + 1) * 4);
					continue;
				}
				const uint32 mask = 0x00ff00ff;
				uint32 backRB = (fDesktopColor & mask) * (256 - alpha);
				uint32 backG = (fDesktopColor & 0xff00) * (256 - alpha);
				for (int32 x = r.left; x <= r.right; x++) {
					uint32 rb = (src[x] & mask) * alpha + backRB;
					uint32 g = (src[x] & 0xff00) * alpha + backG;
					dst[x] = 0xff000000 | ((rb >> 8) & mask) | ((g >> 8) & 0xff00);
				}
			}
		}
	}

	int32 dragged = -1;
	for (int32 i = int32(windows.size()) - 1; i >= 0; i--) {
		const Item& item = fItems[i];
		if (fDragging && item.token == fPressed)
			dragged = i;
		if (!item.changed)
			continue;
		const BRect& src = item.source;
		const BRect& dst = item.preview;
		BRect start = src & box(0, 0, fWidth, fHeight);
		if (!start.IsValid())
			start = dst;
		auto mix = [&](float a, float b) {
			return roundf(a + (b - a) * fProgress);
		};
		BRect to(mix(start.left, dst.left), mix(start.top, dst.top),
			mix(start.right, dst.right), mix(start.bottom, dst.bottom));
		uint8 opacity = dragged == i ? 128 : 255;
		if (!DesktopTransition::DrawWindow(target, windows[i], src, to, opacity, gpu,
				commands, NULL, gl))
			return false;
	}
	if (dragged >= 0) {
		return DesktopTransition::DrawWindow(target, windows[dragged], fItems[dragged].source,
			fDragFrame, 232, gpu, commands, NULL, gl);
	}
	return true;
}
