/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#include "GLESCompositor.h"

#include <dlfcn.h>
#include <new>
#include <stdio.h>
#include <string.h>
#include <unistd.h>


// The minimum image has neither EGL nor GLES. Resolve the small ES 3
// subset at runtime, without requiring a GL sysroot to build app_server.
namespace {
typedef unsigned int Name;
typedef void* Handle;
typedef unsigned int Boolean;
typedef void (*Proc)();
enum {
	GL_VERSION = 0x1f02, GL_RENDERER = 0x1f01, GL_EXTENSIONS = 0x1f03,
	GL_TEXTURE_2D = 0x0de1, GL_TEXTURE0 = 0x84c0, GL_TEXTURE1 = 0x84c1,
	GL_TEXTURE_MIN_FILTER = 0x2801, GL_TEXTURE_MAG_FILTER = 0x2800,
	GL_NEAREST = 0x2600, GL_RGBA = 0x1908, GL_RGBA8 = 0x8058,
	GL_BGRA_EXT = 0x80e1, GL_PACK_ROW_LENGTH = 0x0d02,
	GL_R8 = 0x8229, GL_RED = 0x1903, GL_UNSIGNED_BYTE = 0x1401,
	GL_UNPACK_ALIGNMENT = 0x0cf5, GL_UNPACK_ROW_LENGTH = 0x0cf2,
	GL_MAX_TEXTURE_SIZE = 0x0d33, GL_SCISSOR_TEST = 0x0c11, GL_DITHER = 0x0bd0,
	GL_COLOR_BUFFER_BIT = 0x4000, GL_FRAMEBUFFER = 0x8d40,
	GL_COLOR_ATTACHMENT0 = 0x8ce0, GL_FRAMEBUFFER_COMPLETE = 0x8cd5,
	GL_VERTEX_SHADER = 0x8b31, GL_FRAGMENT_SHADER = 0x8b30,
	GL_LINK_STATUS = 0x8b82, GL_TRIANGLES = 4,
	GL_SYNC_GPU_COMMANDS_COMPLETE = 0x9117, GL_SYNC_FLUSH_COMMANDS_BIT = 1,
	GL_ALREADY_SIGNALED = 0x911a, GL_TIMEOUT_EXPIRED = 0x911b,
	GL_CONDITION_SATISFIED = 0x911c
};

// Version 1 of Mesa's summit_haiku_present, also used by
// tools/rpi4/v3d_present_check.cpp. Rectangles have inclusive edges.
struct PresentRequest {
	uint32 version;
	int32 originX, originY;
	uint32 count;
	const int32* rects;
	uint32 frontPitch;
	void* backBits;
	uint32 backPitch, backWidth, backHeight;
	uint32 framesInFlight;
	void (*completed)(void*);
	void* cookie;
};

const char* kVertex = R"(#version 300 es
void main()
{
	gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0,
		gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
)";

// On V3D even a two-pixel scissored clear can trigger a load and
// store of the whole framebuffer. Draw partial fills in the same
// render pass as the window covering the rest of the damaged tiles.
const char* kSolid = R"(#version 300 es
precision highp float;
precision highp int;
uniform ivec4 layer;
out vec4 color;
void main()
{
	color = vec4(layer) / 255.0;
}
)";

// Keep the same top-to-bottom row order as the imported framebuffer.
// Read the previous layer from the tile, with the integer rounding of
// Blend.comp. Window pixels are BGRA, the Mesa presentation image is RGBA.
// Keep the large interior draws free of coverage and shadow calculations.
// Opaque copies do not need to load the previous contents of the tile.
const char* kOpaque = R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D source;
uniform ivec4 layer;
out vec4 color;
void main()
{
	color = texelFetch(source, ivec2(gl_FragCoord.xy) - layer.xy, 0).bgra;
}
)";

const char* kBlend = R"(#version 300 es
#extension GL_EXT_shader_framebuffer_fetch : require
precision highp float;
precision highp int;
uniform highp sampler2D source;
uniform ivec4 layer;
layout(location = 0) inout highp vec4 color;
void main()
{
	vec4 pixel = floor(texelFetch(source, ivec2(gl_FragCoord.xy) - layer.xy, 0).bgra
		* 255.0 + 0.5);
	float a = float(layer.z);
	if (layer.w == 1)
		a = floor((a * pixel.a + 0.5) / 255.0);
	vec3 old = floor(color.rgb * 255.0 + 0.5);
	color.rgb = floor((pixel.rgb * a + old * (255.0 - a) + 127.0) / 255.0) / 255.0;
}
)";

// DesktopTransition samples pixel centers and uses 256 as the denominator
// for a partial fade. A normal window instead blends with rounding over 255.
const char* kScale = R"(#version 300 es
#extension GL_EXT_shader_framebuffer_fetch : require
precision highp float;
precision highp int;
uniform highp sampler2D source;
uniform ivec4 layer;  // texture origin, destination origin
uniform ivec4 sizes;  // source and destination dimensions
uniform int opacity;
uniform int filtered;
uniform ivec4 rows[3];
layout(location = 0) inout highp vec4 color;
void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy) - layer.zw;
	ivec2 uv = layer.xy + ((2 * p + 1) * sizes.xy) / (2 * sizes.zw);
	vec4 pixel = texelFetch(source, uv, 0).bgra;
	if (filtered != 0) {
		ivec3 rgb = ivec3(pixel.rgb * 255.0 + 0.5);
		ivec3 result;
		for (int i = 0; i < 3; i++) {
			ivec4 m = rows[i];
			ivec3 v = rgb * m.xyz;
			result[i] = (v.x + v.y + v.z + m.w + 2048) >> 12;
		}
		pixel.rgb = vec3(clamp(result, 0, 255)) / 255.0;
	}
	if (opacity == 255) {
		color = pixel;
		return;
	}
	ivec3 rgb = ivec3(pixel.rgb * 255.0 + 0.5);
	ivec3 old = ivec3(color.rgb * 255.0 + 0.5);
	color = vec4(vec3((rgb * opacity + old * (256 - opacity)) >> 8) / 255.0, 1.0);
}
)";

// Match BackdropBlur, including partial cells, edge extension and rounding
// after each pass. These textures contain framebuffer colors, already RGBA.
const char* kReduce = R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D source;
uniform ivec4 layer;
out vec4 color;
void main()
{
	ivec2 p = layer.xy + 8 * ivec2(gl_FragCoord.xy);
	ivec3 sum = ivec3(0);
	for (int j = 0; j < 8; j++) {
		for (int i = 0; i < 8; i++) {
			ivec2 uv = min(p + ivec2(i, j), layer.zw);
			sum += ivec3(texelFetch(source, uv, 0).rgb * 255.0 + 0.5);
		}
	}
	color = vec4(vec3((sum + 32) >> 6) / 255.0, 1.0);
}
)";

