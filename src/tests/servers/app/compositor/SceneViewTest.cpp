/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
// Run with --demo for an interactive animated scene. Drag to orbit, scroll
// to zoom and click a part to select it.
#include <Application.h>
#include <LayoutBuilder.h>
#include <SceneView.h>
#include <cstdio>
#include <cstring>

using namespace BScene3D;

#define CHECK(test) do { if (!(test)) { \
	fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #test); return 1; } } while (0)


class Machine : public SceneView {
public:
	Machine()
		:
		SceneView("Arm")
	{
		Scene& s = Graph();
		s.ambient = {.31f,.36f,.43f};
		auto& sun = s[s.Add()];
		sun.light.kind = Light::Directional;
		sun.light.shadowSpan = 9;
		sun.pose.rotation = Quaternion::Look({-.4f,-1,-.46f});
		auto& rim = s[s.Add()];
		rim.light.kind = Light::Point;
		rim.light.color = {.27f,.6f,1};
		rim.light.intensity = 2;
		rim.pose.position = {-2,2,-2};
		auto piece = [&](NodeID parent, std::shared_ptr<Mesh> mesh, Vec3 p, Vec3 color) {
			NodeID id = s.Add(parent);
			s[id].mesh = mesh;
			s[id].pose.position = p;
			s[id].material.color = color;
			return id;
		};
		Vec3 gold = {.96f,.43f,.055f}, dark = {.13f,.18f,.26f}, silver = {.73f,.84f,.94f};
		NodeID floor = piece(Root,Mesh::Cylinder(3.5f,.12f,64),{0,-.06f,0},dark);
		s[floor].castsShadow = s[floor].pickable = false;
		NodeID base = piece(Root,Mesh::Cylinder(.84f,.32f,48,.68f),{-.8f,.16f,0},silver);
		piece(base, Mesh::Cylinder(.65f,.18f),{0,.21f,0},dark);
		auto joint = Mesh::Cylinder(.34f,.6f);
		auto axle = Mesh::Cylinder(.19f,.64f);
		auto hinge = [&](NodeID parent, Vec3 position, float a, float b) {
			NodeID id = s.Add(parent);
			Node& arm = s[id];
			arm.pose.position = position;
			Pose start = arm.pose, end = arm.pose;
			start.rotation = Quaternion::Axis({0,0,1},a);
			end.rotation = Quaternion::Axis({0,0,1},b);
			arm.animation.keys = {{0,start}, {1.6f,end}};
			arm.animation.loop = arm.animation.alternate = true;
			for (auto pair : {piece(id,joint,{},dark), piece(id,axle,{},silver)})
				s[pair].pose.rotation = Quaternion::Axis({1,0,0},Pi/2);
			return id;
		};
		NodeID shoulder = hinge(base,{0,.6f,0},.42f,-.36f);
		piece(shoulder,Mesh::Box(.46f,1.68f,.44f),{0,.84f,0},gold);
		NodeID elbow = hinge(shoulder,{0,1.68f,0},-1.8f,-1.13f);
		piece(elbow,Mesh::Box(.37f,1.8f,.37f),{0,.9f,0},gold);
		NodeID wrist = hinge(elbow,{0,1.8f,0},-1.76f,-1.65f);
		piece(wrist,Mesh::Box(.85f,.23f,.28f),{0,.33f,0},silver);
		for (float side : {-.36f,.36f})
			piece(wrist,Mesh::Box(.16f,.47f,.23f),{side,.62f,0},gold);
		fBall = piece(wrist,Mesh::Sphere(.29f,24),{0,.79f,0},{.06f,.84f,.77f});
		SetOrbit({0,1.45f,0}, 7, .48f, -.36f);
		s[s.camera].camera.fieldOfView = .82f;
		Play(true,33333);
	}

	void Selected(const Hit& hit) override
	{
		if (fSelected != None)
			Graph()[fSelected].material.emission = {};
		fSelected = hit.node;
		if (fSelected != None)
			Graph()[fSelected].material.emission = {.22f,.5f,.62f};
		Refresh();
	}

	NodeID fBall, fSelected = None;
};


int
main(int argc, char** argv)
{
	BApplication app("application/x-vnd.airOS-scene-test");
	CHECK(SceneView::Available());
	bool demo = argc > 1 && !strcmp(argv[1], "--demo");
	BWindow* window = new BWindow(BRect(70,75,629,434), "Scene · Robot arm",
		B_TITLED_WINDOW, B_ASYNCHRONOUS_CONTROLS | (demo ? B_QUIT_ON_WINDOW_CLOSE : 0));
	Machine* view = new Machine;
	BLayoutBuilder::Group<>(window, B_VERTICAL, 0).Add(view);
	window->Show();
	if (demo) {
		app.Run();
		return 0;
	}
	snooze(650000);
	CHECK(window->Lock());
	view->Play(false);
	double time = view->Graph().time;
	CHECK(time > 0 && view->FrameBitmap());
	BPoint center;
	CHECK(view->Project(view->fBall,{},center));
	Hit hit = view->Pick(center);
	CHECK(hit.node == view->fBall);
	view->Selected(hit);
	printf("Scene view: %s, %ld x %ld, %.3fs\n", view->BackendName(),
		(long)view->FrameBitmap()->Bounds().IntegerWidth()+1,
		(long)view->FrameBitmap()->Bounds().IntegerHeight()+1, time);
	window->ResizeTo(379,279);
	window->Unlock();
	snooze(400000);
	CHECK(window->Lock());
	CHECK(view->Graph().time == time && view->FrameBitmap());
	BScreen screen(window);
	int width = int(ceilf((view->Bounds().Width()+1)*screen.DeviceScale()));
	CHECK(view->FrameBitmap()->Bounds().IntegerWidth()+1 == width);
	window->Quit();
	puts("PASS scene view animation, nested projection, picking, pause and resize");
	return 0;
}
