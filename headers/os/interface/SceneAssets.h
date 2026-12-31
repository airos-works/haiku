/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef _SCENE_ASSETS_H
#define _SCENE_ASSETS_H

#include <Scene3D.h>
#include <sstream>


namespace BScene3D {

// Parse geometry only. Never open referenced material files. Faces must be
// convex; both positive and relative indices are supported.
inline std::shared_ptr<Mesh>
ReadOBJ(std::istream& input)
{
	std::vector<Vec3> points, normals, uv;
	auto mesh = std::make_shared<Mesh>();
	auto read = [](std::istream& in, const std::vector<Vec3>& data, Vec3& out) {
		int index;
		if (!(in >> index) || !index)
			return false;
		int64_t i = index > 0 ? index - 1 : int64_t(data.size()) + index;
		if (i < 0 || size_t(i) >= data.size())
			return false;
		out = data[i];
		return true;
	};
	std::string line;
	while (std::getline(input, line)) {
		if (line.size() > 1024*1024)
			return nullptr;
		std::istringstream data(line);
		std::string word;
		data >> word;
		if (word == "v" || word == "vn" || word == "vt") {
			Vec3 value;
			if (!(data >> value.x >> value.y) || (word != "vt" && !(data >> value.z))
				|| !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z))
				return nullptr;
			auto& list = word == "v" ? points : word == "vn" ? normals : uv;
			if (list.size() >= 4000000)
				return nullptr;
			list.push_back(value);
		} else if (word == "f") {
			size_t first = mesh->vertices.size();
			while (data >> word && word[0] != '#') {
				std::istringstream fields(word);
				Vertex vertex;
				if (!read(fields,points,vertex.point))
					return nullptr;
				if (fields.peek() == '/') {
					fields.get();
					if (fields.peek() != '/') {
						Vec3 coords;
						if (!read(fields,uv,coords))
							return nullptr;
						vertex.u = coords.x;
						vertex.v = 1 - coords.y;
					}
					if (fields.peek() == '/') {
						fields.get();
						if (!read(fields,normals,vertex.normal))
							return nullptr;
					}
				}
				if (fields.peek() != std::char_traits<char>::eof() || mesh->vertices.size() >= 4000000)
					return nullptr;
				mesh->vertices.push_back(vertex);
			}
			size_t end = mesh->vertices.size();
			if (end - first < 3)
				return nullptr;
			Vec3 a = mesh->vertices[first].point;
			Vec3 normal = (mesh->vertices[first+1].point - a)
				.Cross(mesh->vertices[end-1].point - a).Unit();
			for (size_t i = first; i < end; ++i) {
				if (mesh->vertices[i].normal.Length() == 0)
					mesh->vertices[i].normal = normal;
				if (i > first + 1) {
					mesh->indices.push_back(first);
					mesh->indices.push_back(i-1);
					mesh->indices.push_back(i);
				}
			}
		}
	}
	return input.bad() || mesh->indices.empty() ? nullptr : mesh;
}


struct Morph {
	std::shared_ptr<const Mesh> target;
	float weight = 0;
};


struct Influence {
	uint32_t vertex;
	NodeID joint;
	float weight;
};


// Bind each joint in its rest pose, then combine morph targets and skeletal
// animation. Keep the output separate so shared source meshes stay immutable.
class Deformer {
public:
	std::vector<Morph> shapes;

	bool Bind(Renderer& renderer, Scene& scene, NodeID object,
		const std::vector<Influence>& weights)
	{
		if (!scene.Get(object) || !scene[object].mesh)
			return false;
		const Mesh& source = *scene[object].mesh;
		std::vector<Bone> bones;
		for (auto& item : weights) {
			if (item.vertex >= source.vertices.size() || !scene.Get(item.joint)
				|| !(item.weight >= 0) || !std::isfinite(item.weight))
				return false;
			auto bone = std::find_if(bones.begin(), bones.end(),
				[&](const Bone& b) { return b.id == item.joint; });
			if (bone == bones.end()) {
				Bone b;
				b.id = item.joint;
				if (!b.bind.Measure(renderer,scene,object,b.id))
					return false;
				bones.push_back(b);
				bone = bones.end()-1;
			}
			bone->links.push_back(item);
		}
		fBones.swap(bones);
		fNode = object;
		fSource = scene[object].mesh;
		fOutput = std::make_shared<Mesh>(*fSource);
		scene[object].mesh = fOutput;
		return true;
	}

	bool Update(Renderer& renderer, Scene& scene)
	{
		if (!scene.Get(fNode) || scene[fNode].mesh != fOutput)
			return false;
		const auto& vertices = fSource->vertices;
		for (const Morph& shape : shapes) {
			if (!shape.target || shape.target->vertices.size() != vertices.size())
				return false;
		}
		for (Bone& bone : fBones) {
			if (!bone.current.Measure(renderer,scene,bone.id,fNode))
				return false;
		}
		auto& result = fOutput->vertices;
		result = vertices;
		for (const Morph& shape : shapes) {
			for (size_t i = 0; i < vertices.size(); i++) {
				const Vertex& v = shape.target->vertices[i];
				result[i].point = result[i].point + (v.point - vertices[i].point)*shape.weight;
				result[i].normal = result[i].normal + (v.normal - vertices[i].normal)*shape.weight;
			}
		}
		fSums.assign(vertices.size(), Sum{});
		for (const Bone& b : fBones) {
			for (const Influence& link : b.links) {
				Sum& sum = fSums[link.vertex];
				const Vertex& v = result[link.vertex];
				sum.point = sum.point + b.current.Point(b.bind.Point(v.point))*link.weight;
				sum.normal = sum.normal + b.current.Normal(b.bind.Normal(v.normal))*link.weight;
				sum.weight += link.weight;
			}
		}
		for (size_t i = 0; i < vertices.size(); ++i) {
			const Sum& sum = fSums[i];
			if (sum.weight > 0) {
				result[i].point = sum.point*(1/sum.weight);
				result[i].normal = sum.normal.Unit();
			}
		}
		fOutput->revision++;
		return true;
	}

private:
	struct Affine {
		Vec3 origin, x, y, z;
		bool Measure(Renderer& r, Scene& s, NodeID from, NodeID to)
		{
			if (!r.Convert(s,from,{},to,origin) || !r.Convert(s,from,{1,0,0},to,x)
				|| !r.Convert(s,from,{0,1,0},to,y) || !r.Convert(s,from,{0,0,1},to,z))
				return false;
			x = x-origin;
			y = y-origin;
			z = z-origin;
			return fabsf(x.Dot(y.Cross(z))) > 1e-12f;
		}
		Vec3 Point(Vec3 v) const { return origin + x*v.x + y*v.y + z*v.z; }
		Vec3 Normal(Vec3 v) const
		{
			return (y.Cross(z)*v.x + z.Cross(x)*v.y + x.Cross(y)*v.z)*(1/x.Dot(y.Cross(z)));
		}
	};
	struct Bone {
		NodeID id;
		Affine bind, current;
		std::vector<Influence> links;
	};
	struct Sum {
		Vec3 point, normal;
		float weight = 0;
	};

	NodeID fNode = None;
	std::shared_ptr<Mesh> fSource, fOutput;
	std::vector<Bone> fBones;
	std::vector<Sum> fSums;
};

} // namespace BScene3D
#endif
