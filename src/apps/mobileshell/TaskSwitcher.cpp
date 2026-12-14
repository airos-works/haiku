/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */


#include "TaskSwitcher.h"

#include "Glyphs.h"
#include "Theme.h"

#include <AffineTransform.h>
#include <Application.h>
#include <Bitmap.h>
#include <MessageRunner.h>
#include <MobileKit.h>
#include <NodeInfo.h>
#include <Roster.h>
#include <Screen.h>
#include <WindowInfo.h>

#include <algorithm>
#include <math.h>


using Theme::S;
using Theme::F;


#define kIcon S(96)
#define kTitleHeight S(48)
#define kTarget BMobileKit::TargetSize()

static const bigtime_t kPreviewTimeout = 150000;


TaskSwitcherView::TaskSwitcherView(BRect frame)
	:
	OverlayView(frame, "task switcher")
{
}


TaskSwitcherView::~TaskSwitcherView() = default;


// Keep stack order across activation, minimization, and rotation. A server
// token can come back as an unrelated window, even in the same application.
void
TaskSwitcherView::Update(const std::vector<TrackedWindow>& windows, int front)
{
	bool changed = false;
	for (auto it = fCards.begin(); it != fCards.end();) {
		auto found = std::find_if(windows.begin(), windows.end(), [&](const TrackedWindow& w) {
			return w.token == it->first && w.messenger == it->second.window;
		});
		if (found != windows.end()) {
			++it;
			continue;
		}
		if (it->first == fPressed || it->first == fFlying || it->first == fPressedUndo)
			_Cancel();
		fStacks.Remove(it->first);
		it = fCards.erase(it);
		changed = true;
	}

	for (const TrackedWindow& window : windows) {
		Card& card = fCards[window.token];
		if (fStacks.Group(window.token) < 0) {
			card.window = window.messenger;
			card.mobile = window.mobile;
			app_info info;
			if (be_roster->GetRunningAppInfo(window.team, &info) == B_OK) {
				card.signature = info.signature;
				card.signature.ToLower();
				card.icon.reset(new BBitmap(BRect(0, 0, kIcon - 1, kIcon - 1), B_RGBA32));
				if (BNodeInfo::GetTrackerIcon(&info.ref, card.icon.get(),
						(icon_size)kIcon) != B_OK)
					card.icon.reset();
			}
			// A secondary window or an application launched by the front
			// application belongs with its opener. Home launches stand alone.
			int parent = -1;
			if (window.mobile && fCards.count(fFront)) {
				team_id opener = fCards.at(fFront).window.Team();
				team_info team;
				if (window.team == opener || (get_team_info(window.team, &team) == B_OK
					&& team.parent == opener))
					parent = fFront;
			}
			fStacks.Add(window.token, parent);
			changed = true;
		}
		changed |= card.title != window.title;
		card.title = window.title;
		card.windowFrame = window.frame;
		if (front == window.token && card.pending && Window()->IsHidden()) {
			card.pending = 0;
			changed = true;
		}
	}
	fFront = front;
	if (front >= 0 && Window()->IsHidden())
		fFocus = front;
	if (!changed)
		return;
	if (!Window()->IsHidden())
		Render();
}


void
TaskSwitcherView::Open(const BBitmap* wallpaper)
{
	_Cancel();
	for (auto& entry : fCards) {
		if (!entry.second.preview)
			_Capture(entry.first, entry.second.windowFrame, true);
	}
	Prepare(wallpaper);
	static_cast<OverlayWindow*>(Window())->Open(this, true);
	StartAnimation(true);
}


void
TaskSwitcherView::Close()
{
	_Cancel();
	StartAnimation(false);
}


void
TaskSwitcherView::AnimationDone(bool opened)
{
	if (!opened)
		_Cancel();
	OverlayView::AnimationDone(opened);
}


void
TaskSwitcherView::_Cancel()
{
	fGesture = Idle;
	fPressed = -1;
	fFlying = -1;
	fEdge = 0;
	fOffset = fLift = 0;
	fTimer.reset();
}


/*!	The window as it looks now, at the size of its card's preview. */
void
TaskSwitcherView::Capture(const TrackedWindow& window)
{
	Card& card = fCards[window.token];
	if (card.window != window.messenger) {
		if (window.token == fPressed || window.token == fFlying || window.token == fPressedUndo)
			_Cancel();
		card = Card();
		card.window = window.messenger;
		fStacks.Remove(window.token);
	}
	_Capture(window.token, window.frame, window.minimized);
}