const char* kFilter = R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D source;
uniform ivec4 layer;
out vec4 color;
ivec3 tap(int distance)
{
	ivec2 p = ivec2(gl_FragCoord.xy) + distance * layer.zw;
	p = clamp(p, ivec2(0), layer.xy);
	return ivec3(texelFetch(source, p, 0).rgb * 255.0 + 0.5);
}
void main()
{
	ivec3 sum = tap(-2) + 4 * tap(-1) + 6 * tap(0) + 4 * tap(1) + tap(2);
	color = vec4(vec3((sum + 8) >> 4) / 255.0, 1.0);
}
)";

const char* kExpand = R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D source;
uniform ivec4 layer;
out vec4 color;
ivec3 sampleAt(int x, int y)
{
	return ivec3(texelFetch(source, ivec2(x, y), 0).rgb * 255.0 + 0.5);
}
void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy) - layer.xy + 4;
	ivec2 f = 2 * (p % 8) + 1;
	ivec2 a = max(p / 8 - 1, ivec2(0));
	ivec2 b = min(p / 8, layer.zw);
	ivec3 top = (16 - f.x) * sampleAt(a.x, a.y) + f.x * sampleAt(b.x, a.y);
	ivec3 bottom = (16 - f.x) * sampleAt(a.x, b.y) + f.x * sampleAt(b.x, b.y);
	color = vec4(vec3(((16 - f.y) * top + f.y * bottom + 128) >> 8) / 255.0, 1.0);
}
)";

const char* kFragment = R"(#version 300 es
#extension GL_EXT_shader_framebuffer_fetch : require
precision highp float;
precision highp int;
uniform highp sampler2D source;
uniform highp sampler2D mask;
uniform ivec4 layer;   // source origin, opacity, operation
uniform ivec4 corner;  // mask origin, size, reflection
uniform ivec4 tint;
uniform ivec4 boxes[8];
uniform ivec4 rows[3];
layout(location = 0) inout highp vec4 color;

int coverage(ivec2 p)
{
	return int(texelFetch(mask, p, 0).r * 255.0 + 0.5);
}

int edge(int d)
{
	return d < -15 ? 0 : d > 15 ? 255 : coverage(ivec2(d + 15, 0));
}

void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	int op = layer.w;
	int a = layer.z;
	ivec3 rgb;
	if (op == 3 || op == 4) {
		int amount = 0;
		for (int i = 0; i < tint.w; i++) {
			ivec4 b = boxes[i];
			int x = edge(p.x - b.x) * edge(b.z - p.x) / 255;
			int y = edge(p.y - b.y) * edge(b.w - p.y) / 255;
			amount = max(amount, x * y);
		}
		a = (amount / 255) * a / 255;
		rgb = tint.rgb;
	} else {
		vec4 texel = texelFetch(source, p - layer.xy, 0).bgra;
		rgb = ivec3(texel.rgb * 255.0 + 0.5);
		// 5, 6, 7 are filtered window, per-pixel alpha and corner.
		if (op >= 5) {
			ivec3 result;
			for (int i = 0; i < 3; i++) {
				ivec4 m = rows[i];
				ivec3 v = rgb * m.xyz;
				result[i] = (v.x + v.y + v.z + m.w + 2048) >> 12;
			}
			rgb = clamp(result, 0, 255);
			if (op == 5 && a == 255) {
				color = vec4(vec3(rgb) / 255.0, texel.a);
				return;
			}
			if (op == 6)
				a = a * int(texel.a * 255.0 + 0.5) / 255;
		}
		if (op == 2 || op == 7) {
			ivec2 uv = p - corner.xy;
			if ((corner.w & 1) != 0) uv.x = corner.z - 1 - uv.x;
			if ((corner.w & 2) != 0) uv.y = corner.z - 1 - uv.y;
			a = a * coverage(uv) / 255;
		}
	}
	ivec3 old = ivec3(color.rgb * 255.0 + 0.5);
	ivec3 result = (rgb * a + old * (255 - a) + (op == 3 ? 0 : 127)) / 255;
	color = vec4(vec3(result) / 255.0, color.a);
}
)";

struct Texture {
	Name name = 0;
	int64 key = -1;
	int32 width = 0, height = 0;
	uint64 revision = 0, used = 0;
	BRect crop;
	uint64 solidBands = 0;
	uint32 colors[64] = {};

	uint64 Pixels() const { return uint64(width) * height; }
	void SkipSolidBands(const uint8* bits, uint32 stride, int32 w, int32 h, bool same,
		BRegion& updates);
};

struct SolidTile {
	int64 key = -1;
	uint64 revision = 0;
	BRect crop;
};

const uint64 kMaxCachedPixels = 32 * 1024 * 1024;
const uint64 kMaxFramePixels = 10 * 1024 * 1024;
const bigtime_t kTimeout = 100000;


bool
has_extension(const char* extensions, const char* name)
{
	size_t length = strlen(name);
	for (const char* p = extensions; p && (p = strstr(p, name)); p += length) {
		if ((p == extensions || p[-1] == ' ') && (!p[length] || p[length] == ' '))
			return true;
	}
	return false;
}
} // namespace


struct GLESCompositor::Context {
#define EGL(result, name, ...) result (*name)(__VA_ARGS__) = NULL
	EGL(Handle, GetDisplay, Handle);
	EGL(Boolean, Initialize, Handle, int*, int*);
	EGL(const char*, QueryString, Handle, int);
	EGL(Proc, GetProcAddress, const char*);
	EGL(Boolean, BindAPI, Name);
	EGL(Boolean, ChooseConfig, Handle, const int*, Handle*, int, int*);
	EGL(Handle, CreateContext, Handle, Handle, Handle, const int*);
	EGL(Handle, CreatePbufferSurface, Handle, Handle, const int*);
	EGL(Boolean, MakeCurrent, Handle, Handle, Handle, Handle);
	EGL(Boolean, DestroySurface, Handle, Handle);
	EGL(Boolean, DestroyContext, Handle, Handle);
	EGL(Boolean, Terminate, Handle);
#undef EGL
#define GL(result, name, ...) result (*name)(__VA_ARGS__) = NULL
	GL(const unsigned char*, GetString, Name);
	GL(void, GetIntegerv, Name, int*);
	GL(Name, GetError);
	GL(Name, GetGraphicsResetStatus);
	GL(Name, CreateShader, Name);
	GL(void, ShaderSource, Name, int, const char* const*, const int*);
	GL(void, CompileShader, Name);
	GL(void, DeleteShader, Name);
	GL(Name, CreateProgram);
	GL(void, AttachShader, Name, Name);
	GL(void, LinkProgram, Name);
	GL(void, GetProgramiv, Name, Name, int*);
	GL(void, GetProgramInfoLog, Name, int, int*, char*);
	GL(void, UseProgram, Name);
	GL(int, GetUniformLocation, Name, const char*);
	GL(void, Uniform1i, int, int);
	GL(void, Uniform4i, int, int, int, int, int);
	GL(void, Uniform4iv, int, int, const int*);
	GL(void, GenTextures, int, Name*);
	GL(void, DeleteTextures, int, const Name*);
	GL(void, ActiveTexture, Name);
	GL(void, BindTexture, Name, Name);
	GL(void, TexParameteri, Name, Name, int);
	GL(void, PixelStorei, Name, int);
	GL(void, TexImage2D, Name, int, int, int, int, int, Name, Name, const void*);
	GL(void, CopyTexSubImage2D, Name, int, int, int, int, int, int, int);
	GL(void, TexSubImage2D, Name, int, int, int, int, int, Name, Name, const void*);
	GL(void, GenFramebuffers, int, Name*);
	GL(void, BindFramebuffer, Name, Name);
	GL(void, FramebufferTexture2D, Name, Name, Name, Name, int);
	GL(Name, CheckFramebufferStatus, Name);
	GL(void, Viewport, int, int, int, int);
	GL(void, ReadPixels, int, int, int, int, Name, Name, void*);
	GL(void, Scissor, int, int, int, int);
	GL(void, Enable, Name);
	GL(void, Disable, Name);
	GL(void, ClearColor, float, float, float, float);
	GL(void, Clear, Name);
	GL(void, InvalidateFramebuffer, Name, int, const Name*);
	GL(void, DrawArrays, Name, int, int);
	GL(Handle, FenceSync, Name, Name);
	GL(Name, ClientWaitSync, Handle, Name, uint64);
	GL(void, DeleteSync, Handle);
#undef GL
	int (*present)(Name, const PresentRequest*) = NULL;
	void (*release)() = NULL;

