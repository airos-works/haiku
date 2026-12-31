/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef _SCENE_VIEW_H
#define _SCENE_VIEW_H

#include <Bitmap.h>
#include <MessageRunner.h>
#include <Scene3D.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>
#include <dlfcn.h>


namespace BScene3D {

// A composited view, with a retained device-resolution frame for exposes.
// All scene edits, drawing and event handling belong to the window looper.
class SceneView : public BView {
public:
	explicit SceneView(const char* name, Renderer::Backend backend = Renderer::Automatic)
		: BView(name, B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE | B_NAVIGABLE | B_FRAME_EVENTS),
		fRenderer(Available() ? _Factory()(backend) : nullptr)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
		SetExplicitMinSize(BSize(0,0));
		fScene.camera = fScene.Add();
		SetOrbit({}, 5, 0, 0);
	}

	static bool Available() { return _Factory() != nullptr; }
	Scene& Graph() { return fScene; }
	const BBitmap* FrameBitmap() const { return fFrame.get(); }
	const char* BackendName() const { return fRenderer ? fRenderer->Name() : "Unavailable"; }

	void Refresh()
	{
		fDirty = true;
		if (Window())
			Invalidate();
	}

	void Play(bool on, bigtime_t interval = 16667)
	{
		fInterval = on ? std::max<bigtime_t>(8333, interval) : 0;
		fRunner.reset();
		if (Window() && fInterval) {
			fLast = system_time();
			BMessage tick(kTick);
			fRunner.reset(new BMessageRunner(BMessenger(this), &tick, fInterval));
		}
	}

	// Use radius zero for a panorama viewed from its center.
	void SetOrbit(Vec3 target, float radius, float yaw, float pitch)
	{
		fTarget = target;
		fRadius = std::max(0.f, radius);
		fYaw = yaw;
		fPitch = std::max(-1.56f, std::min(1.56f, pitch));
		Node* camera = fScene.Get(fScene.camera);
		if (!camera)
			return;
		camera->pose.rotation = Quaternion::Axis({0,1,0}, fYaw)
			* Quaternion::Axis({1,0,0}, fPitch);
		camera->pose.position = target + Vec3{sinf(fYaw)*cosf(fPitch),
			-sinf(fPitch), cosf(fYaw)*cosf(fPitch)}*fRadius;
		Refresh();
	}

	float Yaw() const { return fYaw; }
	float Pitch() const { return fPitch; }

	bool Project(NodeID node, Vec3 local, BPoint& point)
	{
		Vec3 screen;
		if (!fRenderer || !fFrame || !fRenderer->Project(fScene, node, local,
				fFrame->Bounds().IntegerWidth()+1, fFrame->Bounds().IntegerHeight()+1, screen))
			return false;
		point.Set(screen.x/fScale, screen.y/fScale);
		return true;
	}

	virtual void Orbit(float dx, float dy)
	{
		SetOrbit(fTarget, fRadius, fYaw + dx, fPitch + dy);
	}

	virtual void Zoom(float factor)
	{
		Node* camera = fScene.Get(fScene.camera);
		if (!camera || !(factor > 0))
			return;
		float& size = camera->camera.orthographicHeight;
		if (size > 0)
			size = std::max(.01f, std::min(10000.f, size * factor));
		else
			camera->camera.fieldOfView = std::max(.12f,
				std::min(2.7f, camera->camera.fieldOfView * factor));
		Refresh();
	}

	virtual void Selected(const Hit&) {}
	virtual void Advance(double seconds) { fScene.time += seconds; }

	Hit Pick(BPoint where)
	{
		if (!fRenderer || !fFrame)
			return {};
		return fRenderer->Pick(fScene, (where.x+.5f)*fScale, (where.y+.5f)*fScale,
			fFrame->Bounds().IntegerWidth()+1, fFrame->Bounds().IntegerHeight()+1);
	}

	void AttachedToWindow() override
	{
		BView::AttachedToWindow();
		Play(fInterval > 0, fInterval);
	}

	void DetachedFromWindow() override
	{
		fRunner.reset();
		fDragging = false;
		BView::DetachedFromWindow();
	}

