/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#include "ScenePrivate.h"

#include <limits>
#include <new>
#include <unordered_set>


namespace BScene3D {
namespace Private {

bool
Frame::Prepare()
{
	if (!scene.Get(scene.camera) || width <= 0 || height <= 0 || width > 16384 || height > 16384)
		return false;
	const Camera& c = scene[scene.camera].camera;
	float n = nearPlane = c.nearPlane, f = farPlane = c.farPlane;
	if (!(n > 0 && f > n && std::isfinite(f) && c.fieldOfView > 0 && c.fieldOfView < Pi
			&& c.orthographicHeight >= 0 && std::isfinite(c.orthographicHeight)))
		return false;
	bool ortho = c.orthographicHeight > 0;
	projection.m[5] = ortho ? 2 / c.orthographicHeight : 1 / tanf(c.fieldOfView * .5f);
	projection.m[0] = projection.m[5] * height / width;
	projection.m[10] = -(ortho ? 2 : f+n) / (f-n);
	projection.m[14] = -(ortho ? f+n : 2*f*n) / (f-n);
	projection.m[11] = ortho ? 0 : -1;
	projection.m[15] = ortho ? 1 : 0;

	// Parents need not precede children after reparenting. Resolve each
	// path once without recursing on an application-supplied hierarchy.
	std::vector<NodeID> path, order;
	bool constraints = false;
	for (NodeID id = 0; id < scene.Count(); ++id) {
		for (NodeID i = id; scene.Get(i) && !transforms[i].ready; i = scene.Parent(i))
			path.push_back(i);
		while (!path.empty()) {
			NodeID i = path.back();
			path.pop_back();
			const Node& node = scene[i];
			Transform& t = transforms[i];
			Pose pose = node.animation.Sample(scene.time, node.pose);
			t.model = Matrix::Local(pose, node.pivot);
			t.opacity = node.hidden ? 0 : Clamp(pose.opacity);
			if (i != Root) {
				const Transform& p = transforms[scene.Parent(i)];
				t.model = p.model * t.model;
				t.opacity *= p.opacity;
			}
			if (!t.model.Inverse(t.inverse, t.normal)) {
				if (i == scene.camera)
					return false;
				t.opacity = 0;
			}
			t.ready = true;
			order.push_back(i);
			constraints |= node.billboard || node.lookAt != None;
		}
	}
	// Freeze the unconstrained targets first. Mutual aims and billboards
	// then have deterministic results independent of traversal order.
	if (constraints) {
		std::vector<Vec3> targets(scene.Count());
		for (NodeID i : order)
			targets[i] = transforms[i].model.Axis(3);
		for (NodeID i : order) {
			const Node& node = scene[i];
			Transform& t = transforms[i];
			Pose pose = node.animation.Sample(scene.time, node.pose);
			NodeID target = node.billboard ? scene.camera : node.lookAt;
			if (scene.Get(target) && target != i) {
				Vec3 point = targets[target];
				if (i != Root)
					point = transforms[scene.Parent(i)].inverse.Point(point);
				Vec3 direction = point - pose.position - node.pivot;
				if (direction.Length() > 1e-6f)
					pose.rotation = Quaternion::Look(direction * (node.billboard ? -1 : 1));
			}
			t.model = Matrix::Local(pose, node.pivot);
			if (i != Root)
				t.model = transforms[scene.Parent(i)].model * t.model;
			if (!t.model.Inverse(t.inverse, t.normal) && i == scene.camera)
				return false;
		}
	}
	view = transforms[scene.camera].inverse;
	eye = transforms[scene.camera].model.Axis(3);

	std::unordered_set<const Mesh*> checked;
	for (NodeID i = 0; i < scene.Count(); ++i) {
		const Transform& t = transforms[i];
		if (!t.ready || !t.opacity || !(scene[i].mask & scene.mask))
			continue;
		const Node& node = scene[i];
		const Light& l = node.light;
		if (l.kind != Light::Off && lights.size() < 8) {
			if (shadow < 0 && l.kind == Light::Directional && l.shadowSpan > 0) {
				shadow = lights.size();
				span = l.shadowSpan;
				lightView = t.inverse;
			}
			lights.push_back({t.model.Axis(3), std::max(.001f, l.range),
				t.model.Axis(2).Unit()*-1, cosf(l.cone), l.color * l.intensity, float(l.kind)});
		}
		if (!node.mesh || node.mesh->indices.empty())
			continue;
		const Mesh& mesh = *node.mesh;
		if (checked.insert(&mesh).second) {
			if (mesh.indices.size() % 3 || mesh.indices.size() > INT32_MAX
				|| mesh.vertices.size() > INT32_MAX / sizeof(Vertex))
				return false;
			for (uint32_t index : mesh.indices) {
				if (index >= mesh.vertices.size())
					return false;
			}
		}
		const auto& texture = node.material.texture;
		float depth = -view.Point(t.model.Axis(3)).z;
		if ((texture && !texture->Valid()) || !std::isfinite(depth))
			return false;
		batches.push_back({i, depth, t.opacity < 1 || (texture && texture->alpha)});
	}
	std::stable_sort(batches.begin(), batches.end(), [](const Batch& a, const Batch& b) {
		if (a.translucent != b.translucent)
			return !a.translucent;
		return a.translucent && a.depth > b.depth;
	});
	return true;
}


static Vec3
rgb(uint32_t p)
{
	return Vec3{float((p >> 16) & 255), float((p >> 8) & 255), float(p & 255)} * (1.f/255);
}


static uint32_t
pack(Vec3 c)
{
	return 0xff000000u | (uint32_t(Clamp(c.x)*255+.5f) << 16)
		| (uint32_t(Clamp(c.y)*255+.5f) << 8) | uint32_t(Clamp(c.z)*255+.5f);
}


static Vec3
sample(const Texture& texture, float u, float v, float& opacity)
{
	float x = std::max(0.f, Clamp(u)*texture.width - .5f);
	float y = std::max(0.f, Clamp(v)*texture.height - .5f);
	int a = int(x), b = int(y);
	int dx = a + 1 < texture.width ? 1 : 0;
	int dy = b + 1 < texture.height ? texture.width : 0;
	const uint32_t* p = texture.pixels.data() + b*texture.width + a;
	x -= a;
	y -= b;
	if (texture.alpha) {
		opacity *= (((p[0] >> 24)*(1-x) + (p[dx] >> 24)*x)*(1-y)
			+ ((p[dy] >> 24)*(1-x) + (p[dy+dx] >> 24)*x)*y) / 255;
	}
	return (rgb(p[0])*(1-x) + rgb(p[dx])*x)*(1-y)
		+ (rgb(p[dy])*(1-x) + rgb(p[dy+dx])*x)*y;
}


static Vec3
shade(const Frame& frame, const Material& material, Vec3 point, Vec3 normal, Vec3 base,
	const std::vector<float>& shadow)
{
	if (material.unlit)
		return base + material.emission;
	Vec3 diffuse = frame.scene.ambient, specular;
	Vec3 eye = (frame.eye - point).Unit();
	normal = normal.Unit();
	if (material.doubleSided && normal.Dot(eye) < 0)
		normal = normal * -1;
	for (int i = 0; i < int(frame.lights.size()); ++i) {
		const Lamp& l = frame.lights[i];
		Vec3 dir = l.direction * -1;
		float amount = 1;
		if (l.kind != Light::Directional) {
			dir = l.position - point;
			amount = Clamp(1 - dir.Length()/l.range);
			amount *= amount;
			dir = dir.Unit();
			if (l.kind == Light::Spot)
				amount *= Clamp((-dir.Dot(l.direction) - l.cone) * 16);
		}
		float d = normal.Dot(dir);
		if (d <= 0 || !amount)
			continue;
		if (i == frame.shadow) {
			Vec3 p = frame.lightView.Point(point) * (1/frame.span);
			if (fabsf(p.x) < .499f && fabsf(p.y) < .499f && fabsf(p.z) < .5f) {
				const int size = Frame::kMapSize;
				int x = int((.5f+p.x)*size), y = int((.5f-p.y)*size);
				float limit = (-p.z - .003f)*frame.span;
				if (shadow[y*size+x] < limit)
					continue;
			}
		}
		diffuse = diffuse + l.color*(amount*d);
		if (material.specular > 0) {
			float h = Clamp(normal.Dot((dir+eye).Unit()));
			specular = specular + l.color*(amount * material.specular
				* powf(h, std::max(1.f, material.shininess)));
		}
	}
	return base*diffuse + specular + material.emission;
}


struct Corner {
	Vec3 camera, point, normal;
	float u, v;