	Handle display = NULL, context = NULL, surface = NULL;
	Name solid = 0, copy = 0, blend = 0, edges = 0, frame = 0, output = 0;
	int solidLayer = -1, copyLayer = -1, blendLayer = -1, edgeLayer = -1;
	Name scale = 0;
	int scaleLayer = -1, sizes = -1, opacity = -1, filtered = -1, scaleRows = -1;
	Name reduce = 0, filter = 0, expand = 0, scratch[2] = {};
	int reduceLayer = -1, filterLayer = -1, expandLayer = -1;
	int cols = 0, rows = 0;
	int corner = -1, tint = -1, boxes = -1, rowsLocation = -1;
	Name masks[65] = {};
	Texture cache[128];
	SolidTile solids[128];
	size_t nextSolid = 0;
	uint64 pixels = 0, serial = 0, uploaded = 0;
	int32 width = 0, height = 0, limit = 0, draws = 0;
	BRect source;
	BPoint offset;
	uint32 generation = 0;
	bigtime_t retryAt = 0;
	Handle fence = NULL;
	BRegion lateDamage;
	bool buffered = false;
	bool cleared = false;
	bool supportsReadback = false;
	bool retryable = false;
	bool failed = false, ready = false, imported = false;
	sem_id done = -1;

	bool Load();
	bool Setup();
	bool Program(Name& program, int& layer, const char* fragment);
	void Bind(Name& texture);
	bool Mask(int32 size, const uint8* values);
	bool Solid(const BRegion& region, uint8 red, uint8 green, uint8 blue, uint8 alpha);
	bool Draw(const BRegion& region, int op, uint8 alpha);
	bool CheckForReset()
	{
		Name status = GetGraphicsResetStatus ? GetGraphicsResetStatus() : 0;
		if (status) {
			debug_printf("app_server: GLES context reset (0x%x)\n", status);
			failed = true;
		}
		return failed;
	}
	bool Check()
	{
		if (GetError() != 0)
			failed = true;
		return !failed;
	}
	void Drop(Texture& texture)
	{
		DeleteTextures(1, &texture.name);
		pixels -= texture.Pixels();
		texture = {};
	}
};