bool
TaskSwitcherView::_Capture(int token, BRect frame, bool minimized)
{
	Card& card = fCards.at(token);
	if (!frame.IsValid())
		return false;
	BRect whole = frame.OffsetToCopy(B_ORIGIN);
	BBitmap source(whole, B_RGB32);
	bool drawn = false;
	if (source.InitCheck() != B_OK || BPrivate::read_window_thumbnail(token,
			&source, minimized ? 40000 : kPreviewTimeout, &drawn) != B_OK) {
		return false;
	}
	if (!drawn && (minimized
		|| BScreen(Window()).ReadBitmap(&source, false, &frame) != B_OK))
		return false;

	float scale = std::min(1.0f, 1024.0f / (std::max(whole.Width(),
		whole.Height()) + 1));
	BRect bounds(0, 0, std::max(1.0f, roundf((whole.Width() + 1) * scale)) - 1,
		std::max(1.0f, roundf((whole.Height() + 1) * scale)) - 1);
	BBitmap* preview = new BBitmap(bounds, B_BITMAP_ACCEPTS_VIEWS, B_RGB32);
	if (preview->InitCheck() != B_OK || !preview->Lock()) {
		delete preview;
		return false;
	}
	BView* view = new BView(bounds, "thumbnail", B_FOLLOW_NONE, 0);
	preview->AddChild(view);
	view->DrawBitmap(&source, whole, bounds, B_FILTER_BITMAP_BILINEAR);
	view->Sync();
	preview->Unlock();
	card.preview.reset(preview);
	return true;
}


// Refresh one visible preview per pulse. Never sample the screen under
// Card view or interrupt manipulation to wait on an application.
void
TaskSwitcherView::_RefreshPreview()
{
	if (Window()->IsHidden() || fGesture != Idle || fTimer || Progress() < 1)
		return;
	for (size_t i = 0; i < fPaint.size(); i++) {
		int token = fPaint[fRefresh++ % fPaint.size()];
		Card& card = fCards.at(token);
		if (!card.frame.Intersects(Bounds()))
			continue;
		if (_Capture(token, card.windowFrame, true))
			Render();
		break;
	}
}


void
TaskSwitcherView::SetBadge(const char* signature, const char* badge)
{
	BString key(signature);
	key.ToLower();
	if (badge[0] != 0)
		fBadges[key] = badge;
	else
		fBadges.erase(key);
	if (!Window()->IsHidden())
		Render();
}


std::vector<int>
TaskSwitcherView::_Order() const
{
	std::vector<int> order;
	for (const auto& group : fStacks.Groups()) {
		for (int token : group) {
			if (!fCards.at(token).pending || token == fFlying)
				order.push_back(token);
		}
	}
	return order;
}


int32
TaskSwitcherView::Adjacent(int direction) const
{
	auto order = _Order();
	if (order.empty())
		return -1;
	int index = std::find(order.begin(), order.end(), fFocus) - order.begin();
	int count = order.size();
	for (int step = 1; step <= count; step++) {
		int token = order[(index + direction * step + count) % count];
		if (fCards.at(token).mobile)
			return token;
	}
	return -1;
}


