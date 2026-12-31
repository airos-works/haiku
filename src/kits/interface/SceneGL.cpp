/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#include "ScenePrivate.h"

#include <cstddef>
#include <cstring>
#include <dlfcn.h>
#include <map>


namespace BScene3D {
namespace Private {
namespace {

// The minimum image has no GL headers or libraries. Keep the driver optional,
// as in app_server's GLES compositor. EGL displays are shared by the team.
using Handle = void*;
using NameID = unsigned;
using Boolean = unsigned;

const char* kVertex = R"(#version 300 es
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
layout(location=2) in vec2 uv;
uniform mat4 model, view, projection, normals;
out vec3 world, direction;
out vec2 coord;
out float depth;
void main()
{
	vec4 point = model * vec4(position, 1);
	world = point.xyz;
	direction = mat3(normals) * normal;
	coord = uv;
	vec4 camera = view * point;
	depth = -camera.z;
	gl_Position = projection * camera;
	gl_Position.y *= -1.0;
}
)";


const char* kFragment = R"(#version 300 es
precision highp float;
in vec3 world, direction;
in vec2 coord;
in float depth;
out vec4 pixel;
uniform sampler2D image;
uniform vec3 base, ambient, emission, background, eye;
uniform vec4 params, fog;
uniform int count, depthOnly, shadowLight, twoSided;
uniform highp sampler2D shadowMap;
uniform mat4 lightView;
uniform float span;
uniform vec4 lamps[24];

vec3 unit(vec3 v)
{
	return v * inversesqrt(max(dot(v,v), 1e-24));
}

void main()
{
	if (depthOnly != 0) {
		pixel = vec4(0);
		return;
	}
	vec4 sampleColor = fog.z > 0.0 ? texture(image, coord).bgra : vec4(1);
	float alpha = params.x * (fog.w > 0.0 ? sampleColor.a : 1.0);
	vec3 diffuse = params.w > 0.0 ? vec3(1) : ambient;
	vec3 specular = vec3(0);
	if (params.w == 0.0) {
		vec3 v = unit(eye-world);
		vec3 n = unit(direction);
		if (twoSided != 0 && dot(v,n) < 0.0)
			n = -n;
		for (int i = 0; i < count; i++) {
			vec4 pos = lamps[3*i];
			vec4 axis = lamps[3*i+1];
			vec4 light = lamps[3*i+2];
			vec3 l = -axis.xyz;
			float s = 1.0;
			if (light.w > 1.5) {
				l = pos.xyz - world;
				s = clamp(1.0 - length(l)/pos.w, 0.0, 1.0);
				s *= s;
				l = unit(l);
				if (light.w > 2.5)
					s *= clamp((-dot(l, axis.xyz)-axis.w)*16.0, 0.0, 1.0);
			}
			float d = dot(n,l);
			if (d <= 0.0 || s == 0.0)
				continue;
			if (i == shadowLight) {
				vec3 p = (lightView * vec4(world, 1.0)).xyz / span;
				if (abs(p.x) < .499 && abs(p.y) < .499 && abs(p.z) < .5
						&& texture(shadowMap, vec2(.5+p.x,.5-p.y)).r < .5-p.z-.003)
					continue;
			}
			diffuse += light.rgb * (s*d);
			float h = clamp(dot(n,unit(v+l)), 0.0, 1.0);
			specular += light.rgb * (s * abs(params.y) * pow(h, max(1.0,params.z)));
		}
	}
	vec3 rgb = base * sampleColor.rgb * diffuse + specular + emission;
	if (fog.y > fog.x)
		rgb = mix(rgb, background, clamp((depth-fog.x)/(fog.y-fog.x), 0.0, 1.0));
	pixel = vec4(rgb.bgr, alpha);
}
)";


struct Context : GPU {
	~Context() override;
	bool Render(const Frame&, uint32_t*, int) override;
	const char* Name() const override { return renderer.c_str(); }
	bool Load();
	bool Setup(int width, int height);
	bool Draw(const Frame&, uint32_t*, int);
	unsigned Shader(unsigned type, const char* text);
	int Uniform(const char* name) { return GetUniformLocation(program, name); }
	void MatrixUniform(const char* name, const Matrix& m)
	{
		UniformMatrix4fv(Uniform(name), 1, 0, m.m);
	}
	void Color(const char* name, Vec3 c) { Uniform3f(Uniform(name), c.x, c.y, c.z); }