	Corner Mix(const Corner& b, float t) const
	{
		return {camera*(1-t) + b.camera*t, point*(1-t) + b.point*t,
			normal*(1-t) + b.normal*t, u*(1-t) + b.u*t, v*(1-t) + b.v*t};
	}
};


class Raster {
public:
	Raster(const Frame& f, uint32_t* bits, int pitch, std::vector<float>& z)
		: frame(f), target(bits), stride(pitch/4), depth(z) {}

	void Draw();
	Hit Pick(float x, float y);

private:
	void _Mesh(const Batch&);
	void _Triangle(const Corner&, const Corner&, const Corner&);
	float _Distance(const Corner& c, int plane) const;

	const Frame& frame;
	uint32_t* target;
	int stride;
	std::vector<float>& depth;
	std::vector<Corner> vertices;
	std::vector<float> shadow;
	const Batch* batch;
	uint32_t face;
	float sampleX = 0, sampleY = 0;
	Hit hit;
};


void
Raster::Draw()
{
	depth.assign(size_t(frame.width)*frame.height, std::numeric_limits<float>::infinity());
	if (!frame.depthOnly) {
		if (frame.shadow >= 0) {
			Frame pass = frame.ShadowPass();
			Raster(pass, nullptr, 0, shadow).Draw();
		}
		for (int y = 0; y < frame.height; ++y)
			std::fill_n(target + y*stride, frame.width, pack(frame.scene.background));
	}
	for (const Batch& item : frame.batches) {
		if (!frame.depthOnly || (!item.translucent && frame.scene[item.id].castsShadow))
			_Mesh(item);
	}
}


Hit
Raster::Pick(float x, float y)
{
	sampleX = x;
	sampleY = y;
	for (const Batch& item : frame.batches) {
		if (frame.scene[item.id].pickable)
			_Mesh(item);
	}
	return hit;
}


float
Raster::_Distance(const Corner& c, int plane) const
{
	Vec3 p = c.camera;
	switch (plane) {
		case 0: return -p.z - frame.nearPlane;
		case 1: return frame.farPlane + p.z;
		case 2: return frame.W(p) + p.x * frame.projection.m[0];
		case 3: return frame.W(p) - p.x * frame.projection.m[0];
		case 4: return frame.W(p) + p.y * frame.projection.m[5];
		default: return frame.W(p) - p.y * frame.projection.m[5];
	}
}


void
Raster::_Mesh(const Batch& item)
{
	batch = &item;
	const Mesh& mesh = *frame.scene[item.id].mesh;
	const Transform& t = frame.transforms[item.id];
	vertices.resize(mesh.vertices.size());
	for (size_t i = 0; i < mesh.vertices.size(); ++i) {
		const Vertex& v = mesh.vertices[i];
		Vec3 point = t.model.Point(v.point);
		vertices[i] = {frame.view.Point(point), point, t.normal.Vector(v.normal), v.u, v.v};
	}

	for (face = 0; face < mesh.indices.size()/3; ++face) {
		// Clip all six planes before dividing by W, carrying attributes
		// through edge intersections. A convex polygon gains at most one
		// vertex per clipping plane.
		Corner storage[2][10];
		Corner* in = storage[0];
		Corner* out = storage[1];
		for (int i = 0; i < 3; i++)
			in[i] = vertices[mesh.indices[face*3+i]];
		int count = 3;
		for (int plane = 0; plane < 6 && count >= 3; plane++) {
			int n = 0;
			Corner a = in[count-1];
			float da = _Distance(a, plane);
			for (int i = 0; i < count; i++) {
				Corner b = in[i];
				float db = _Distance(b, plane);
				if ((da >= 0) != (db >= 0) && n < 10)
					out[n++] = a.Mix(b, da / (da-db));
				if (db >= 0 && n < 10)
					out[n++] = b;
				a = b;
				da = db;
			}
			std::swap(in, out);
			count = n;
		}
		for (int i = 2; i < count; i++)
			_Triangle(in[0], in[i-1], in[i]);
	}
}


static float
edge(Vec3 a, Vec3 b, float x, float y)
{
	return (b.x-a.x)*(y-a.y) - (b.y-a.y)*(x-a.x);
}


static bool
inside(float weight, Vec3 a, Vec3 b, float area)
{
	if (weight != 0)
		return weight > 0;
	// One owner for shared edges, including on translucent quads.
	return ((a.y < b.y) || (a.y == b.y && a.x > b.x)) == (area > 0);
}


void
Raster::_Triangle(const Corner& a, const Corner& b, const Corner& c)
{
	Vec3 p = frame.Screen(a.camera), q = frame.Screen(b.camera), r = frame.Screen(c.camera);
	float area = edge(p,q,r.x,r.y);
	const Material& mat = frame.scene[batch->id].material;
	if (!std::isfinite(area) || fabsf(area) < 1e-8f || (area > 0 && !mat.doubleSided))
		return;
	int x0 = std::max(0, int(std::min({p.x,q.x,r.x})));
	int x1 = std::min(frame.width-1, int(std::max({p.x,q.x,r.x})));
	int y0 = std::max(0, int(std::min({p.y,q.y,r.y})));
	int y1 = std::min(frame.height-1, int(std::max({p.y,q.y,r.y})));
	if (!target && !frame.depthOnly) {
		if (sampleX < x0 || sampleX >= x1+1 || sampleY < y0 || sampleY >= y1+1)
			return;
		x0 = x1 = int(sampleX);
		y0 = y1 = int(sampleY);
	}
	float invA = 1 / frame.W(a.camera), invB = 1 / frame.W(b.camera);
	float invC = 1 / frame.W(c.camera);
	const Scene& s = frame.scene;
	for (int y = y0; y <= y1; ++y) {
		for (int x = x0; x <= x1; ++x) {
			bool picking = !target && !frame.depthOnly;
			float sx = picking ? sampleX : x+.5f, sy = picking ? sampleY : y+.5f;
			float u = edge(q,r,sx,sy)/area, v = edge(r,p,sx,sy)/area, w = edge(p,q,sx,sy)/area;
			if (!inside(u,q,r,area) || !inside(v,r,p,area) || !inside(w,p,q,area))
				continue;
			u *= invA;
			v *= invB;
			w *= invC;
			float k = 1 / (u+v+w);
			u *= k;
			v *= k;
			w *= k;
			float z = p.z*u + q.z*v + r.z*w;
			int index = y*frame.width + x;
			if (frame.depthOnly) {
				depth[index] = std::min(depth[index], z);
				continue;
			}
			if (target ? z >= depth[index] : hit.node != None && z >= hit.distance)
				continue;
			float tu = a.u*u + b.u*v + c.u*w;
			float tv = a.v*u + b.v*v + c.v*w;
			float alpha = frame.transforms[batch->id].opacity;
			Vec3 base = mat.color;
			if (mat.texture)
				base = base*sample(*mat.texture, tu, tv, alpha);
			if (alpha <= 0)
				continue;
			if (target && mat.unlit && !batch->translucent && s.fogEnd <= s.fogStart) {
				target[y*stride+x] = pack(base + mat.emission);
				depth[index] = z;
				continue;
			}
			Vec3 point = a.point*u + b.point*v + c.point*w;
			Vec3 normal = a.normal*u + b.normal*v + c.normal*w;
			if (!target) {
				hit = {batch->id, face, point, normal.Unit(), z, tu, tv};
				continue;
			}
			Vec3 color = shade(frame, mat, point, normal, base, shadow);
			if (s.fogEnd > s.fogStart) {
				float f = Clamp((z - s.fogStart)/(s.fogEnd - s.fogStart));
				color = color*(1-f) + s.background*f;
			}
			uint32_t& pixel = target[y*stride + x];
			pixel = pack(color*alpha + rgb(pixel)*(1-alpha));
			if (!batch->translucent)
				depth[index] = z;
		}
	}
}


class SceneRenderer final : public Renderer {
public:
	explicit SceneRenderer(Backend backend) : fBackend(backend) {}