void
TaskSwitcherView::_Layout()
{
	auto previous = std::find(fOrder.begin(), fOrder.end(), fFocus) - fOrder.begin();
	fOrder = _Order();
	fPaint.clear();
	fUndo = -1;
	fHandle = BRect();
	for (const auto& entry : fCards) {
		if (entry.second.pending > 0 && (fUndo < 0
			|| entry.second.pending > fCards.at(fUndo).pending))
			fUndo = entry.first;
	}

	BRect bounds = Bounds();
	float center = floorf(bounds.Width() / 2);
	float bar = kTarget + S(20);
	fUndoFrame = BRect(std::max(S(8), center - S(200)), S(6),
		std::min(bounds.right - S(8), center + S(200)), bar - S(14));
	if (fOrder.empty()) {
		fFocus = -1;
		return;
	}

	int count = fOrder.size();
	auto selected = std::find(fOrder.begin(), fOrder.end(), fFocus);
	if (selected == fOrder.end()) {
		fFocus = fOrder[std::min((int)previous, count - 1)];
		selected = std::find(fOrder.begin(), fOrder.end(), fFocus);
	}
	int focus = selected - fOrder.begin();
	int group = fStacks.Group(fFocus);
	bool editing = fGesture == Drag;
	float aspect = bounds.Width() / (bounds.Height() + Theme::LauncherHeight());
	float height = std::max(kTarget + kTitleHeight, bounds.Height() - 2 * bar);
	float width = floorf(std::min(bounds.Width() * (editing ? 0.36f : 0.68f),
		std::max(bounds.Width() * 0.54f, (height - kTitleHeight) * aspect)));
	height = floorf(std::min(height, width / aspect + kTitleHeight));
	if (!editing) {
		width += roundf((bounds.Width() - width) * (1 - Progress()));
		height += roundf((bounds.Height() - height) * (1 - Progress()));
	}
	float top = floorf((bounds.Height() - height) / 2);

	// Left and right wings of the fan. More distant cards go down first,
	// so the exposed strip of every neighbour is a real hit target.
	float stride = width + (editing ? bounds.Width() * 0.065f : S(24));
	float spread = std::min(width * 0.42f,
		std::max(kTarget + S(8), bounds.Width() * 0.105f));
	int members = 1;
	for (int direction : {-1, 1}) {
		float x = center + fOffset;
		int depth = 0;
		for (int i = focus + direction; i >= 0 && i < count; i += direction) {
			int token = fOrder[i];
			bool same = fStacks.Group(token) == fStacks.Group(fOrder[i - direction]);
			depth = same ? depth + 1 : 0;
			if (fStacks.Group(token) == group)
				members++;
			x += direction * (same ? spread : stride);
			Card& card = fCards.at(token);
			card.frame = BRect(0, 0, width - 1, height - 1);
			card.frame.OffsetTo(roundf(x - width / 2), top + std::min(depth, 3) * S(6));
			card.angle = direction * std::min(depth, 3) * 0.048f;
		}
	}
	Card& card = fCards.at(fFocus);
	card.frame = BRect(0, 0, width - 1, height - 1);
	card.frame.OffsetTo(roundf(center + fOffset - width / 2), top);
	card.angle = 0;
	if (members > 1) {
		float half = std::min(center - S(8), S(128));
		fHandle = BRect(center - half, bounds.bottom - bar + S(10),
			center + half, bounds.bottom - S(10));
	}
	for (int i = 0; i < focus; i++)
		fPaint.push_back(fOrder[i]);
	for (int i = count - 1; i >= focus; i--)
		fPaint.push_back(fOrder[i]);
}


BRect
TaskSwitcherView::_CloseFrame(const Card& card) const
{
	BRect frame = card.frame;
	frame.left = frame.right - kTarget;
	frame.top = frame.bottom - kTarget;
	return frame;
}


static BPoint
unrotate(BPoint point, BRect frame, float angle)
{
	BPoint origin((frame.left + frame.right) / 2, frame.bottom);
	BPoint delta = point - origin;
	return origin + BPoint(delta.x * cosf(angle) + delta.y * sinf(angle),
		delta.y * cosf(angle) - delta.x * sinf(angle));
}


int
TaskSwitcherView::_Hit(BPoint where) const
{
	for (auto it = fPaint.rbegin(); it != fPaint.rend(); ++it) {
		const Card& card = fCards.at(*it);
		if (card.frame.Contains(unrotate(where, card.frame, card.angle)))
			return *it;
	}
	return -1;
}


bool
TaskSwitcherView::_Moving(int token) const
{
	return token == fPressed || (fWhole && fStacks.Group(token) == fStacks.Group(fPressed));
}


TaskSwitcherView::Drop
TaskSwitcherView::_DropAt(BPoint where) const
{
	if (!Bounds().Contains(where))
		return {};
	Drop nearest;
	float distance = INFINITY;
	for (auto it = fPaint.rbegin(); it != fPaint.rend(); ++it) {
		const Card& card = fCards.at(*it);
		BPoint point = unrotate(where, card.frame, card.angle);
		float dx = point.x - (card.frame.left + card.frame.right) / 2;
		if (card.frame.Contains(point)) {
			if (_Moving(*it))
				return {};
			return {*it, true, dx >= 0};
		}
		if (fabsf(dx) < distance) {
			distance = fabsf(dx);
			nearest = {*it, false, dx >= 0};
		}
	}
	return nearest;
}