// GLVND and Mesa own process-wide dispatch and a completion thread.
// Keep the libraries loaded for the lifetime of app_server.
bool
GLESCompositor::Context::Load()
{
	static Handle egl = dlopen("libEGL.so.1", RTLD_NOW);
	static Handle gl = dlopen("libGLESv2.so.2", RTLD_NOW);
	if (!egl || !gl)
		return false;
#define LOAD(lib, prefix, name) \
	name = (decltype(name))dlsym(lib, prefix #name); \
	if (!name) return false
	LOAD(egl, "egl", GetDisplay);
	LOAD(egl, "egl", Initialize);
	LOAD(egl, "egl", QueryString);
	LOAD(egl, "egl", GetProcAddress);
	LOAD(egl, "egl", BindAPI);
	LOAD(egl, "egl", ChooseConfig);
	LOAD(egl, "egl", CreateContext);
	LOAD(egl, "egl", CreatePbufferSurface);
	LOAD(egl, "egl", MakeCurrent);
	LOAD(egl, "egl", DestroySurface);
	LOAD(egl, "egl", DestroyContext);
	LOAD(egl, "egl", Terminate);
	LOAD(gl, "gl", GetString);
	LOAD(gl, "gl", GetIntegerv);
	LOAD(gl, "gl", GetError);
	LOAD(gl, "gl", CreateShader);
	LOAD(gl, "gl", ShaderSource);
	LOAD(gl, "gl", CompileShader);
	LOAD(gl, "gl", DeleteShader);
	LOAD(gl, "gl", CreateProgram);
	LOAD(gl, "gl", AttachShader);
	LOAD(gl, "gl", LinkProgram);
	LOAD(gl, "gl", GetProgramiv);
	LOAD(gl, "gl", GetProgramInfoLog);
	LOAD(gl, "gl", UseProgram);
	LOAD(gl, "gl", GetUniformLocation);
	LOAD(gl, "gl", Uniform1i);
	LOAD(gl, "gl", Uniform4i);
	LOAD(gl, "gl", Uniform4iv);
	LOAD(gl, "gl", GenTextures);
	LOAD(gl, "gl", DeleteTextures);
	LOAD(gl, "gl", ActiveTexture);
	LOAD(gl, "gl", BindTexture);
	LOAD(gl, "gl", TexParameteri);
	LOAD(gl, "gl", PixelStorei);
	LOAD(gl, "gl", TexImage2D);
	LOAD(gl, "gl", TexSubImage2D);
	LOAD(gl, "gl", CopyTexSubImage2D);
	LOAD(gl, "gl", GenFramebuffers);
	LOAD(gl, "gl", BindFramebuffer);
	LOAD(gl, "gl", FramebufferTexture2D);
	LOAD(gl, "gl", CheckFramebufferStatus);
	LOAD(gl, "gl", Viewport);
	LOAD(gl, "gl", ReadPixels);
	LOAD(gl, "gl", Scissor);
	LOAD(gl, "gl", Enable);
	LOAD(gl, "gl", Disable);
	LOAD(gl, "gl", ClearColor);
	LOAD(gl, "gl", Clear);
	InvalidateFramebuffer = (decltype(InvalidateFramebuffer))dlsym(gl, "glInvalidateFramebuffer");
	LOAD(gl, "gl", DrawArrays);
	LOAD(gl, "gl", FenceSync);
	LOAD(gl, "gl", ClientWaitSync);
	LOAD(gl, "gl", DeleteSync);
#undef LOAD
	return true;
}


bool
GLESCompositor::Context::Setup()
{
	const int end = 0x3038; // EGL_NONE
	// Pbuffer, ES 2 or later, eight red bits.
	const int configAttrs[] = {0x3033, 1, 0x3040, 4, 0x3024, 8, end};
	const int contextAttrs[] = {0x3098, 3, end};
	const int surfaceAttrs[] = {0x3057, 16, 0x3056, 16, end};
	// Loading the firmware and opening the first hardware context can
	// race at boot. A software context would double the CPU compositing
	// cost. Retry with a new EGL display after the device has settled.
	retryable = true;
	display = GetDisplay(NULL);
	int count = 0;
	Handle config;
	if (!display || !Initialize(display, NULL, NULL) || !BindAPI(0x30a0)
		|| !ChooseConfig(display, configAttrs, &config, 1, &count) || count != 1)
		return false;
	// A recovered CSF queue can leave a fence on the old queue that
	// never signals. Ask for loss notification on drivers that support it.
	if (has_extension(QueryString(display, 0x3055), "EGL_EXT_create_context_robustness")) {
		const int resetAttrs[] = {0x3098, 3, 0x3138, 0x31bf, end};
			// EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT, EGL_LOSE_CONTEXT_ON_RESET_EXT
		context = CreateContext(display, config, NULL, resetAttrs);
	}
	bool notify = context != NULL;
	if (!context)
		context = CreateContext(display, config, NULL, contextAttrs);
	surface = CreatePbufferSurface(display, config, surfaceAttrs);
	if (!context || !surface || !MakeCurrent(display, surface, surface, context))
		return false;
	const char* renderer = (const char*)GetString(GL_RENDERER);
	const char* extensions = (const char*)GetString(GL_EXTENSIONS);
	if (!renderer)
		return false;
	if (strstr(renderer, "llvmpipe") || strstr(renderer, "softpipe")) {
		debug_printf("app_server: ignoring software GLES renderer %s\n", renderer);
		return false;
	}
	retryable = false;
	if (notify) {
		if (has_extension(extensions, "GL_KHR_robustness"))
			GetGraphicsResetStatus = (decltype(GetGraphicsResetStatus))
				GetProcAddress("glGetGraphicsResetStatusKHR");
		else if (has_extension(extensions, "GL_EXT_robustness"))
			GetGraphicsResetStatus = (decltype(GetGraphicsResetStatus))
				GetProcAddress("glGetGraphicsResetStatusEXT");
	}
	if (!has_extension(extensions, "GL_EXT_shader_framebuffer_fetch"))
		return false;
	supportsReadback = has_extension(extensions, "GL_EXT_read_format_bgra");
	if (buffered) {
		// Read back only damaged pixels into the normal CPU drawing
		// buffer. No V3D-specific import or framebuffer ownership here.
		if (!supportsReadback)
			return false;
	} else {
		if (strncmp(renderer, "V3D 4.2", 7) != 0)
			return false;
		static Handle mesa = dlopen("libEGL_mesa.so.0", RTLD_NOLOAD | RTLD_NOW);
		if (!mesa)
			return false;
		present = (decltype(present))dlsym(mesa, "summit_haiku_present_framebuffer");
		release = (decltype(release))dlsym(mesa, "summit_haiku_present_release");
		if (!present || !release)
			return false;
		done = create_sem(0, "V3D compositor completion");
		if (done < 0)
			return false;
	}

	GetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);
	if (!Program(solid, solidLayer, kSolid) || !Program(copy, copyLayer, kOpaque)
		|| !Program(blend, blendLayer, kBlend) || !Program(edges, edgeLayer, kFragment))
		return false;
	Uniform1i(GetUniformLocation(edges, "mask"), 1);
	corner = GetUniformLocation(edges, "corner");
	tint = GetUniformLocation(edges, "tint");
	boxes = GetUniformLocation(edges, "boxes[0]");
	rowsLocation = GetUniformLocation(edges, "rows[0]");
	GenFramebuffers(1, &frame);
	BindFramebuffer(GL_FRAMEBUFFER, frame);
	Enable(GL_SCISSOR_TEST);
	Disable(GL_DITHER);
	PixelStorei(GL_UNPACK_ALIGNMENT, 1);
	return limit > 0 && corner >= 0 && tint >= 0 && boxes >= 0
		&& rowsLocation >= 0 && Check();
}


bool
GLESCompositor::Context::Program(Name& program, int& layer, const char* fragment)
{
	program = CreateProgram();
	for (int i = 0; i < 2; i++) {
		Name shader = CreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
		ShaderSource(shader, 1, i ? &fragment : &kVertex, NULL);
		CompileShader(shader);
		AttachShader(program, shader);
		DeleteShader(shader);
	}
	LinkProgram(program);
	int linked = 0;
	GetProgramiv(program, GL_LINK_STATUS, &linked);
	if (!linked) {
		char log[512] = {};
		GetProgramInfoLog(program, sizeof(log), NULL, log);
		fprintf(stderr, "GLES compositor program: %s\n", log);
		return false;
	}
	UseProgram(program);
	Uniform1i(GetUniformLocation(program, "source"), 0);
	layer = GetUniformLocation(program, "layer");
	return layer >= 0 && Check();
}


void
GLESCompositor::Context::Bind(Name& texture)
{
	if (!texture) {
		GenTextures(1, &texture);
		BindTexture(GL_TEXTURE_2D, texture);
		TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	} else
		BindTexture(GL_TEXTURE_2D, texture);
}


GLESCompositor::GLESCompositor()
	:
	fContext(new(std::nothrow) Context)
{
}


GLESCompositor::~GLESCompositor()
{
	if (!fContext)
		return;
	Context& c = *fContext;
	if (c.imported && !c.lateDamage.CountRects())
		c.release();
	if (c.done >= 0)
		delete_sem(c.done);
	if (c.display) {
		c.MakeCurrent(c.display, NULL, NULL, NULL);
		if (c.surface)
			c.DestroySurface(c.display, c.surface);
		if (c.context)
			c.DestroyContext(c.display, c.context);
		c.Terminate(c.display);
	}
	delete fContext;
}


bool
GLESCompositor::Init(bool buffered)
{
	if (!fContext || (!buffered && access("/dev/graphics/v3d/0", F_OK) != 0))
		return false;
	fContext->buffered = buffered;
	return fContext->Load() && fContext->Setup();
}


bool
GLESCompositor::Buffered() const
{
	return fContext->buffered;
}


bool
GLESCompositor::SupportsReadback() const
{
	return fContext->supportsReadback;
}


uint64
GLESCompositor::ResidentBytes() const
{
	const Context& c = *fContext;
	return (c.pixels + uint64(c.width) * c.height + 2 * uint64(c.cols) * c.rows) * 4;
}


bool
GLESCompositor::Failed() const
{
	return !fContext || fContext->failed;
}


bool
GLESCompositor::CanRecover() const
{
	return fContext && (fContext->retryable || fContext->failed);
}


