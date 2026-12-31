/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef _SCENE_3D_H
#define _SCENE_3D_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>


// Right handed, +Y up. Cameras and spotlights look along local -Z.
// Angles are radians, time is in seconds and colors are straight RGB in [0,1].
namespace BScene3D {

constexpr float Pi = 3.14159265358979323846f;

struct Vec3 {
	float x = 0, y = 0, z = 0;

	Vec3 operator+(Vec3 v) const { return {x + v.x, y + v.y, z + v.z}; }
	Vec3 operator-(Vec3 v) const { return {x - v.x, y - v.y, z - v.z}; }
	Vec3 operator*(Vec3 v) const { return {x * v.x, y * v.y, z * v.z}; }
	Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
	float Dot(Vec3 v) const { return x * v.x + y * v.y + z * v.z; }
	Vec3 Cross(Vec3 v) const { return {y*v.z-z*v.y, z*v.x-x*v.z, x*v.y-y*v.x}; }
	float Length() const { return sqrtf(Dot(*this)); }
	Vec3 Unit() const
	{
		float length = Length();
		return length > 1e-12f ? *this * (1 / length) : Vec3{};
	}
};


struct Quaternion {
	float x = 0, y = 0, z = 0, w = 1;

	static Quaternion Axis(Vec3 axis, float angle)
	{
		Vec3 v = axis.Unit() * sinf(angle * .5f);
		return {v.x, v.y, v.z, cosf(angle * .5f)};
	}

	Quaternion operator*(Quaternion b) const
	{
		return {w*b.x + x*b.w + y*b.z - z*b.y, w*b.y - x*b.z + y*b.w + z*b.x,
			w*b.z + x*b.y - y*b.x + z*b.w, w*b.w - x*b.x - y*b.y - z*b.z};
	}

	Quaternion Unit() const
	{
		float s = sqrtf(x*x + y*y + z*z + w*w);
		return s > 1e-12f ? Quaternion{x/s, y/s, z/s, w/s} : Quaternion{};
	}

	Quaternion Slerp(Quaternion other, float t) const
	{
		Quaternion a = Unit(), b = other.Unit();
		float dot = a.x*b.x + a.y*b.y + a.z*b.z + a.w*b.w;
		if (dot < 0) {
			dot = -dot;
			b = {-b.x, -b.y, -b.z, -b.w};
		}
		float u = 1 - t, v = t;
		if (dot < .9995f) {
			float angle = acosf(dot);
			u = sinf(u * angle) / sinf(angle);
			v = sinf(v * angle) / sinf(angle);
		}
		return Quaternion{a.x*u+b.x*v, a.y*u+b.y*v, a.z*u+b.z*v, a.w*u+b.w*v}.Unit();
	}

	static Quaternion Look(Vec3 direction)
	{
		float yaw = atan2f(-direction.x, -direction.z);
		float pitch = atan2f(direction.y, hypotf(direction.x, direction.z));
		return Axis({0, 1, 0}, yaw) * Axis({1, 0, 0}, pitch);
	}
};


struct Pose {
	Vec3 position;
	Quaternion rotation;
	Vec3 scale = {1, 1, 1};
	float opacity = 1;
};


struct Key {
	float time;
	Pose pose;
};


struct Animation {
	enum Curve { Linear, Ease, Step };
	std::vector<Key> keys;	// strictly increasing time, relative to start
	double start = 0;
	float speed = 1;
	Curve curve = Ease;
	bool loop = false;
	bool alternate = false;

	Pose Sample(double time, Pose base) const
	{
		if (keys.empty() || time < start)
			return base;
		double t = (time - start) * speed;
		float end = keys.back().time;
		if (loop && end > 0)
			t = fmod(t, alternate ? 2 * end : end);
		if (alternate && t > end)
			t = 2 * end - t;
		if (t <= keys.front().time)
			return keys.front().pose;
		for (size_t i = 1; i < keys.size(); i++) {
			const Key& a = keys[i - 1];
			const Key& b = keys[i];
			if (t >= b.time)
				continue;
			float f = (t - a.time) / (b.time - a.time);
			if (curve == Step)
				return a.pose;
			if (curve == Ease)
				f = f * f * (3 - 2 * f);
			return {a.pose.position * (1-f) + b.pose.position * f,
				a.pose.rotation.Slerp(b.pose.rotation, f),
				a.pose.scale * (1-f) + b.pose.scale * f,
				a.pose.opacity * (1-f) + b.pose.opacity * f};
		}
		return keys.back().pose;
	}
};


struct Vertex {
	Vec3 point, normal;
	float u = 0, v = 0;
};


// Share geometry between instances. Increment revision after in-place edits.
struct Mesh {
	std::vector<Vertex> vertices;
	std::vector<uint32_t> indices;	// counterclockwise triangles
	uint64_t revision = 1;