void
TaskSwitcherView::_Edge()
{
	int edge = 0;
	if (fPoint.x < S(32) && fFocus != fOrder.front())
		edge = -1;
	if (fPoint.x > Bounds().right - S(32) && fFocus != fOrder.back())
		edge = 1;
	if (edge && fEdge != edge) {
		BMessage tick('tEdg');
		tick.SetInt64("down", fDownTime);
		tick.SetInt32("edge", edge);
		BMessageRunner::StartSending(BMessenger(this), &tick, 480000, 1);
	}
	fEdge = edge;
}


void
TaskSwitcherView::_Settle(float offset)
{
	fTimer.reset();
	fOffset = 0;
	if (fabsf(offset) > 1 && !BMobileKit::ReduceMotion()) {
		fStart = system_time();
		fFrom = fOffset = offset;
		BMessage tick('tAni');
		fTimer.reset(new BMessageRunner(BMessenger(this), &tick, 16000));
	}
	Render();
}


void
TaskSwitcherView::MouseDown(BPoint where)
{
	bool settling = fTimer != NULL;
	_Cancel();
	if (settling)
		_Layout();
	fGesture = Press;
	fDown = fPoint = where;
	fDownTime = system_time();
	fPressedUndo = fUndoFrame.Contains(where) ? fUndo : -1;
	fWhole = fHandle.IsValid() && fHandle.Contains(where);
	fPressed = fWhole ? fFocus : _Hit(where);
	fPressedClose = fPressed >= 0 && !fWhole && fPressed == fFocus
		&& _CloseFrame(fCards.at(fPressed)).Contains(where);
	if (fPressed >= 0 && !fPressedClose && fPressedUndo < 0) {
		BMessage hold('tHld');
		hold.SetInt64("down", fDownTime);
		BMessageRunner::StartSending(BMessenger(this), &hold, 450000, 1);
	}
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
	Render();
}


void
TaskSwitcherView::MouseMoved(BPoint where, uint32, const BMessage*)
{
	if (fGesture == Idle || fPressedUndo >= 0)
		return;
	fPoint = where;
	BPoint delta = where - fDown;
	if (fGesture == Press) {
		if (std::max(fabsf(delta.x), fabsf(delta.y)) < S(16))
			return;
		fGesture = fabsf(delta.x) > fabsf(delta.y) ? Scroll : Lift;
	}
	if (fGesture == Drag)
		_Edge();
	else if (fGesture == Scroll) {
		bool end = fOrder.empty() || (delta.x > 0
			? fFocus == fOrder.front() : fFocus == fOrder.back());
		fOffset = delta.x * (end ? 0.25f : 1.0f);
	} else if (fGesture == Lift && !fWhole && !fPressedClose)
		fLift = delta.y;
	Render();
}


void
TaskSwitcherView::MouseUp(BPoint where)
{
	if (fGesture == Idle)
		return;
	if (where != fPoint)
		MouseMoved(where, 0, NULL);
	Gesture gesture = fGesture;
	int pressed = fPressed;
	Drop drop = gesture == Drag ? _DropAt(where) : Drop{};
	float offset = fOffset;
	_Cancel();
	BPoint delta = where - fDown;
	if (fPressedUndo >= 0) {
		if (fPressedUndo == fUndo && fUndoFrame.Contains(where)) {
			fFocus = fUndo;
			fCards.at(fUndo).pending = 0;
		}
	} else if (gesture == Drag) {
		if (drop.target >= 0 && (fabsf(delta.x) > S(16) || fabsf(delta.y) > S(16))) {
			fStacks.Move(pressed, fWhole, drop.target, drop.join, drop.after);
			fFocus = pressed;
		}
	} else if (gesture == Scroll && !fOrder.empty()) {
		int index = std::find(fOrder.begin(), fOrder.end(), fFocus) - fOrder.begin();
		int step = delta.x > 0 ? -1 : 1;
		if (fabsf(delta.x) >= S(48)) {
			int next = std::clamp(index + step, 0, (int)fOrder.size() - 1);
			// On a long pull settle on the card nearest the centre.
			for (int i = next + step; i >= 0 && i < (int)fOrder.size(); i += step) {
				auto distance = [&](int n) {
					BRect frame = fCards.at(fOrder[n]).frame;
					return fabsf(frame.left + frame.right - Bounds().Width());
				};
				if (distance(i) >= distance(next))
					break;
				next = i;
			}
			if (next != index) {
				fFocus = fOrder[next];
				BRect frame = fCards.at(fFocus).frame;
				offset = (frame.left + frame.right - Bounds().Width()) / 2;
			}
		}
		_Settle(offset);
		return;
	} else if (gesture == Lift) {
		if (!fWhole && !fPressedClose && pressed >= 0 && -delta.y > fabsf(delta.x)
			&& (-delta.y > std::max(S(64), fCards.at(pressed).frame.Height() * 0.22f)
				|| (-delta.y > S(48) && system_time() - fDownTime < 220000))) {
			fLift = delta.y;
			_Throw(pressed);
		} else if (!fWhole && !fPressedClose && delta.y > S(80)
			&& delta.y > fabsf(delta.x)) {
			ActivateCenter();
			return;
		}
	} else if (pressed < 0 && _Hit(where) < 0) {
		Close();
		return;
	} else if (!fWhole && pressed >= 0 && pressed == _Hit(where)) {
		if (!fPressedClose) {
			_Activate(pressed);
			return;
		}
		if (_CloseFrame(fCards.at(pressed)).Contains(where)) {
			BMessage message(kMsgCloseWindow);
			message.AddInt32("token", pressed);
			message.AddMessenger("window", fCards.at(pressed).window);
			be_app->PostMessage(&message);
			Close();
			return;
		}
	}
	Render();
}