bool
GLESCompositor::Pending() const
{
	return fContext->fence || fContext->lateDamage.CountRects() != 0;
}


bool
GLESCompositor::CompletedLate(BRegion& damage)
{
	Context& c = *fContext;
	if (c.fence) {
		// Rendering touches only the private texture. The replacement
		// CPU frame is already correct. Never present this old image.
		damage.MakeEmpty();
		return _Retire(0) && !c.failed;
	}
	if (!c.lateDamage.CountRects()
		|| acquire_sem_etc(c.done, 1, B_RELATIVE_TIMEOUT, 0) != B_OK)
		return false;
	damage = c.lateDamage;
	c.lateDamage.MakeEmpty();
	Trim();
	return true;
}


void
GLESCompositor::Trim()
{
	Context& c = *fContext;
	if (Pending())
		return;
	c.ready = false;
	if (c.scratch[0]) {
		c.DeleteTextures(2, c.scratch);
		c.scratch[0] = c.scratch[1] = 0;
		c.cols = c.rows = 0;
	}
	if (c.output) {
		c.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
		c.DeleteTextures(1, &c.output);
		c.output = 0;
		c.width = c.height = 0;
	}
	for (Texture& entry : c.cache) {
		if (entry.name)
			c.Drop(entry);
	}
	for (SolidTile& tile : c.solids)
		tile.revision = 0;
	if (c.imported) {
		c.release();
		c.imported = false;
	}
}


bool
GLESCompositor::Begin(int32 width, int32 height, uint32 generation, LoadAction load)
{
	Context& c = *fContext;
	c.ready = false;
	if (c.failed || Pending() || width <= 0 || height <= 0 || width > c.limit || height > c.limit
		|| uint64(width) * height > kMaxFramePixels)
		return false;
	if (generation != c.generation) {
		Trim();
		c.generation = generation;
		c.retryAt = 0;
	}
	if (c.retryAt > system_time() || c.CheckForReset())
		return false;
	c.serial++;
	c.uploaded = 0;
	c.draws = 0;
	c.source = BRect();
	c.offset = BPoint();
	if (width != c.width || height != c.height) {
		c.Bind(c.output);
		c.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA,
			GL_UNSIGNED_BYTE, NULL);
		c.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
			c.output, 0);
		c.BindTexture(GL_TEXTURE_2D, 0);
		if (!c.Check() || c.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
			return false;
		c.Viewport(0, 0, width, height);
		c.width = width;
		c.height = height;
	}
	// A full clear lets tile renderers start without loading the previous
	// frame. Reset the scissor left by the last partial draw. A caller
	// requesting a clear must repaint the whole desktop.
	c.cleared = load == kClear;
	if (c.cleared) {
		c.Scissor(0, 0, width, height);
		c.ClearColor(0, 0, 0, 1);
		c.Clear(GL_COLOR_BUFFER_BIT);
	} else if (load == kDiscard && c.InvalidateFramebuffer) {
		// Only the repainted rectangles of this private target may be
		// presented. Pixels on the display outside them stay untouched.
		const Name attachment = GL_COLOR_ATTACHMENT0;
		c.InvalidateFramebuffer(GL_FRAMEBUFFER, 1, &attachment);
	}
	return true;
}


uint64
GLESCompositor::Uploaded() const
{
	return fContext->uploaded;
}


// The pointer addresses the full backing store. Track crops in buffer
// coordinates so translating the window does not invalidate its texture.
bool
GLESCompositor::Surface(int64 key, BRect frame, const void* bits, uint32 stride,
	uint64 revision, uint64 base, BRect changes, BRect crop, const BRect* retained,
	BRegion* repaint)
{
	Context& c = *fContext;
	BRect bounds = frame.OffsetToCopy(0, 0);
	if (!crop.IsValid())
		crop = bounds;
	if (key < 0 || !bits || !frame.IsValid() || !bounds.Contains(crop)
		|| stride % 4 || uint32(bounds.IntegerWidth() + 1) > stride / 4)
		return false;

	Texture* slot = NULL;
	for (Texture& entry : c.cache) {
		if (entry.key == key) {
			// A smaller exposed strip may already be in the old texture.
			// A resize can leave the same area ID with smaller bounds.
			if (revision && entry.crop.Contains(crop) && bounds.Contains(entry.crop)
				&& (revision == entry.revision || (base && base == entry.revision)))
				crop = entry.crop;
			slot = &entry;
			break;
		}
		if (!slot || entry.used < slot->used)
			slot = &entry;
	}
	int32 w = crop.IntegerWidth() + 1, h = crop.IntegerHeight() + 1;
	uint64 size = uint64(w) * h;
	if (w <= 0 || h <= 0 || w > c.limit || h > c.limit || size > kMaxFramePixels)
		return false;
	// The cache tracks the valid rectangle separately from texture
	// capacity. Reuse it across resizes only with continuous history.
	bool tracked = slot->key == key && slot->name && revision && base
		&& slot->revision == base && retained && retained->IsValid()
		&& slot->crop.LeftTop() == crop.LeftTop();
	BRect keep = tracked ? slot->crop & crop & *retained : BRect();
	c.source = crop.OffsetByCopy(frame.LeftTop());
	slot->used = c.serial;
	if (slot->name && slot->key == key && slot->crop == crop
		&& revision && revision == slot->revision) {
		c.Bind(slot->name);
		return true;
	}

	bool same = slot->key == key && slot->name && slot->crop == crop;
	if (slot->key != key || w > slot->width || h > slot->height
		|| size * 2 <= slot->Pixels()) {
		// Leave room for interactive growth without reallocation on
		// every pixel. Copy preserved texels on the GPU when growing.
		int32 capacityW = w, capacityH = h;
		if (retained && crop == bounds) {
			capacityW = min_c(c.limit, (w + 63) & ~63);
			capacityH = min_c(c.limit, (h + 63) & ~63);
		}
		uint64 capacity = uint64(capacityW) * capacityH;
		while (c.pixels - slot->Pixels() + capacity > kMaxCachedPixels) {
			Texture* oldest = NULL;
			for (Texture& entry : c.cache) {
				if (&entry != slot && entry.name && (!oldest || entry.used < oldest->used))
					oldest = &entry;
			}
			if (!oldest)
				return false;
			c.Drop(*oldest);
		}
		Name next = 0;
		c.Bind(next);
		c.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, capacityW, capacityH, 0,
			GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		if (keep.IsValid()) {
			c.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
				slot->name, 0);
			c.CopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0,
				keep.IntegerWidth() + 1, keep.IntegerHeight() + 1);
			c.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
				c.output, 0);
		}
		if (slot->name)
			c.Drop(*slot);
		slot->name = next;
		slot->key = key;
		slot->used = c.serial;
		slot->width = capacityW;
		slot->height = capacityH;
		c.pixels += capacity;
	} else
		c.Bind(slot->name);

	BRegion updates(crop);
	if (keep.IsValid()) {
		updates.Exclude(keep);
		BRect dirty = crop & changes;
		if (dirty.IsValid())
			updates.Include(dirty);
	} else if (!retained && same && revision && base && slot->revision == base
		&& changes.IsValid() && bounds.Contains(changes)) {
		BRegion dirty(changes);
		updates.IntersectWith(&dirty);
	}
	// A view may repaint its whole background while scrolling a small
	// amount of text. Only compare complete, tracked V3D uploads. An
	// intervening crop, partial update or direct writer breaks the proof.
	if (!same)
		slot->solidBands = 0;
	if (!c.buffered && retained && revision && size >= 512 * 512 && crop == bounds
		&& updates.CountRects() == 1 && updates.Frame() == bounds) {
		slot->SkipSolidBands((const uint8*)bits, stride, w, h, same, updates);
		// The caller can opt in only when the display still shows
		// this texture's previous revision at the same location.
		if (repaint && tracked && same && *retained == bounds) {
			BRegion changed(updates);
			changed.OffsetBy(frame.LeftTop());
			changed.IntersectWith(repaint);
			if (changed.CountRects() > 0 && changed.CountRects() <= 256)
				*repaint = changed;
		}
	} else
		slot->solidBands = 0;
	c.PixelStorei(GL_UNPACK_ROW_LENGTH, stride / 4);
	for (int32 i = 0; i < updates.CountRects(); i++) {
		BRect r = updates.RectAt(i);
		const uint8* pixels = (const uint8*)bits + size_t(r.top) * stride + size_t(r.left) * 4;
		c.TexSubImage2D(GL_TEXTURE_2D, 0, int32(r.left - crop.left),
			int32(r.top - crop.top), r.IntegerWidth() + 1, r.IntegerHeight() + 1,
			GL_RGBA, GL_UNSIGNED_BYTE, pixels);
		c.uploaded += uint64(r.IntegerWidth() + 1) * (r.IntegerHeight() + 1) * 4;
	}
	c.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	slot->crop = crop;
	slot->revision = revision;
	return c.Check();
}


