/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#include <Scene3D.h>
#include <SceneAssets.h>
#include <SceneMotion.h>
#include <cstdio>
#include <cstring>

using namespace BScene3D;

#define CHECK(test) do { if (!(test)) { \
	fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #test); return 1; } } while (0)


static int
difference(uint32_t a, uint32_t b)
{
	int d = 0;
	for (int i = 0; i < 24; i += 8)
		d = std::max(d, abs(int((a >> i) & 255) - int((b >> i) & 255)));
	return d;
}


int
main(int argc, char** argv)
{
	bool gpu = argc > 1 && !strcmp(argv[1], "--gles");
	std::unique_ptr<Renderer> cpu(create_scene_renderer_v1(Renderer::Software));
	std::unique_ptr<Renderer> gl(create_scene_renderer_v1(gpu ? Renderer::OpenGL : Renderer::Automatic));
	CHECK(cpu && gl);
	Scene s;
	s.camera = s.Add();
	Node& camera = s[s.camera];
	camera.pose.position = {0, 0, 5};
	NodeID group = s.Add(), front = s.Add(group), back = s.Add();
	CHECK(!s.Reparent(group, front) && !s.Reparent(Root, back));
	s[front].name = "target";
	CHECK(s.Find("target") == front);
	s[front].mesh = Mesh::Plane(2,2);
	s[front].material.unlit = true;
	s[front].material.color = {1,0,0};
	s[back].mesh = Mesh::Box(6,6,1);
	s[back].pose.position.z = -1;
	s[back].material.unlit = true;
	s[back].material.color = {0,0,1};
	int w = 191, h = 151, pitch = 200;
	std::vector<uint32_t> a(pitch*h, 77), b(pitch*h, 77);
	auto compare = [&] {
		if (!cpu->Render(s, a.data(), w,h,pitch*4) || !gl->Render(s, b.data(), w,h,pitch*4))
			return false;
		int errors = 0;
		for (int y = 0; y < h; ++y) {
			for (int x = 0; x < pitch; ++x) {
				int i = y*pitch+x;
				if (x >= w && (a[i] != 77 || b[i] != 77))
					return false;
				if (difference(a[i],b[i]) > 3)
					errors++;
			}
		}
		// Hardware snaps triangle edges to a subpixel grid.
		if (errors > w*h/500) {
			fprintf(stderr, "%d mismatches\n", errors);
			return false;
		}
		return true;
	};
	int center = (h/2)*pitch+w/2;
	CHECK(compare() && a[center] == 0xffff0000 && a[0] != a[center]);
	printf("Scene renderer: %s\n", gl->Name());
	Hit hit = gl->Pick(s, w*.5f, h*.5f, w,h);
	CHECK(hit.node == front && fabs(hit.u-.5f) < .001 && fabs(hit.distance-5) < .001);
	s[group].pose.opacity = .5f;
	CHECK(compare() && difference(a[center],0xff800080) <= 1);
	s[group].hidden = true;
	CHECK(compare() && gl->Pick(s, w*.5f,h*.5f,w,h).node == back);
	s[group].hidden = false;
	s[group].pose.opacity = 1;
	s[group].pose.position = {-1,0,0};
	Pose finish;
	finish.position = {1,0,0};
	finish.rotation = Quaternion::Axis({0,1,0}, Pi/3);
	s[group].animation.keys = {{0,s[group].pose},{1,finish}};
	s[group].animation.loop = s[group].animation.alternate = true;
	s.time = 1.5;
	Vec3 projected;
	CHECK(gl->Project(s,front,{},w,h,projected) && fabs(projected.x - .5f*w) < .001);
	CHECK(gl->Project(s,front,{1,0,0},w,h,projected) && fabs(projected.z - 5.5f) < .001);
	s[front].material.color = {1,1,1};
	auto texture = std::make_shared<Texture>();
	texture->width = texture->height = 2;
	texture->pixels = {0xff00ff00,0xff0000ff,0xff00ffff,0xffff0000};
	s[front].material.texture = texture;
	CHECK(compare() && difference(a[center], 0xff408080) <= 1);
	texture->pixels.assign(4, 0x00ffffff);
	texture->alpha = true;
	texture->revision++;
	CHECK(compare() && gl->Pick(s, w*.5f,h*.5f,w,h).node == back);
	texture->width++;
	CHECK(!gl->Render(s,b.data(),w,h,pitch*4));
	s[front].material = {};
	NodeID sun = s.Add();
	s[sun].light.kind = Light::Directional;
	s[sun].pose.rotation = Quaternion::Look({1,-1,-1});
	NodeID fill = s.Add();
	s[fill].light.kind = Light::Point;
	s[fill].pose.position = {0,1,2};
	s[fill].light.color = {.2f,.5f,1};
	s.fogStart = 2;
	s.fogEnd = 8;
	s[front].pose.scale = {.8f,1,.7f};
	for (auto mesh : {Mesh::Sphere(), Mesh::Box(), Mesh::Cylinder(1,2), Mesh::Torus(.8f,.3f),
			Mesh::Cylinder(1,2,32,0)}) {
		s[front].mesh = mesh;
		CHECK(compare());
	}
	s[sun].light.shadowSpan = 12;
	s[back].material.unlit = false;
	s[front].mesh = Mesh::Box();
	CHECK(compare());
	std::vector<uint32_t> shadow = a;
	s[front].castsShadow = false;
	CHECK(compare() && a != shadow);
	s[sun].light.shadowSpan = 0;
	s[front].billboard = true;
	Vec3 point;
	CHECK(gl->Convert(s,front,{0,0,1},Root,point) && fabs(point.x) < .001f);
	CHECK(compare());
	s[front].billboard = false;
	s[fill].lookAt = front;
	s[fill].light.kind = Light::Spot;
	camera.camera.orthographicHeight = 4;
	CHECK(compare());
	camera.camera.orthographicHeight = 0;
	s[front].mesh = Mesh::Box();
	s[front].pose.position.z = 5;
	s[front].material.doubleSided = true;
	CHECK(compare());
	s[front].mesh->indices[0] = UINT32_MAX;
	CHECK(!gl->Render(s,b.data(),w,h,pitch*4));
	CHECK(s.Reparent(back,group) && s.Remove(group) && !s.Get(front) && !s.Get(back));
	CHECK(s.Add() > back && !s.Get(front));
	CHECK(gl->Render(s,b.data(),64,64,pitch*4));
	CHECK(!gl->Render(s,b.data(),64,64,63*4));
	std::istringstream obj("v -1 -1 0\nv 1 -1 0\nv 1 1 0\nv -1 1 0\n"
		"vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn 0 0 1\nf -4/1/1 -3/2/1 -2/3/1 -1/4/1\n");
	auto mesh = ReadOBJ(obj);
	CHECK(mesh && mesh->vertices.size() == 4 && mesh->indices.size() == 6);
	std::istringstream bad("v 0 0 0\nf 0 1 2\n");
	CHECK(!ReadOBJ(bad));
	NodeID object = s.Add(), bone = s.Add();
	s[object].mesh = mesh;
	Deformer skin;
	CHECK(skin.Bind(*cpu,s,object,{{2,bone,1},{3,bone,1}}));
	s[bone].pose.position.y = .5f;
	auto shape = std::make_shared<Mesh>(*mesh);
	shape->vertices[2].point.x += .5f;
	skin.shapes.push_back({shape,.5f});
	CHECK(skin.Update(*cpu,s));
	Vec3 vertex = s[object].mesh->vertices[2].point;
	CHECK(vertex.x == 1.25f && vertex.y == 1.5f && mesh->vertices[2].point.y == 1);
	CHECK(compare());
	s[bone].pose.rotation = Quaternion::Axis({0,0,1},-.2f);
	CHECK(skin.Update(*cpu,s) && compare());
	CHECK(s.Remove(bone) && !skin.Update(*cpu,s));

	Dynamics physics;
	NodeID left = s.Add(), right = s.Add();
	s[left].pose.position.x = -.5f;
	s[right].pose.position.x = .5f;
	physics.gravity = {};
	Body first, second;
	first.node = left;
	second.node = right;
	first.velocity.x = 1;
	second.velocity.x = -1;
	first.restitution = second.restitution = 1;
	physics.bodies = {first, second};
	physics.Advance(s,1./60);
	CHECK(physics.contacts.size() == 1 && physics.bodies[0].velocity.x < -.99f);
	physics.floorEnabled = true;
	physics.gravity.y = -9.81f;
	physics.Advance(s,.01);
	CHECK(s[left].pose.position.y >= .5f);
	Emitter emitter(4);
	emitter.material.unlit = true;
	emitter.rate = 100;
	emitter.origin.z = 1;
	emitter.lifetime = .2f;
	size_t before = s.Count();
	emitter.Advance(s,.1);
	CHECK(s.Count() == before+4 && compare());
	emitter.Advance(s,.1);
	CHECK(compare());
	emitter.rate = 0;
	emitter.Advance(s,.25);
	CHECK(s[before].hidden);
	emitter.Clear(s);
	CHECK(!s.Get(before));
	puts("PASS shadows, constraints, OBJ, morphing, skinning, dynamics and particles");
	camera.camera.nearPlane = -1;
	CHECK(!gl->Render(s,b.data(),w,h,pitch*4));
	puts("PASS scene hierarchy, animation, cameras, picking, meshes, lighting, texture and depth");
	return 0;
}