void
TaskSwitcherView::ActivateCenter()
{
	if (fFocus < 0)
		Close();
	else
		_Activate(fFocus);
}


void
TaskSwitcherView::_Activate(int token)
{
	const Card& card = fCards.at(token);
	fFocus = token;
	if (!card.mobile) {
		Render();
		return;
	}
	BMessage message(kMsgActivateWindow);
	message.AddInt32("token", token);
	message.AddMessenger("window", card.window);
	be_app->PostMessage(&message);
	Close();
}


void
TaskSwitcherView::_Throw(int token)
{
	BMessage finish('tEnd');
	finish.SetInt32("token", token);
	finish.SetInt64("serial", ++fSerial);
	if (BMessageRunner::StartSending(BMessenger(this), &finish, 6000000, 1) != B_OK)
		return;
	fCards.at(token).pending = fSerial;
	if (!BMobileKit::ReduceMotion()) {
		fFlying = token;
		fStart = system_time();
		fFrom = fLift;
		BMessage tick('tAni');
		fTimer.reset(new BMessageRunner(BMessenger(this), &tick, 16000));
	}
}


void
TaskSwitcherView::MessageReceived(BMessage* message)
{
	if (message->IsSourceRemote())
		return OverlayView::MessageReceived(message);

	switch (message->what) {
		case kMsgCardKey:
		{
			if (Window()->IsHidden() || fGesture != Idle)
				break;
			if (fTimer) {
				_Cancel();
				_Layout();
			}
			int key = message->GetInt32("key", 0);
			int flags = message->GetInt32("modifiers", 0);
			if ((key == 'z' || key == 'Z') && fUndo >= 0) {
				fFocus = fUndo;
				fCards.at(fUndo).pending = 0;
				Render();
			} else if (key == B_ENTER || key == B_SPACE || key == B_DOWN_ARROW)
				ActivateCenter();
			else if (fFocus >= 0 && (key == B_DELETE || key == B_UP_ARROW)) {
				_Cancel();
				_Throw(fFocus);
				Render();
			} else if (fFocus >= 0 && (key == B_LEFT_ARROW || key == B_RIGHT_ARROW)) {
				bool right = key == B_RIGHT_ARROW;
				int index = std::find(fOrder.begin(), fOrder.end(), fFocus) - fOrder.begin();
				int next = index + (right ? 1 : -1);
				if (flags & B_OPTION_KEY)
					fStacks.Move(fFocus, false, fFocus, false, right);
				else if (next >= 0 && next < (int)fOrder.size()) {
					if (flags & B_SHIFT_KEY)
						fStacks.Move(fFocus, false, fOrder[next], true, right);
					else
						fFocus = fOrder[next];
				}
				Render();
			}
			break;
		}
		case kMsgPulse:
			_RefreshPreview();
			break;
		case 'tHld':
			if (fGesture == Press && fDownTime == message->GetInt64("down", -1)
				&& fPressed >= 0) {
				fGesture = Drag;
				fFocus = fPressed;
				Render();
			}
			break;
		case 'tEdg':
			if (fGesture == Drag && fEdge && fDownTime == message->GetInt64("down", -1)
				&& fEdge == message->GetInt32("edge", 0)) {
				auto it = std::find(fOrder.begin(), fOrder.end(), fFocus);
				if ((fEdge < 0 && it != fOrder.begin())
					|| (fEdge > 0 && it + 1 != fOrder.end()))
					fFocus = *(it + fEdge);
				fEdge = 0;
				_Edge();
				Render();
			}
			break;
		case 'tAni':
			if (fTimer) {
				float t = std::min(1.0f, (float)(system_time() - fStart)
					/ BMobileKit::Motion::Settle);
				if (fFlying >= 0)
					fLift = fFrom - t * Bounds().Height();
				else
					fOffset = fFrom * (1 - BMobileKit::Detail::EaseOut(t));
				if (t >= 1) {
					fFlying = -1;
					fLift = 0;
					fTimer.reset();
				}
				Render();
			}
			break;
		case 'tEnd':
		{
			auto it = fCards.find(message->GetInt32("token", -1));
			if (it == fCards.end() || it->second.pending != message->GetInt64("serial", -1))
				break;
			// The original window owns its quit decision and any save dialog.
			BMessage quit(B_QUIT_REQUESTED);
			it->second.window.SendMessage(&quit, (BHandler*)NULL, 100000);
			it->second.pending = 0;
			if (!Window()->IsHidden())
				Render();
			break;
		}
		default:
			OverlayView::MessageReceived(message);
	}
}