bool
GLESCompositor::Scale(BRect source, BRect destination, uint8 alpha, const ColorTransform* color)
{
	Context& c = *fContext;
	destination.OffsetBy(c.offset);
	if (!source.IsValid() || !c.source.Contains(source) || !destination.IsValid()
		|| destination.left < 0 || destination.top < 0 || destination.right >= c.width
		|| destination.bottom >= c.height || ++c.draws > 2048)
		return false;
	int32 sw = source.IntegerWidth() + 1;
	int32 sh = source.IntegerHeight() + 1;
	int32 w = destination.IntegerWidth() + 1;
	int32 h = destination.IntegerHeight() + 1;
	if ((2 * int64(w) - 1) * sw > INT32_MAX || (2 * int64(h) - 1) * sh > INT32_MAX)
		return false;

	// Keep the ordinary desktop usable on a driver that cannot compile
	// this optional program. Don't compile it again on every animation.
	if (!c.scale) {
		if (!c.Program(c.scale, c.scaleLayer, kScale))
			return false;
		c.sizes = c.GetUniformLocation(c.scale, "sizes");
		c.opacity = c.GetUniformLocation(c.scale, "opacity");
		c.filtered = c.GetUniformLocation(c.scale, "filtered");
		c.scaleRows = c.GetUniformLocation(c.scale, "rows[0]");
	}
	if (c.sizes < 0 || c.opacity < 0 || c.filtered < 0 || c.scaleRows < 0)
		return false;
	c.UseProgram(c.scale);
	c.Uniform4i(c.scaleLayer, source.left - c.source.left, source.top - c.source.top,
		destination.left, destination.top);
	c.Uniform4i(c.sizes, sw, sh, w, h);
	c.Uniform1i(c.opacity, alpha);
	c.Uniform1i(c.filtered, color && color->enabled);
	if (color && color->enabled)
		c.Uniform4iv(c.scaleRows, 3, color->rows[0]);
	c.Scissor(destination.left, destination.top, w, h);
	c.DrawArrays(GL_TRIANGLES, 0, 3);
	return true;
}


bool
GLESCompositor::Blur(BRect area)
{
	Context& c = *fContext;
	if (!area.IsValid() || c.offset != BPoint() || area.left < 0 || area.top < 0
		|| area.right >= c.width || area.bottom >= c.height || c.draws > 2048 - 4)
		return false;
	if (!c.reduce) {
		if (!c.Program(c.reduce, c.reduceLayer, kReduce)
			|| !c.Program(c.filter, c.filterLayer, kFilter)
			|| !c.Program(c.expand, c.expandLayer, kExpand))
			return false;
	}
	if (c.expandLayer < 0)
		return false;

	// Reserve two 1/8-resolution images for all glass in this output.
	// Clamp to the live rectangle on every pass, even if the previous
	// filter covered a much larger area.
	int cols = (area.IntegerWidth() + 8) / 8;
	int rows = (area.IntegerHeight() + 8) / 8;
	if (c.cols != (c.width + 7) / 8 || c.rows != (c.height + 7) / 8) {
		c.cols = (c.width + 7) / 8;
		c.rows = (c.height + 7) / 8;
		for (Name& texture : c.scratch) {
			c.Bind(texture);
			c.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, c.cols, c.rows, 0, GL_RGBA,
				GL_UNSIGNED_BYTE, NULL);
		}
		if (!c.Check())
			return false;
	}
	auto pass = [&](Name input, Name output, Name program, int location,
		int x, int y, int z, int w) {
		c.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output, 0);
		c.BindTexture(GL_TEXTURE_2D, input);
		c.UseProgram(program);
		c.Uniform4i(location, x, y, z, w);
		c.DrawArrays(GL_TRIANGLES, 0, 3);
	};
	c.source = BRect();
	c.draws += 4;
	c.Viewport(0, 0, cols, rows);
	c.Scissor(0, 0, cols, rows);
	pass(c.output, c.scratch[0], c.reduce, c.reduceLayer, area.left, area.top,
		area.right, area.bottom);
	pass(c.scratch[0], c.scratch[1], c.filter, c.filterLayer, cols - 1, rows - 1, 1, 0);
	pass(c.scratch[1], c.scratch[0], c.filter, c.filterLayer, cols - 1, rows - 1, 0, 1);
	c.Viewport(0, 0, c.width, c.height);
	c.Scissor(area.left, area.top, area.IntegerWidth() + 1, area.IntegerHeight() + 1);
	pass(c.scratch[0], c.output, c.expand, c.expandLayer, area.left, area.top, cols - 1, rows - 1);
	return c.Check();
}


bool
GLESCompositor::Context::Solid(const BRegion& region, uint8 red, uint8 green, uint8 blue,
	uint8 alpha)
{
	if (region.CountRects() == 0)
		return true;
	// A slide started with a full clear. V3D already has all its
	// tiles and can clear the solid parts of the snapshot cheaply.
	if (cleared)
		ClearColor(red / 255.f, green / 255.f, blue / 255.f, alpha / 255.f);
	else {
		UseProgram(solid);
		Uniform4i(solidLayer, red, green, blue, alpha);
	}
	return Draw(region, -1, 255);
}