	struct Resource {
		std::weak_ptr<void> owner;
		uint64_t revision = 0;
		unsigned names[2] = {};
		bool used = false;
	};
	std::map<const Mesh*, Resource> meshes;
	std::map<const Texture*, Resource> textures;
	Handle display = nullptr, config = nullptr, context = nullptr, surface = nullptr;
	unsigned program = 0, shadowMap = 0, shadowBuffer = 0;
	int width = 0, height = 0;
	bool allowSoftware = false;
	std::string renderer;

	Handle (*GetDisplay)(Handle);
	Handle (*GetCurrentContext)();
	Boolean (*Initialize)(Handle, int*, int*);
	Boolean (*BindAPI)(unsigned);
	unsigned (*QueryAPI)();
	Boolean (*ChooseConfig)(Handle, const int*, Handle*, int, int*);
	Handle (*CreateContext)(Handle, Handle, Handle, const int*);
	Handle (*CreatePbufferSurface)(Handle, Handle, const int*);
	Boolean (*MakeCurrent)(Handle, Handle, Handle, Handle);
	Boolean (*DestroySurface)(Handle, Handle);
	Boolean (*DestroyContext)(Handle, Handle);
	const unsigned char* (*GetString)(unsigned);
	unsigned (*GetError)();
	unsigned (*CreateShader)(unsigned);
	void (*ShaderSource)(unsigned, int, const char* const*, const int*);
	void (*CompileShader)(unsigned);
	void (*DeleteShader)(unsigned);
	unsigned (*CreateProgram)();
	void (*AttachShader)(unsigned, unsigned);
	void (*LinkProgram)(unsigned);
	void (*GetProgramiv)(unsigned, unsigned, int*);
	void (*UseProgram)(unsigned);
	int (*GetUniformLocation)(unsigned, const char*);
	void (*UniformMatrix4fv)(int, int, unsigned char, const float*);
	void (*Uniform4fv)(int, int, const float*);
	void (*Uniform4f)(int, float, float, float, float);
	void (*Uniform3f)(int, float, float, float);
	void (*Uniform1i)(int, int);
	void (*Viewport)(int, int, int, int);
	void (*Enable)(unsigned);
	void (*Disable)(unsigned);
	void (*ClearColor)(float, float, float, float);
	void (*Clear)(unsigned);
	void (*FrontFace)(unsigned);
	void (*DepthMask)(unsigned char);
	void (*BlendFuncSeparate)(unsigned, unsigned, unsigned, unsigned);
	void (*GenBuffers)(int, unsigned*);
	void (*DeleteBuffers)(int, const unsigned*);
	void (*BindBuffer)(unsigned, unsigned);
	void (*BufferData)(unsigned, ptrdiff_t, const void*, unsigned);
	void (*VertexAttribPointer)(unsigned, int, unsigned, unsigned char, int, const void*);
	void (*EnableVertexAttribArray)(unsigned);
	void (*DrawElements)(unsigned, int, unsigned, const void*);
	void (*GenTextures)(int, unsigned*);
	void (*DeleteTextures)(int, const unsigned*);
	void (*BindTexture)(unsigned, unsigned);
	void (*TexParameteri)(unsigned, unsigned, int);
	void (*TexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
	void (*ActiveTexture)(unsigned);
	void (*GenFramebuffers)(int, unsigned*);
	void (*BindFramebuffer)(unsigned, unsigned);
	void (*FramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
	unsigned (*CheckFramebufferStatus)(unsigned);
	void (*DrawBuffers)(int, const unsigned*);
	void (*ReadBuffer)(unsigned);
	void (*Uniform1f)(int, float);
	void (*PixelStorei)(unsigned, int);
	void (*ReadPixels)(int, int, int, int, unsigned, unsigned, void*);
};


bool
Context::Load()
{
	static Handle egl = dlopen("libEGL.so.1", RTLD_NOW);
	static Handle gl = dlopen("libGLESv2.so.2", RTLD_NOW);
	if (!egl || !gl)
		return false;
#define LOAD(lib, name) \
	name = reinterpret_cast<decltype(name)>(dlsym(lib, #lib #name)); \
	if (!name) return false
	LOAD(egl, GetDisplay);
	LOAD(egl, GetCurrentContext);
	LOAD(egl, Initialize);
	LOAD(egl, BindAPI);
	LOAD(egl, QueryAPI);
	LOAD(egl, ChooseConfig);
	LOAD(egl, CreateContext);
	LOAD(egl, CreatePbufferSurface);
	LOAD(egl, MakeCurrent);
	LOAD(egl, DestroySurface);
	LOAD(egl, DestroyContext);
	LOAD(gl, GetString);
	LOAD(gl, GetError);
	LOAD(gl, CreateShader);
	LOAD(gl, ShaderSource);
	LOAD(gl, CompileShader);
	LOAD(gl, DeleteShader);
	LOAD(gl, CreateProgram);
	LOAD(gl, AttachShader);
	LOAD(gl, LinkProgram);
	LOAD(gl, GetProgramiv);
	LOAD(gl, UseProgram);
	LOAD(gl, GetUniformLocation);
	LOAD(gl, UniformMatrix4fv);
	LOAD(gl, Uniform4fv);
	LOAD(gl, Uniform4f);
	LOAD(gl, Uniform3f);
	LOAD(gl, Uniform1i);
	LOAD(gl, Viewport);
	LOAD(gl, Enable);
	LOAD(gl, Disable);
	LOAD(gl, ClearColor);
	LOAD(gl, Clear);
	LOAD(gl, FrontFace);
	LOAD(gl, DepthMask);
	LOAD(gl, BlendFuncSeparate);
	LOAD(gl, GenBuffers);
	LOAD(gl, DeleteBuffers);
	LOAD(gl, BindBuffer);
	LOAD(gl, BufferData);
	LOAD(gl, VertexAttribPointer);
	LOAD(gl, EnableVertexAttribArray);
	LOAD(gl, DrawElements);
	LOAD(gl, GenTextures);
	LOAD(gl, DeleteTextures);
	LOAD(gl, BindTexture);
	LOAD(gl, TexParameteri);
	LOAD(gl, TexImage2D);
	LOAD(gl, ActiveTexture);
	LOAD(gl, GenFramebuffers);
	LOAD(gl, BindFramebuffer);
	LOAD(gl, FramebufferTexture2D);
	LOAD(gl, CheckFramebufferStatus);
	LOAD(gl, DrawBuffers);
	LOAD(gl, ReadBuffer);
	LOAD(gl, Uniform1f);
	LOAD(gl, PixelStorei);
	LOAD(gl, ReadPixels);
#undef LOAD
	display = GetDisplay(nullptr);
	return display && Initialize(display, nullptr, nullptr);
}


Context::~Context()
{
	if (surface)
		DestroySurface(display, surface);
	if (context)
		DestroyContext(display, context);
}


unsigned
Context::Shader(unsigned type, const char* text)
{
	unsigned shader = CreateShader(type);
	ShaderSource(shader, 1, &text, nullptr);
	CompileShader(shader);
	return shader;
}


bool
Context::Setup(int w, int h)
{
	const int end = 0x3038;
	if (!context) {
		// RGBA8, depth buffer, ES3 pbuffer.
		const int attrs[] = {0x3033,1, 0x3040,0x40, 0x3024,8, 0x3023,8,
			0x3022,8, 0x3021,8, 0x3025,24, end};
		const int api[] = {0x3098,3,end};
		int count = 0;
		if (!ChooseConfig(display, attrs, &config, 1, &count) || !count)
			return false;
		context = CreateContext(display, config, nullptr, api);
		if (!context)
			return false;
	}
	if (w != width || h != height) {
		if (surface)
			DestroySurface(display, surface);
		const int size[] = {0x3057,w, 0x3056,h, end};
		surface = CreatePbufferSurface(display, config, size);
		width = w;
		height = h;
	}
	if (!surface || !MakeCurrent(display, surface, surface, context))
		return false;
	if (program)
		return true;
	const char* name = (const char*)GetString(0x1f01);
	if (!name)
		return false;
	renderer = name;
	if (!allowSoftware) {
		for (const char* sw : {"llvmpipe", "softpipe", "lavapipe", "swrast", "SwiftShader",
				"Software Rasterizer"}) {
			if (renderer.find(sw) != std::string::npos)
				return false;
		}
	}
	unsigned vertex = Shader(0x8b31, kVertex), fragment = Shader(0x8b30, kFragment);
	program = CreateProgram();
	AttachShader(program, vertex);
	AttachShader(program, fragment);
	LinkProgram(program);
	DeleteShader(vertex);
	DeleteShader(fragment);
	int ok = 0;
	GetProgramiv(program, 0x8b82, &ok);
	if (!ok)
		return false;
	UseProgram(program);
	Enable(0x0b71); // depth test
	Disable(0x0bd0); // dither
	FrontFace(0x0900); // top-down output reverses winding
	BlendFuncSeparate(0x0302, 0x0303, 0, 1);
	for (int i = 0; i < 3; i++)
		EnableVertexAttribArray(i);
	return true;
}


bool
Context::Render(const Frame& frame, uint32_t* pixels, int pitch)
{
	// Never replace a GL context the caller has made current on this thread.
	if (GetCurrentContext())
		return false;
	unsigned previous = QueryAPI();
	if (!BindAPI(0x30a0))
		return false;
	bool ok = Setup(frame.width, frame.height) && Draw(frame, pixels, pitch);
	MakeCurrent(display, nullptr, nullptr, nullptr);
	BindAPI(previous);
	return ok;
}


bool
Context::Draw(const Frame& frame, uint32_t* pixels, int pitch)
{
	const Scene& s = frame.scene;
	if (!frame.depthOnly && frame.shadow >= 0) {
		// Depth-only FBO. Keep the light's depth texture on the device.
		ActiveTexture(0x84c1);
		if (!shadowMap) {
			GenTextures(1, &shadowMap);
			BindTexture(0x0de1, shadowMap);
			TexParameteri(0x0de1, 0x2800, 0x2600);
			TexParameteri(0x0de1, 0x2801, 0x2600);
			TexImage2D(0x0de1, 0, 0x81a6, Frame::kMapSize, Frame::kMapSize, 0, 0x1902,
				0x1405, nullptr);
			GenFramebuffers(1, &shadowBuffer);
			BindFramebuffer(0x8d40, shadowBuffer);
			FramebufferTexture2D(0x8d40, 0x8d00, 0x0de1, shadowMap, 0);
			unsigned none = 0;
			DrawBuffers(1, &none);
			ReadBuffer(0);
			if (CheckFramebufferStatus(0x8d40) != 0x8cd5)
				return false;
		}
		BindTexture(0x0de1, 0);
		ActiveTexture(0x84c0);
		BindFramebuffer(0x8d40, shadowBuffer);
		if (!Draw(frame.ShadowPass(), nullptr, 0))
			return false;
		BindFramebuffer(0x8d40, 0);
		ActiveTexture(0x84c1);
		BindTexture(0x0de1, shadowMap);
		ActiveTexture(0x84c0);
	}
	Uniform1i(Uniform("shadowMap"), 1);
	Uniform1i(Uniform("depthOnly"), frame.depthOnly);
	Uniform1i(Uniform("shadowLight"), frame.shadow);
	Uniform1f(Uniform("span"), frame.span);
	MatrixUniform("lightView", frame.lightView);
	Viewport(0, 0, frame.width, frame.height);
	DepthMask(1);
	ClearColor(s.background.z, s.background.y, s.background.x, 1);
	Clear(0x4100);
	MatrixUniform("view", frame.view);
	MatrixUniform("projection", frame.projection);
	Color("eye", frame.eye);
	Color("ambient", s.ambient);
	Color("background", s.background);
	Uniform1i(Uniform("count"), frame.lights.size());
	static_assert(sizeof(Lamp) == 12*sizeof(float), "light packing");
	if (!frame.lights.empty())
		Uniform4fv(Uniform("lamps[0]"), frame.lights.size()*3, &frame.lights[0].position.x);

	const unsigned array = 0x8892, elements = 0x8893, texture = 0x0de1;
	for (const Batch& batch : frame.batches) {
		const Node& n = s[batch.id];
		if (frame.depthOnly && (batch.translucent || !n.castsShadow))
			continue;
		const Transform& t = frame.transforms[batch.id];
		const Material& m = n.material;
		MatrixUniform("model", t.model);
		MatrixUniform("normals", t.normal);
		Color("base", m.color);
		Color("emission", m.emission);
		Uniform1i(Uniform("twoSided"), m.doubleSided);
		Uniform4f(Uniform("params"), t.opacity, std::max(m.specular, 0.f), m.shininess, m.unlit);
		Uniform4f(Uniform("fog"), s.fogStart, s.fogEnd,
			m.texture != nullptr, m.texture && m.texture->alpha);
		(m.doubleSided ? Disable : Enable)(0x0b44); // cull back faces
		(batch.translucent ? Enable : Disable)(0x0be2);
		DepthMask(!batch.translucent);
		if (m.texture) {
			const Texture& image = *m.texture;
			Resource& entry = textures[&image];
			entry.used = true;
			if (!entry.names[0])
				GenTextures(1, entry.names);
			BindTexture(texture, entry.names[0]);
			if (entry.owner.expired() || entry.revision != image.revision) {
				TexParameteri(texture, 0x2801, 0x2601); // linear
				TexParameteri(texture, 0x2800, 0x2601);
				TexParameteri(texture, 0x2802, 0x812f); // clamp to edge
				TexParameteri(texture, 0x2803, 0x812f);
				TexImage2D(texture, 0, 0x8058, image.width, image.height, 0, 0x1908, 0x1401,
					image.pixels.data());
				entry.owner = m.texture;
				entry.revision = image.revision;
			}
		}
		const Mesh& mesh = *n.mesh;
		Resource& entry = meshes[&mesh];
		entry.used = true;
		if (!entry.names[0])
			GenBuffers(2, entry.names);
		BindBuffer(array, entry.names[0]);
		BindBuffer(elements, entry.names[1]);
		if (entry.owner.expired() || entry.revision != mesh.revision) {
			BufferData(array, mesh.vertices.size()*sizeof(Vertex), mesh.vertices.data(), 0x88e4);
			BufferData(elements, mesh.indices.size()*sizeof(uint32_t), mesh.indices.data(), 0x88e4);
			entry.owner = n.mesh;
			entry.revision = mesh.revision;
		}
		VertexAttribPointer(0, 3, 0x1406, 0, sizeof(Vertex), nullptr);
		VertexAttribPointer(1, 3, 0x1406, 0, sizeof(Vertex), (void*)offsetof(Vertex, normal));
		VertexAttribPointer(2, 2, 0x1406, 0, sizeof(Vertex), (void*)offsetof(Vertex, u));
		DrawElements(4, mesh.indices.size(), 0x1405, nullptr);
	}
	if (frame.depthOnly)
		return GetError() == 0;
	for (auto it = meshes.begin(); it != meshes.end();) {
		if (!it->second.used) {
			DeleteBuffers(2, it->second.names);
			it = meshes.erase(it);
		} else
			(it++)->second.used = false;
	}
	for (auto it = textures.begin(); it != textures.end();) {
		if (!it->second.used) {
			DeleteTextures(1, it->second.names);
			it = textures.erase(it);
		} else
			(it++)->second.used = false;
	}
	PixelStorei(0x0d02, pitch/4); // GL_PACK_ROW_LENGTH
	ReadPixels(0, 0, width, height, 0x1908, 0x1401, pixels);
	return GetError() == 0;
}

} // anonymous namespace


GPU*
CreateGPU(bool allowSoftware)
{
	std::unique_ptr<Context> gpu(new Context);
	gpu->allowSoftware = allowSoftware;
	return gpu->Load() ? gpu.release() : nullptr;
}

} // namespace Private
} // namespace BScene3D