	void MessageReceived(BMessage* message) override
	{
		if (message->what == kTick) {
			if (fRunner) {
				bigtime_t now = system_time();
				if (!IsHidden() && !Window()->IsMinimized()) {
					Advance((now-fLast)/1000000.);
					Refresh();
				}
				fLast = now;
			}
		} else if (message->what == B_MOUSE_WHEEL_CHANGED) {
			Zoom(expf(message->GetFloat("be:wheel_delta_y", 0)*.1f));
		} else
			BView::MessageReceived(message);
	}

	void MouseDown(BPoint point) override
	{
		MakeFocus();
		SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
		fDragging = true;
		fMoved = false;
		fLastPoint = point;
	}

	void MouseMoved(BPoint point, uint32, const BMessage*) override
	{
		if (!fDragging)
			return;
		BPoint delta = point - fLastPoint;
		if (!fMoved && fabsf(delta.x) + fabsf(delta.y) < 3)
			return;
		fMoved = true;
		fLastPoint = point;
		Orbit(-delta.x*.009f, -delta.y*.009f);
	}

	void MouseUp(BPoint point) override
	{
		if (fDragging && !fMoved && Bounds().Contains(point))
			Selected(Pick(point));
		fDragging = false;
	}

	void KeyDown(const char* bytes, int32 count) override
	{
		if (count == 1) {
			switch (bytes[0]) {
				case B_LEFT_ARROW: Orbit(-.1f,0); return;
				case B_RIGHT_ARROW: Orbit(.1f,0); return;
				case B_UP_ARROW: Orbit(0,.1f); return;
				case B_DOWN_ARROW: Orbit(0,-.1f); return;
				case '+': case '=': Zoom(.9f); return;
				case '-': Zoom(1/.9f); return;
			}
		}
		BView::KeyDown(bytes, count);
	}

	void Draw(BRect) override
	{
		BScreen screen(Window());
		using Scale = float (*)(BScreen*);
		static auto density = reinterpret_cast<Scale>(dlsym(RTLD_DEFAULT,
			"_ZN7BScreen11DeviceScaleEv"));
		float scale = screen.IsValid() && density ? density(&screen) : 1;
		if (!(scale > 0 && scale <= 8))
			scale = 1;
		int w = int(ceilf((Bounds().Width()+1)*scale));
		int h = int(ceilf((Bounds().Height()+1)*scale));
		if (!fRenderer || w <= 0 || h <= 0 || w > 16384 || h > 16384)
			return;
		BRect pixels(0,0,w-1,h-1);
		if (!fFrame || fFrame->Bounds() != pixels || fScale != scale) {
			fScale = scale;
			fFrame.reset(new BBitmap(pixels, B_RGB32));
			fDirty = true;
		}
		if (fFrame->InitCheck() != B_OK || (fDirty && !fRenderer->Render(fScene,
				(uint32_t*)fFrame->Bits(), w,h,fFrame->BytesPerRow()))) {
			fFrame.reset();
			SetHighColor(ui_color(B_PANEL_BACKGROUND_COLOR));
			FillRect(Bounds());
			return;
		}
		fDirty = false;
		SetDrawingMode(B_OP_COPY);
		DrawBitmap(fFrame.get(), pixels, Bounds(), B_DEVICE_PIXEL_BITMAP);
	}

private:
	static decltype(&create_scene_renderer_v1) _Factory()
	{
		static auto factory = reinterpret_cast<decltype(&create_scene_renderer_v1)>(
			dlsym(RTLD_DEFAULT, "create_scene_renderer_v1"));
		return factory;
	}

	static constexpr uint32 kTick = 0x73334474;
	std::unique_ptr<Renderer> fRenderer;
	Scene fScene;
	std::unique_ptr<BBitmap> fFrame;
	std::unique_ptr<BMessageRunner> fRunner;
	Vec3 fTarget;
	float fScale = 1, fRadius = 0, fYaw = 0, fPitch = 0;
	bigtime_t fLast = 0, fInterval = 0;
	bool fDirty = true, fDragging = false, fMoved = false;
	BPoint fLastPoint;
};

} // namespace BScene3D
#endif