bool
GLESCompositor::Context::Draw(const BRegion& region, int op, uint8 alpha)
{
	if (region.CountRects() == 0)
		return true;
	if (op >= 0) {
		bool opaque = op == 0 && alpha == 255;
		if (op < 2)
			UseProgram(opaque ? copy : blend);
		Uniform4i(opaque ? copyLayer : op < 2 ? blendLayer : edgeLayer,
			source.left + offset.x, source.top + offset.y, alpha, op);
	}
	for (int32 i = 0; i < region.CountRects(); i++) {
		BRect r = region.RectAt(i);
		if (op >= 0 && (op < 3 || op >= 5) && !source.Contains(r))
			return false;
		r.OffsetBy(offset);
		if (++draws > 2048 || r.left < 0 || r.top < 0 || r.right >= width || r.bottom >= height)
			return false;
		Scissor(r.left, r.top, r.IntegerWidth() + 1, r.IntegerHeight() + 1);
		if (op < 0 && cleared)
			Clear(GL_COLOR_BUFFER_BIT);
		else
			DrawArrays(GL_TRIANGLES, 0, 3);
	}
	return true;
}


void
GLESCompositor::SetOffset(BPoint offset)
{
	fContext->offset = offset;
}


// For an opaque, unscaled rectangle, a fill is identical to a texture
// copy if every BGRA pixel matches. Reject photos and gradients before
// walking the rows. Never read row padding or a direct client's live bits.
static bool
uniform_tile(const uint8* row, uint32 stride, int32 width, int32 height)
{
	const uint8* pixel = row;
	if (memcmp(pixel, row + (width - 1) * 4, 4)
		|| memcmp(pixel, row + (height - 1) * size_t(stride), 4))
		return false;
	for (int32 y = 0; y < height; y++) {
		const uint8* line = row + y * size_t(stride);
		if (memcmp(pixel, line, 4) || memcmp(line, line + 4, (width - 1) * 4))
			return false;
	}
	return true;
}


// Keep at most 64 full-width bands per texture. The first pixel
// cheaply rejects a changing color. Only skip the upload when both
// the old and new bands are known to have that exact color, including
// alpha. Merge adjacent runs to keep the number of uploads small.
void
Texture::SkipSolidBands(const uint8* bits, uint32 stride, int32 w, int32 h, bool same,
	BRegion& updates)
{
	int32 rows = max_c(32, (h + 63) / 64);
	uint64 next = 0;
	int32 start = -1;
	for (int32 y = 0, i = 0; y < h; y += rows, i++) {
		int32 count = min_c(rows, h - y);
		const uint8* line = bits + size_t(y) * stride;
		uint32 pixel;
		memcpy(&pixel, line, 4);
		bool unchanged = false;
		// Record the initial upload so even the first scroll can reuse
		// the background. A fresh texture has no valid old bands.
		if ((!same || pixel == colors[i]) && uniform_tile(line, stride, w, count)) {
			uint64 bit = uint64(1) << i;
			next |= bit;
			unchanged = (solidBands & bit) != 0;
		}
		colors[i] = pixel;
		if (unchanged && start < 0)
			start = y;
		if (!unchanged && start >= 0) {
			updates.Exclude(BRect(0, start, w - 1, y - 1));
			start = -1;
		}
	}
	if (start >= 0)
		updates.Exclude(BRect(0, start, w - 1, h - 1));
	solidBands = next;
}


bool
GLESCompositor::OpaqueTile(int64 key, BRect frame, const void* pixels, uint32 stride,
	uint64 revision, BRect crop, bool preload)
{
	if (key < 0 || !pixels || !crop.IsValid() || !frame.OffsetToCopy(0, 0).Contains(crop)
		|| stride % 4 || uint32(frame.IntegerWidth() + 1) > stride / 4)
		return false;

	// The outgoing strip shrinks every frame. A subset of a verified
	// solid tile is still solid at the same revision. Keep just the
	// bounds, never the buffer or its address. Revision zero is untracked.
	Context& c = *fContext;
	bool known = false;
	if (revision) {
		for (const SolidTile& tile : c.solids) {
			if (tile.key == key && tile.revision == revision && tile.crop.Contains(crop)) {
				known = true;
				break;
			}
		}
	}
	const uint8* first = (const uint8*)pixels + size_t(crop.top) * stride + int32(crop.left) * 4;
	if (known || uniform_tile(first, stride, crop.IntegerWidth() + 1, crop.IntegerHeight() + 1)) {
		if (!known && revision) {
			c.solids[c.nextSolid] = {key, revision, crop};
			c.nextSolid = (c.nextSolid + 1) % B_COUNT_OF(c.solids);
		}
		return preload || c.Solid(BRegion(crop.OffsetByCopy(frame.LeftTop())),
			first[2], first[1], first[0], first[3]);
	}
	return Surface(key, frame, pixels, stride, revision, 0, BRect(), crop)
		&& (preload || Window(BRegion(crop.OffsetByCopy(frame.LeftTop())), 255));
}


// The outgoing image is immutable for the duration of the switch.
// Only upload tiles intersecting the visible strip, once per snapshot.
// Do not round the translated edges independently at tile boundaries.
bool
GLESCompositor::Slide(const void* pixels, uint32 stride, uint64 revision, BPoint origin,
	bigtime_t preloadUntil)
{
	Context& c = *fContext;
	const int32 tile = kSlideTile;
	BRect frame(0, 0, c.width - 1, c.height - 1);
	BRect visible = frame & frame.OffsetByCopy(-origin.x, -origin.y);
	if (!preloadUntil)
		c.offset = origin;
	int64 key = int64(1) << 62;
	for (int32 y = 0; y < c.height; y += tile) {
		for (int32 x = 0; x < c.width; x += tile) {
			if (preloadUntil && system_time() >= preloadUntil)
				return true;
			key++;
			BRect crop = BRect(x, y, x + tile - 1, y + tile - 1) & frame;
			BRect part = crop & visible;
			if (part.IsValid()
				&& !OpaqueTile(key, frame, pixels, stride, revision, part, preloadUntil != 0))
				return false;
		}
	}
	c.offset = BPoint();
	return true;
}


bool
GLESCompositor::Fill(const BRegion& region, rgb_color color)
{
	return fContext->Solid(region, color.red, color.green, color.blue, 255);
}


bool
GLESCompositor::Window(const BRegion& region, uint8 alpha, bool perPixel,
	const ColorTransform* color)
{
	if (color && color->enabled && region.CountRects()) {
		fContext->UseProgram(fContext->edges);
		fContext->Uniform4iv(fContext->rowsLocation, 3, color->rows[0]);
		return fContext->Draw(region, perPixel ? 6 : 5, alpha);
	}
	return fContext->Draw(region, perPixel ? 1 : 0, alpha);
}