	const char* Name() const override { return fGPU ? fGPU->Name() : "CPU"; }

	bool Render(const Scene& scene, uint32_t* target, int w, int h, int pitch) override
	{
		Frame frame(scene, w, h);
		if (!target || !frame.Prepare() || pitch < w*4 || pitch % 4 || pitch > INT32_MAX/h)
			return false;
		if (!fTried && fBackend != Software) {
			fTried = true;
			fGPU.reset(CreateGPU(fBackend == OpenGL));
		}
		if (fGPU && fGPU->Render(frame, target, pitch))
			return true;
		fGPU.reset();
		if (fBackend == OpenGL)
			return false;
		Raster(frame, target, pitch, fDepth).Draw();
		return true;
	}

	bool Convert(const Scene& scene, NodeID from, Vec3 point, NodeID to, Vec3& result) override
	{
		Frame frame(scene, 1, 1);
		if (!scene.Get(from) || !scene.Get(to) || !frame.Prepare())
			return false;
		Matrix inverse, normals;
		if (!frame.transforms[to].model.Inverse(inverse, normals))
			return false;
		result = inverse.Point(frame.transforms[from].model.Point(point));
		return true;
	}

	Hit Pick(const Scene& scene, float x, float y, int w, int h) override
	{
		Frame frame(scene, w, h);
		if (!(x >= 0 && x < w && y >= 0 && y < h) || !frame.Prepare())
			return {};
		return Raster(frame, nullptr, 0, fDepth).Pick(x,y);
	}

	bool Project(const Scene& scene, NodeID node, Vec3 local, int w, int h,
		Vec3& screen) override
	{
		Frame frame(scene, w, h);
		if (!scene.Get(node) || !frame.Prepare())
			return false;
		Vec3 p = frame.view.Point(frame.transforms[node].model.Point(local));
		const Camera& camera = scene[scene.camera].camera;
		if (-p.z < camera.nearPlane || -p.z > camera.farPlane)
			return false;
		screen = frame.Screen(p);
		return true;
	}

private:
	Backend fBackend;
	bool fTried = false;
	std::unique_ptr<GPU> fGPU;
	std::vector<float> fDepth;
};

} // namespace Private
} // namespace BScene3D


extern "C" BScene3D::Renderer*
create_scene_renderer_v1(BScene3D::Renderer::Backend backend)
{
	return new(std::nothrow) BScene3D::Private::SceneRenderer(backend);
}