void
TaskSwitcherView::_DrawCard(BView* view, int token, bool ghost)
{
	const Card& card = fCards.at(token);
	BRect frame = card.frame;
	if (ghost) {
		const BRect& origin = fCards.at(fPressed).frame;
		frame.OffsetBy(fPoint.x - (origin.left + origin.right) / 2,
			fPoint.y - (origin.top + origin.bottom) / 2);
	} else if (token == fPressed || token == fFlying)
		frame.OffsetBy(0, fLift);
	if (!frame.InsetByCopy(-frame.Height() * 0.16f, -S(24)).Intersects(Bounds()))
		return;

	view->PushState();
	if (card.angle != 0) {
		BAffineTransform transform;
		transform.RotateBy(BPoint((frame.left + frame.right) / 2, frame.bottom), card.angle);
		view->SetTransform(transform);
	}
	float radius = Theme::Corner();
	view->SetHighColor(0, 0, 0, 95);
	view->FillRoundRect(frame.OffsetByCopy(0, S(5)).InsetByCopy(-S(3), -S(3)),
		radius, radius);
	view->SetHighColor(token == fPressed ? Theme::kSurfaceRaised : Theme::kSurface);
	view->FillRoundRect(frame, radius, radius);
	view->SetHighColor(255, 255, 255, 90);
	view->StrokeRoundRect(frame, radius, radius);

	BRect area = frame.InsetByCopy(S(6), S(6));
	area.bottom -= kTitleHeight;
	const BBitmap* bitmap = card.preview ? card.preview.get() : card.icon.get();
	if (bitmap && area.IsValid()) {
		BRect source = bitmap->Bounds();
		float scale = std::min((area.Width() + 1) / (source.Width() + 1),
			(area.Height() + 1) / (source.Height() + 1));
		if (!card.preview)
			scale = std::min(scale, 1.0f);
		BRect preview(0, 0, floorf(source.Width() * scale), floorf(source.Height() * scale));
		preview.OffsetTo(area.left + floorf((area.Width() - preview.Width()) / 2),
			area.top + floorf((area.Height() - preview.Height()) / 2));
		// RGB32 captures may have zero in the spare byte.
		if (card.preview)
			view->SetDrawingMode(B_OP_COPY);
		view->DrawBitmap(bitmap, source, preview, B_FILTER_BITMAP_BILINEAR);
		view->SetDrawingMode(B_OP_ALPHA);
	}
	if (!card.mobile) {
		BRect strip = area;
		strip.top = strip.bottom - S(34);
		view->SetHighColor(Theme::kPanel);
		view->FillRect(strip);
		view->SetFontSize(F(16));
		BMobileKit::DrawCentered(view, "Desktop only", strip, Theme::kWarning,
			B_TRANSPARENT_COLOR);
	}
	auto badge = fBadges.find(card.signature);
	if (badge != fBadges.end())
		Theme::DrawBadge(view, badge->second, BPoint(frame.right - S(10),
			frame.top + S(10)), S(70));

	BRect title(frame.left + S(10), area.bottom, frame.right - S(10), frame.bottom);
	if (card.icon && frame.Width() > S(210)) {
		BRect icon = title;
		icon.InsetBy(0, S(6));
		icon.right = icon.left + icon.Height();
		view->DrawBitmap(card.icon.get(), card.icon->Bounds(), icon, B_FILTER_BITMAP_BILINEAR);
		title.left = icon.right + S(6);
	}
	if (token == fFocus && fGesture != Drag) {
		BRect close = _CloseFrame(card).OffsetByCopy(0, frame.top - card.frame.top);
		draw_glyph(view, kGlyphClose, close.InsetByCopy(S(14), S(14)), Theme::kText);
		title.right = close.left;
	}
	view->SetFont(be_plain_font);
	view->SetFontSize(F(18));
	if (title.IsValid())
		BMobileKit::DrawCentered(view, card.title.String(), title, Theme::kText,
			B_TRANSPARENT_COLOR);
	view->PopState();
}