bool
GLESCompositor::Context::Mask(int32 size, const uint8* values)
{
	if (!values || size < 0 || size > 64)
		return false;
	ActiveTexture(GL_TEXTURE1);
	bool fresh = !masks[size];
	Bind(masks[size]);
	if (fresh) {
		TexImage2D(GL_TEXTURE_2D, 0, GL_R8, size ? size : 31, size ? size : 1, 0,
			GL_RED, GL_UNSIGNED_BYTE, values);
	}
	ActiveTexture(GL_TEXTURE0);
	return true;
}


bool
GLESCompositor::Corner(const BRegion& region, uint8 alpha, BRect frame, int32 flip,
	const uint8* coverage, const ColorTransform* color)
{
	int32 size = frame.IntegerWidth() + 1;
	if (size <= 0 || size != frame.IntegerHeight() + 1 || !fContext->Mask(size, coverage))
		return false;
	fContext->UseProgram(fContext->edges);
	fContext->Uniform4i(fContext->corner, frame.left + fContext->offset.x,
		frame.top + fContext->offset.y, size, flip);
	if (color && color->enabled) {
		fContext->Uniform4iv(fContext->rowsLocation, 3, color->rows[0]);
		return fContext->Draw(region, 7, alpha);
	}
	return fContext->Draw(region, 2, alpha);
}


bool
GLESCompositor::Shadow(const BRegion& region, const uint8* profile, const BRect* boxes,
	size_t count, uint8 alpha, rgb_color color, bool glow)
{
	Context& c = *fContext;
	if (count > 8 || !c.Mask(0, profile))
		return false;
	int coords[8 * 4];
	for (size_t i = 0; i < count; i++) {
		coords[i * 4] = boxes[i].left + c.offset.x;
		coords[i * 4 + 1] = boxes[i].top + c.offset.y;
		coords[i * 4 + 2] = boxes[i].right + c.offset.x;
		coords[i * 4 + 3] = boxes[i].bottom + c.offset.y;
	}
	c.UseProgram(c.edges);
	c.Uniform4iv(c.boxes, count, coords);
	c.Uniform4i(c.tint, color.red, color.green, color.blue, count);
	return c.Draw(region, glow ? 4 : 3, alpha);
}


bool
GLESCompositor::Finish()
{
	if (!_Submit())
		return false;
	if (!_Retire(kTimeout)) {
		// Keep the fence alive. The worker polls it without holding up
		// callers on the desktop lock, then allows new submissions.
		fContext->retryAt = system_time() + 1000000;
		return false;
	}
	fContext->ready = !fContext->failed;
	return fContext->ready;
}


bool
GLESCompositor::_Submit()
{
	Context& c = *fContext;
	c.ready = false;
	if (Pending() || c.failed)
		return false;
	c.fence = c.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	if (!c.fence)
		c.failed = true;
	return c.fence != NULL;
}


bool
GLESCompositor::_Retire(bigtime_t timeout)
{
	Context& c = *fContext;
	Name status = c.ClientWaitSync(c.fence, GL_SYNC_FLUSH_COMMANDS_BIT, timeout * 1000);
	return _FinishWait(status, status == GL_TIMEOUT_EXPIRED && c.CheckForReset());
}


bool
GLESCompositor::_FinishWait(uint32 status, bool reset)
{
	// Only this fence protects a private texture. Never retire a pending
	// framebuffer copy until its own completion callback has run.
	if (status == GL_TIMEOUT_EXPIRED && !reset)
		return false;
	Context& c = *fContext;
	c.DeleteSync(c.fence);
	c.fence = NULL;
	if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
		c.failed = true;
	c.Check();
	return true;
}


bool
GLESCompositor::Present(const BRegion& damage, uint32 generation, uint32 pitch, void* destination,
	bool readback)
{
	Context& c = *fContext;
	if (!c.ready || c.failed || generation != c.generation || pitch < uint32(c.width) * 4
		|| pitch % 4 || damage.CountRects() <= 0 || damage.CountRects() > 256)
		return false;
	clipping_rect bounds = damage.FrameInt();
	if (bounds.left < 0 || bounds.top < 0 || bounds.right >= c.width || bounds.bottom >= c.height)
		return false;
	if ((c.buffered || readback) && (!destination || !c.supportsReadback))
		return false;
	c.ready = false;
	if (c.buffered || readback) {
		// The display can replace its drawing buffer on the next mode
		// change. Complete all writes while the caller holds the lock.
		c.PixelStorei(GL_PACK_ROW_LENGTH, pitch / 4);
		for (int32 i = 0; i < damage.CountRects(); i++) {
			clipping_rect r = damage.RectAtInt(i);
			uint8* pixels = (uint8*)destination + size_t(r.top) * pitch + r.left * 4;
			c.ReadPixels(r.left, r.top, r.right - r.left + 1, r.bottom - r.top + 1,
				GL_BGRA_EXT, GL_UNSIGNED_BYTE, pixels);
		}
		c.PixelStorei(GL_PACK_ROW_LENGTH, 0);
		return c.Check();
	}
	int32 rects[256 * 4];
	int32 count = 0;
	auto append = [&](clipping_rect r) {
		if (count == 256)
			return false;
		rects[4 * count] = r.left;
		rects[4 * count + 1] = r.top;
		rects[4 * count + 2] = r.right;
		rects[4 * count + 3] = r.bottom;
		count++;
		return true;
	};
	for (int32 i = 0; i < damage.CountRects(); i++) {
		clipping_rect r = damage.RectAtInt(i);
		// On V3D the aligned copy can leave an entire rectangle stale
		// when it reaches the bottom of a 2160-line buffer. Send the
		// last row through the edge copy in the same submission. If the
		// list no longer fits, let the caller repaint on the CPU.
		if (r.bottom == c.height - 1 && r.top < r.bottom) {
			clipping_rect body = r;
			body.bottom--;
			if (!append(body))
				return false;
			r.top = r.bottom;
		}
		if (!append(r))
			return false;
	}
	PresentRequest request = {};
	request.version = 1;
	request.rects = rects;
	request.count = count;
	request.framesInFlight = 1;
	request.completed = [](void* cookie) { release_sem((sem_id)(addr_t)cookie); };
	request.cookie = (void*)(addr_t)c.done;
	if (destination) {
		request.backBits = destination;
		request.backPitch = pitch;
		request.backWidth = c.width;
		request.backHeight = c.height;
	} else
		request.frontPitch = pitch;
	int result = c.present(c.frame, &request);
	if (result != 0) {
		c.retryAt = system_time() + 1000000;
		return false;
	}
	c.imported = true;
	bigtime_t deadline = system_time() + kTimeout;
	status_t status;
	do {
		status = acquire_sem_etc(c.done, 1, B_ABSOLUTE_TIMEOUT, deadline);
	} while (status == B_INTERRUPTED);
	if (status != B_OK) {
		// The asynchronous copy can still overwrite a CPU repaint.
		// Disable new submissions and repaint again once it retires.
		c.lateDamage = damage;
		c.retryAt = system_time() + 1000000;
		return false;
	}
	return true;
}
