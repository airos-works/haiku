/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef _SCENE_MOTION_H
#define _SCENE_MOTION_H

#include <Scene3D.h>


namespace BScene3D {

// Sphere colliders in the coordinate system of one parent. An inverse mass
// of zero gives a stationary body. Distances and velocities are in scene units.
struct Body {
	NodeID node = None;
	Vec3 velocity, spin;
	float radius = .5f;
	float inverseMass = 1;
	float restitution = .5f;
	uint32_t category = 1, collidesWith = ~0u;

	void Impulse(Vec3 impulse) { velocity = velocity + impulse*inverseMass; }
};


struct Contact {
	NodeID a, b;	// b == None for a floor contact
	Vec3 normal;
	float impulse;
};


class Dynamics {
public:
	std::vector<Body> bodies;
	std::vector<Contact> contacts;
	Vec3 gravity = {0,-9.81f,0};
	NodeID parent = Root;
	bool floorEnabled = false;
	float floorHeight = 0;

	// The caller controls scene.time. Discard excess time after a pause.
	void Advance(Scene& scene, double seconds)
	{
		contacts.clear();
		if (!(seconds > 0))
			return;
		fTime += std::min(.25, seconds);
		const double tick = 1./120;
		while (fTime + 1e-12 >= tick) {
			_Step(scene, float(tick));
			fTime -= tick;
		}
	}

private:
	void _Step(Scene& scene, float dt)
	{
		for (Body& body : bodies) {
			if (!scene.Get(body.node) || scene.Parent(body.node) != parent
				|| body.inverseMass <= 0)
				continue;
			Pose& pose = scene[body.node].pose;
			body.velocity = body.velocity + gravity*dt;
			pose.position = pose.position + body.velocity*dt;
			float speed = body.spin.Length();
			if (speed > 0)
				pose.rotation = (Quaternion::Axis(body.spin, speed*dt)*pose.rotation).Unit();
			if (floorEnabled && pose.position.y < floorHeight + body.radius) {
				pose.position.y = floorHeight + body.radius;
				if (body.velocity.y < 0) {
					float delta = -body.velocity.y*(1+body.restitution);
					body.velocity.y += delta;
					contacts.push_back({body.node,None,{0,1,0},delta/body.inverseMass});
				}
			}
		}
		for (size_t i = 0; i < bodies.size(); i++) {
			Body& a = bodies[i];
			if (!scene.Get(a.node) || scene.Parent(a.node) != parent)
				continue;
			for (size_t j = 0; j < i; j++) {
				Body& b = bodies[j];
				if (!scene.Get(b.node) || scene.Parent(b.node) != parent || a.node == b.node
					|| !(a.category & b.collidesWith) || !(b.category & a.collidesWith))
					continue;
				float mass = a.inverseMass + b.inverseMass;
				if (mass <= 0)
					continue;
				Vec3& pa = scene[a.node].pose.position;
				Vec3& pb = scene[b.node].pose.position;
				Vec3 delta = pa - pb;
				float d = delta.Length();
				float penetration = a.radius + b.radius - d;
				if (penetration <= 0)
					continue;
				Vec3 n = d > 1e-6f ? delta*(1/d) : Vec3{1,0,0};
				pa = pa + n*(penetration*a.inverseMass/mass);
				pb = pb - n*(penetration*b.inverseMass/mass);
				float speed = n.Dot(a.velocity - b.velocity);
				if (speed >= 0)
					continue;
				float impulse = -(1+std::min(a.restitution,b.restitution))*speed/mass;
				a.Impulse(n*impulse);
				b.Impulse(n*(-impulse));
				contacts.push_back({a.node,b.node,n,impulse});
			}
		}
	}

	double fTime = 0;
};


// Reuse a bounded pool of billboard nodes. All particles share one mesh
// and texture. Stop emitting with rate = 0 and let existing particles age.
class Emitter {
public:
	explicit Emitter(size_t capacity = 128, uint32_t seed = 1)
		: fPool(capacity), fSeed(seed) {}

	Material material;
	Vec3 origin, velocity = {0,1,0}, spread = {1,0,1}, acceleration;
	float rate = 20, lifetime = 1, size = .1f;
	NodeID parent = Root;

	void Advance(Scene& scene, double seconds)
	{
		if (!(seconds > 0) || lifetime <= 0 || !scene.Get(parent))
			return;
		float dt = float(std::min(.25, seconds));
		fBirths = std::min(double(fPool.size()), fBirths + dt*std::max(rate,0.f));
		for (Particle& p : fPool) {
			p.age += dt;
			Node* node = scene.Get(p.id);
			if (!node || p.age >= lifetime) {
				if (node)
					node->hidden = true;
				if (fBirths < 1)
					continue;
				fBirths--;
				if (!node) {
					p.id = scene.Add(parent);
					node = scene.Get(p.id);
					node->mesh = fQuad;
					node->billboard = true;
					node->castsShadow = node->pickable = false;
				}
				node->hidden = false;
				node->material = material;
				node->pose.position = origin;
				node->pose.scale = {size,size,size};
				p.velocity = velocity + Vec3{_Random(),_Random(),_Random()}*spread;
				p.age = 0;
			} else {
				node->pose.position = node->pose.position + p.velocity*dt
					+ acceleration*(.5f*dt*dt);
				p.velocity = p.velocity + acceleration*dt;
			}
			node->pose.opacity = 1 - p.age/lifetime;
		}
		// Drop births that didn't fit instead of emitting a delayed burst.
		fBirths -= floor(fBirths);
	}

	void Clear(Scene& scene)
	{
		for (Particle& p : fPool) {
			scene.Remove(p.id);
			p = {};
		}
		fBirths = 0;
	}

private:
	struct Particle {
		NodeID id = None;
		Vec3 velocity;
		float age = 0;
	};

	float _Random()
	{
		fSeed = 1664525*fSeed + 1013904223;
		return float(fSeed >> 8)/8388608.f - 1;
	}

	std::vector<Particle> fPool;
	std::shared_ptr<Mesh> fQuad = Mesh::Plane();
	double fBirths = 0;
	uint32_t fSeed;
};

} // namespace BScene3D
#endif