	void Quad(Vec3 center, Vec3 right, Vec3 up)
	{
		Vec3 n = right.Cross(up).Unit();
		uint32_t first = vertices.size();
		vertices.push_back({center-right-up, n, 0, 1});
		vertices.push_back({center+right-up, n, 1, 1});
		vertices.push_back({center+right+up, n, 1, 0});
		vertices.push_back({center-right+up, n, 0, 0});
		for (int i : {0, 1, 2, 0, 2, 3})
			indices.push_back(first + i);
		revision++;
	}

	static std::shared_ptr<Mesh> Plane(float width = 1, float height = 1)
	{
		auto mesh = std::make_shared<Mesh>();
		mesh->Quad({}, {width/2, 0, 0}, {0, height/2, 0});
		return mesh;
	}

	static std::shared_ptr<Mesh> Box(float width = 1, float height = 1, float depth = 1)
	{
		auto mesh = std::make_shared<Mesh>();
		Vec3 x = {width/2, 0, 0}, y = {0, height/2, 0}, z = {0, 0, depth/2};
		for (float s : {-1.f, 1.f}) {
			mesh->Quad(z*s, x*s, y);
			mesh->Quad(y*s, x, z*(-s));
			mesh->Quad(x*s, z*(-s), y);
		}
		return mesh;
	}

	template<class Function>
	static std::shared_ptr<Mesh> Grid(int columns, int rows, Function surface)
	{
		auto mesh = std::make_shared<Mesh>();
		if (columns < 1 || rows < 1 || columns > 1024 || rows > 1024)
			return mesh;
		for (int y = 0; y <= rows; ++y) {
			for (int x = 0; x <= columns; ++x) {
				mesh->vertices.push_back(surface(float(x)/columns, float(y)/rows));
				if (x == 0 || y == 0)
					continue;
				int d = y * (columns + 1) + x, a = d - columns - 2;
				for (int index : {a, d-1, d, a, d, a+1})
					mesh->indices.push_back(index);
			}
		}
		return mesh;
	}

	static std::shared_ptr<Mesh> Sphere(float radius = 1, int segments = 48)
	{
		return Grid(segments, segments/2, [=](float u, float v) {
			float a = 2 * Pi * (u - .5f), b = Pi * v;
			Vec3 n = {sinf(a)*sinf(b), cosf(b), cosf(a)*sinf(b)};
			return Vertex{n*radius, n, u, v};
		});
	}

	static std::shared_ptr<Mesh> Torus(float radius, float tube, int segments = 48)
	{
		return Grid(segments, segments/2, [=](float u, float v) {
			float a = 2*Pi*u, b = 2*Pi*v;
			Vec3 ring = {sinf(a), 0, cosf(a)};
			Vec3 normal = ring*cosf(b) + Vec3{0, -sinf(b), 0};
			return Vertex{ring*radius + normal*tube, normal, u, v};
		});
	}

	static std::shared_ptr<Mesh> Cylinder(float radius, float height, int segments = 32,
		float topRadius = -1)
	{
		if (topRadius < 0)
			topRadius = radius;
		return Grid(segments, 5, [=](float u, float v) {
			float a = 2*Pi*u;
			Vec3 ring = {sinf(a), 0, cosf(a)};
			float sign = v < .5f ? 1 : -1;
			float r = v == 0 || v == 1 ? 0 : sign > 0 ? topRadius : radius;
			Vec3 n = v < .3f || v > .7f ? Vec3{0, sign, 0}
				: (ring*height + Vec3{0, radius-topRadius, 0}).Unit();
			return Vertex{ring*r + Vec3{0, sign*height/2, 0}, n, u, v};
		});
	}
};


struct Texture {
	int width = 0, height = 0;
	std::vector<uint32_t> pixels;	// top down, straight 0xAARRGGBB
	uint64_t revision = 1;
	bool alpha = false;