void
TaskSwitcherView::RenderContent(BView* view)
{
	_Layout();
	BRect bounds = view->Bounds();
	view->SetFont(be_bold_font);
	view->SetFontSize(F(18));
	if (fOrder.empty()) {
		BMobileKit::DrawCentered(view, "Nothing is open", bounds, Theme::kText,
			B_TRANSPARENT_COLOR);
	}
	bool drag = fGesture == Drag;
	Drop drop = drag ? _DropAt(fPoint) : Drop{};
	for (int token : fPaint) {
		if (!drag || !_Moving(token))
			_DrawCard(view, token, false);
	}
	if (drag) {
		if (drop.target >= 0) {
			BRect hint = fCards.at(drop.target).frame;
			if (!drop.join) {
				float x = drop.after ? hint.right + S(10) : hint.left - S(10);
				hint.left = x - S(3);
				hint.right = x + S(3);
			}
			view->SetHighColor(Theme::kAccent);
			view->SetPenSize(S(6));
			view->StrokeRoundRect(hint, S(10), S(10));
			view->SetPenSize(1);
		}
		view->BeginLayer(155);
		for (int token : fPaint) {
			if (_Moving(token))
				_DrawCard(view, token, true);
		}
		view->EndLayer();
	}

	BRect header(S(12), S(6), bounds.right - S(12), S(6) + kTarget);
	BString label;
	if (drag) {
		if (drop.target >= 0 && drop.join) {
			label = "Stack with ";
			label << fCards.at(drop.target).title;
		} else
			label = drop.target < 0 ? "Keep position" : "Move here";
	} else if (fUndo >= 0) {
		view->SetHighColor(Theme::kSurface);
		view->FillRoundRect(fUndoFrame, Theme::Corner(), Theme::Corner());
		BRect undo = fUndoFrame;
		undo.left = undo.right - S(90);
		BMobileKit::DrawCentered(view, BMobileKit::Detail::KitString("Undo"), undo,
			Theme::kText, B_TRANSPARENT_COLOR);
		header = fUndoFrame;
		header.left += S(12);
		header.right = undo.left;
		label = fCards.at(fUndo).title;
	} else if (fOrder.size() > 1) {
		label << (int32)(std::find(fOrder.begin(), fOrder.end(), fFocus) - fOrder.begin() + 1)
			<< " / " << (int32)fOrder.size();
	}
	if (!label.IsEmpty()) {
		if (drag || fUndo < 0) {
			float inset = std::max(0.0f, floorf((header.Width()
				- view->StringWidth(label.String()) - S(36)) / 2));
			header.InsetBy(inset, S(6));
			view->SetHighColor(0, 0, 0, 136);
			view->FillRoundRect(header, kTarget / 2, kTarget / 2);
		}
		BMobileKit::DrawCentered(view, label.String(), header, Theme::kText, B_TRANSPARENT_COLOR);
	}

	if (fHandle.IsValid() && !drag) {
		view->SetHighColor(Theme::kSurface);
		view->FillRoundRect(fHandle, kTarget / 2, kTarget / 2);
		BRect glyph = fHandle.InsetByCopy(S(12), S(12));
		glyph.right = glyph.left + glyph.Height();
		draw_glyph(view, kGlyphTasks, glyph, Theme::kText);
		BRect caption = fHandle;
		caption.left = glyph.right + S(6);
		caption.right -= S(8);
		BMobileKit::DrawCentered(view, "Hold to move stack", caption, Theme::kText,
			B_TRANSPARENT_COLOR);
	}
}
