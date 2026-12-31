/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef SCENE_PRIVATE_H
#define SCENE_PRIVATE_H

#include <Scene3D.h>

namespace BScene3D {
namespace Private {

inline float
Clamp(float x)
{
	return std::min(1.f, std::max(0.f, x));
}


struct Matrix {
	// Column major, affine. Projection is applied separately.
	float m[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};

	Vec3 Axis(int i) const { return {m[i*4], m[i*4+1], m[i*4+2]}; }
	void Set(int i, Vec3 v) { m[i*4] = v.x; m[i*4+1] = v.y; m[i*4+2] = v.z; }
	Vec3 Vector(Vec3 a) const { return Axis(0)*a.x + Axis(1)*a.y + Axis(2)*a.z; }
	Vec3 Point(Vec3 a) const { return Axis(3) + Vector(a); }

	Matrix operator*(const Matrix& b) const
	{
		Matrix result;
		for (int i = 0; i < 3; i++)
			result.Set(i, Vector(b.Axis(i)));
		result.Set(3, Point(b.Axis(3)));
		return result;
	}

	bool Inverse(Matrix& inverse, Matrix& normals) const
	{
		Vec3 x = Axis(0), y = Axis(1), z = Axis(2);
		float det = x.Dot(y.Cross(z));
		if (!std::isfinite(det) || fabsf(det) < 1e-12f)
			return false;
		Vec3 a = y.Cross(z)*(1/det), b = z.Cross(x)*(1/det), c = x.Cross(y)*(1/det);
		normals.Set(0, a);
		normals.Set(1, b);
		normals.Set(2, c);
		inverse.Set(0, {a.x, b.x, c.x});
		inverse.Set(1, {a.y, b.y, c.y});
		inverse.Set(2, {a.z, b.z, c.z});
		inverse.Set(3, inverse.Vector(Axis(3)) * -1);
		return true;
	}

	static Matrix Local(const Pose& pose, Vec3 pivot)
	{
		Matrix local;
		Quaternion q = pose.rotation.Unit();
		Vec3 axis = {q.x, q.y, q.z};
		for (int i = 0; i < 3; i++) {
			Vec3 v = local.Axis(i) * pose.scale;
			local.Set(i, v + axis.Cross(axis.Cross(v) + v*q.w)*2);
		}
		local.Set(3, pose.position + pivot - local.Vector(pivot));
		return local;
	}
};


struct Transform {
	Matrix model, inverse, normal;
	float opacity = 1;
	bool ready = false;
};

struct Lamp {
	Vec3 position;
	float range;
	Vec3 direction;
	float cone;
	Vec3 color;
	float kind;
};

struct Batch {
	NodeID id;
	float depth;
	bool translucent;
};

struct Frame {
	const Scene& scene;
	int width, height;
	std::vector<Transform> transforms;
	std::vector<Batch> batches;
	std::vector<Lamp> lights;
	Matrix view, projection;
	Vec3 eye;
	int shadow = -1;
	Matrix lightView;
	float span = 0;
	float nearPlane = 0, farPlane = 0;
	static constexpr int kMapSize = 512;
	bool depthOnly = false;

	Frame ShadowPass() const
	{
		Frame pass = *this;
		pass.width = pass.height = kMapSize;
		pass.depthOnly = true;
		pass.view = lightView;
		pass.projection = Matrix{};
		pass.projection.m[0] = pass.projection.m[5] = 2/span;
		pass.projection.m[10] = -2/span;
		pass.nearPlane = -span/2;
		pass.farPlane = span/2;
		return pass;
	}

	Frame(const Scene& s, int w, int h)
		: scene(s), width(w), height(h), transforms(s.Count()) {}

	bool Prepare();
	bool Ortho() const { return projection.m[15] != 0; }
	float W(Vec3 camera) const { return Ortho() ? 1 : -camera.z; }
	Vec3 Screen(Vec3 camera) const
	{
		float w = W(camera);
		return {(1 + camera.x * projection.m[0] / w) * width * .5f,
			(1 - camera.y * projection.m[5] / w) * height * .5f, -camera.z};
	}
};


class GPU {
public:
	virtual ~GPU() {}
	virtual bool Render(const Frame& frame, uint32_t* bits, int pitch) = 0;
	virtual const char* Name() const = 0;
};

GPU* CreateGPU(bool allowSoftware);

} // namespace Private
} // namespace BScene3D
#endif