	bool Valid() const
	{
		return width > 0 && height > 0 && width <= 16384 && height <= 16384
			&& pixels.size() == size_t(width) * height;
	}
};


struct Material {
	Vec3 color = {1, 1, 1};
	Vec3 emission;
	float specular = .12f;
	float shininess = 32;
	bool unlit = false;
	bool doubleSided = false;
	std::shared_ptr<Texture> texture;
};


struct Camera {
	float fieldOfView = Pi / 3;
	float nearPlane = .05f, farPlane = 1000;
	float orthographicHeight = 0;	// zero selects perspective
};


struct Light {
	enum Kind { Off, Directional, Point, Spot };
	Kind kind = Off;
	Vec3 color = {1, 1, 1};
	float intensity = 1;
	float range = 10;
	float cone = Pi / 4;
	// The first directional light with a positive span shadows a cube
	// of this size centered on its node. Use an unscaled light node.
	float shadowSpan = 0;
};


using NodeID = uint32_t;
constexpr NodeID Root = 0;
constexpr NodeID None = UINT32_MAX;

struct Node {
	std::string name;
	Pose pose;
	Vec3 pivot;
	Animation animation;
	std::shared_ptr<Mesh> mesh;
	Material material;
	Light light;
	Camera camera;
	uint32_t mask = ~0u;
	bool hidden = false, pickable = true;
	NodeID lookAt = None;	// point local -Z at another node
	bool castsShadow = true;
	bool billboard = false;	// face local +Z toward the camera
};


struct Hit {
	NodeID node = None;
	uint32_t triangle = 0;
	Vec3 point, normal;
	float distance = 0, u = 0, v = 0;
};


// IDs never alias newly created nodes. Node addresses stay valid until removal.
class Scene {
public:
	Scene() { Add(None); }

	NodeID Add(NodeID parent = Root)
	{
		if (!fNodes.empty() && !Get(parent))
			return None;
		fNodes.emplace_back(new Node);
		fParents.push_back(parent);
		return fNodes.size() - 1;
	}

	Node* Get(NodeID id) const { return id < fNodes.size() ? fNodes[id].get() : nullptr; }
	Node& operator[](NodeID id) { return *fNodes[id]; }
	const Node& operator[](NodeID id) const { return *fNodes[id]; }
	NodeID Parent(NodeID id) const { return Get(id) ? fParents[id] : None; }
	size_t Count() const { return fNodes.size(); }

	bool Reparent(NodeID id, NodeID parent)
	{
		if (!Get(id) || !Get(parent) || id == Root)
			return false;
		for (NodeID ancestor = parent; ancestor != None; ancestor = Parent(ancestor)) {
			if (ancestor == id)
				return false;
		}
		fParents[id] = parent;
		return true;
	}

	bool Remove(NodeID id)
	{
		if (id == Root || !Get(id))
			return false;
		std::vector<NodeID> ids{id};
		for (size_t n = 0; n < ids.size(); n++) {
			for (NodeID i = 1; i < Count(); ++i) {
				if (Parent(i) == ids[n])
					ids.push_back(i);
			}
			if (camera == ids[n])
				camera = None;
			fNodes[ids[n]].reset();
		}
		return true;
	}

	NodeID Find(const std::string& name) const
	{
		for (NodeID i = 0; i < Count(); ++i) {
			if (Get(i) && Get(i)->name == name)
				return i;
		}
		return None;
	}

	NodeID camera = None;
	uint32_t mask = ~0u;
	Vec3 background = {.055f, .075f, .11f};
	Vec3 ambient = {.25f, .25f, .25f};
	float fogStart = 0, fogEnd = 0;
	double time = 0;

private:
	std::vector<std::unique_ptr<Node>> fNodes;
	std::vector<NodeID> fParents;
};


class Renderer {
public:
	enum Backend { Automatic, Software, OpenGL };
	virtual ~Renderer() {}
	virtual const char* Name() const = 0;
	// pitch is in bytes. The target is opaque B_RGB32.
	virtual bool Render(const Scene&, uint32_t* target, int width, int height, int pitch) = 0;
	virtual bool Convert(const Scene&, NodeID from, Vec3 point, NodeID to, Vec3& result) = 0;
	virtual Hit Pick(const Scene&, float x, float y, int width, int height) = 0;
	virtual bool Project(const Scene&, NodeID, Vec3 local, int width, int height,
		Vec3& screen) = 0;
};

} // namespace BScene3D

extern "C" BScene3D::Renderer* create_scene_renderer_v1(BScene3D::Renderer::Backend backend);

#endif
