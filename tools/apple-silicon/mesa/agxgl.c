/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * agxgl: OpenGL ES 2 off screen (EGL without a window or a surface), the
 * same on Linux and on air/OS, so that the pixels can be compared between
 * Fedora's asahi driver and air/OS' on the same Mac:
 *
 *	agxgl tri [runs] [out.ppm]
 *		agxtri's 64x64 triangle (tools/apple-silicon/agx-capture): a
 *		64x64 RGBA8 render buffer cleared to dark blue, a triangle with a
 *		red, a green and a blue corner, glReadPixels(); the FNV-1a of the
 *		pixels, each run drawn and read again
 *	agxgl scene [frames] [width height] [out.ppm]
 *		a lit, textured torus turning a degree a frame, drawn with a depth
 *		buffer into a texture, which a second pass draws on a quad with a
 *		blended triangle over it; each frame read back and hashed: the
 *		FNV-1a of every frame's pixels folded into one, the first and last
 *		frame's, the frames per second (draw and read back)
 *	agxgl info
 *		GL_RENDERER, GL_VERSION, GL_EXTENSIONS' length
 *
 * Environment: AGXGL_LIST=1 prints every frame's hash; AGXGL_TIMER=1 times
 * each frame with EXT_disjoint_timer_query (GL_TIME_ELAPSED_EXT, a
 * GL_TIMESTAMP_EXT against glGetInteger64v()); AGXGL_READ_EVERY=n
 * reads back every n-th frame only (0: the last; frames queue up on the
 * GPU); AGXGL_RINGS and AGXGL_SIDES make the torus finer (more geometry
 * than the tiler heap holds at first). The trigonometry is the program's
 * own (the C libraries round differently, the GPU's pixels are what is
 * compared): build it with -ffp-contract=off everywhere.
 *
 * Needs no headers but the C library's: the few EGL and GL entry points
 * are declared here. On Linux:
 *	gcc -O2 -ffp-contract=off -o agxgl agxgl.c -lEGL -lGLESv2 -lm
 * On air/OS (cross): see build.sh.
 */

#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>


typedef void* EGLDisplay;
typedef void* EGLConfig;
typedef void* EGLContext;
typedef void* EGLSurface;
typedef int32_t EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef intptr_t EGLAttrib;

#define EGL_PLATFORM_SURFACELESS_MESA	0x31DD
#define EGL_NONE						0x3038
#define EGL_RENDERABLE_TYPE				0x3040
#define EGL_OPENGL_ES2_BIT				0x0004
#define EGL_SURFACE_TYPE				0x3033
#define EGL_OPENGL_ES_API				0x30A0
#define EGL_CONTEXT_CLIENT_VERSION		0x3098

extern EGLDisplay eglGetPlatformDisplay(EGLenum, void*, const EGLAttrib*);
extern EGLDisplay eglGetDisplay(void*);
extern EGLBoolean eglInitialize(EGLDisplay, EGLint*, EGLint*);
extern EGLBoolean eglChooseConfig(EGLDisplay, const EGLint*, EGLConfig*,
	EGLint, EGLint*);
extern EGLBoolean eglBindAPI(EGLenum);
extern EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext,
	const EGLint*);
extern EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface,
	EGLContext);
extern EGLBoolean eglDestroyContext(EGLDisplay, EGLContext);
extern EGLint eglGetError(void);
extern EGLBoolean eglTerminate(EGLDisplay);
extern void (*eglGetProcAddress(const char*))(void);

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef unsigned char GLubyte;
typedef unsigned char GLboolean;
typedef char GLchar;
typedef intptr_t GLsizeiptr;

#define GL_FRAMEBUFFER			0x8D40
#define GL_RENDERBUFFER			0x8D41
#define GL_RGBA8				0x8058
#define GL_DEPTH_COMPONENT16	0x81A5
#define GL_COLOR_ATTACHMENT0	0x8CE0
#define GL_DEPTH_ATTACHMENT		0x8D00
#define GL_FRAMEBUFFER_COMPLETE	0x8CD5
#define GL_VERTEX_SHADER		0x8B31
#define GL_FRAGMENT_SHADER		0x8B30
#define GL_COMPILE_STATUS		0x8B81
#define GL_LINK_STATUS			0x8B82
#define GL_COLOR_BUFFER_BIT		0x4000
#define GL_DEPTH_BUFFER_BIT		0x0100
#define GL_FLOAT				0x1406
#define GL_UNSIGNED_SHORT		0x1403
#define GL_FALSE				0
#define GL_TRUE					1
#define GL_TRIANGLES			0x0004
#define GL_TRIANGLE_STRIP		0x0005
#define GL_RGBA					0x1908
#define GL_UNSIGNED_BYTE		0x1401
#define GL_RENDERER				0x1F01
#define GL_VERSION				0x1F02
#define GL_EXTENSIONS			0x1F03
#define GL_DEPTH_TEST			0x0B71
#define GL_CULL_FACE			0x0B44
#define GL_BLEND				0x0BE2
#define GL_SRC_ALPHA			0x0302
#define GL_ONE_MINUS_SRC_ALPHA	0x0303
#define GL_TEXTURE_2D			0x0DE1
#define GL_TEXTURE0				0x84C0
#define GL_TEXTURE_MIN_FILTER	0x2801
#define GL_TEXTURE_MAG_FILTER	0x2800
#define GL_TEXTURE_WRAP_S		0x2802
#define GL_TEXTURE_WRAP_T		0x2803
#define GL_LINEAR				0x2601
#define GL_NEAREST				0x2600
#define GL_REPEAT				0x2901
#define GL_CLAMP_TO_EDGE		0x812F
#define GL_LINEAR_MIPMAP_LINEAR	0x2703
#define GL_ARRAY_BUFFER			0x8892
#define GL_ELEMENT_ARRAY_BUFFER	0x8893
#define GL_STATIC_DRAW			0x88E4
#define GL_NO_ERROR				0

// EXT_disjoint_timer_query (AGXGL_TIMER=1)
#define GL_QUERY_RESULT_EXT		0x8866
#define GL_TIME_ELAPSED_EXT		0x88BF
#define GL_TIMESTAMP_EXT		0x8E28
typedef void (*GenQueries)(GLsizei, GLuint*);
typedef void (*BeginQuery)(GLenum, GLuint);
typedef void (*EndQuery)(GLenum);
typedef void (*QueryCounter)(GLuint, GLenum);
typedef void (*GetQueryObjectui64)(GLuint, GLenum, uint64_t*);
typedef void (*GetInteger64)(GLenum, int64_t*);
extern void glGenFramebuffers(GLsizei, GLuint*);
extern void glBindFramebuffer(GLenum, GLuint);
extern void glGenRenderbuffers(GLsizei, GLuint*);
extern void glBindRenderbuffer(GLenum, GLuint);
extern void glRenderbufferStorage(GLenum, GLenum, GLsizei, GLsizei);
extern void glFramebufferRenderbuffer(GLenum, GLenum, GLenum, GLuint);
extern void glFramebufferTexture2D(GLenum, GLenum, GLenum, GLuint, GLint);
extern GLenum glCheckFramebufferStatus(GLenum);
extern GLuint glCreateShader(GLenum);
extern void glShaderSource(GLuint, GLsizei, const GLchar* const*,
	const GLint*);
extern void glCompileShader(GLuint);
extern void glGetShaderiv(GLuint, GLenum, GLint*);
extern void glGetShaderInfoLog(GLuint, GLsizei, GLsizei*, GLchar*);
extern GLuint glCreateProgram(void);
extern void glAttachShader(GLuint, GLuint);
extern void glBindAttribLocation(GLuint, GLuint, const GLchar*);
extern void glLinkProgram(GLuint);
extern void glGetProgramiv(GLuint, GLenum, GLint*);
extern void glUseProgram(GLuint);
extern GLint glGetUniformLocation(GLuint, const GLchar*);
extern void glUniformMatrix4fv(GLint, GLsizei, GLboolean, const GLfloat*);
extern void glUniform3f(GLint, GLfloat, GLfloat, GLfloat);
extern void glUniform1i(GLint, GLint);
extern void glViewport(GLint, GLint, GLsizei, GLsizei);
extern void glClearColor(GLfloat, GLfloat, GLfloat, GLfloat);
extern void glClear(GLuint);
extern void glEnable(GLenum);
extern void glDisable(GLenum);
extern void glBlendFunc(GLenum, GLenum);
extern void glVertexAttribPointer(GLuint, GLint, GLenum, unsigned char,
	GLsizei, const void*);
extern void glEnableVertexAttribArray(GLuint);
extern void glDisableVertexAttribArray(GLuint);
extern void glDrawArrays(GLenum, GLint, GLsizei);
extern void glDrawElements(GLenum, GLsizei, GLenum, const void*);
extern void glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum,
	void*);
extern void glFinish(void);
extern GLenum glGetError(void);
extern const GLubyte* glGetString(GLenum);
extern void glGenTextures(GLsizei, GLuint*);
extern void glBindTexture(GLenum, GLuint);
extern void glActiveTexture(GLenum);
extern void glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint,
	GLenum, GLenum, const void*);
extern void glTexParameteri(GLenum, GLenum, GLint);
extern void glGenerateMipmap(GLenum);
extern void glGenBuffers(GLsizei, GLuint*);
extern void glBindBuffer(GLenum, GLuint);
extern void glBufferData(GLenum, GLsizeiptr, const void*, GLenum);


static double
now_seconds(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}


static uint32_t
fnv1a(const uint8_t* data, size_t size, uint32_t hash)
{
	for (size_t i = 0; i < size; i++) {
		hash ^= data[i];
		hash *= 0x01000193;
	}
	return hash;
}


static GLuint
compile(GLenum type, const char* source)
{
	GLuint shader = glCreateShader(type);
	glShaderSource(shader, 1, &source, NULL);
	glCompileShader(shader);
	GLint ok = 0;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[1024];
		glGetShaderInfoLog(shader, sizeof(log), NULL, log);
		fprintf(stderr, "shader: %s\n", log);
		exit(1);
	}
	return shader;
}


static GLuint
link_program(const char* vertex, const char* fragment, const char** attributes,
	int attributeCount)
{
	GLuint program = glCreateProgram();
	glAttachShader(program, compile(GL_VERTEX_SHADER, vertex));
	glAttachShader(program, compile(GL_FRAGMENT_SHADER, fragment));
	for (int i = 0; i < attributeCount; i++)
		glBindAttribLocation(program, i, attributes[i]);
	glLinkProgram(program);
	GLint linked = 0;
	glGetProgramiv(program, GL_LINK_STATUS, &linked);
	if (!linked) {
		fprintf(stderr, "link failed\n");
		exit(1);
	}
	return program;
}


static void
write_ppm(const char* path, const uint8_t* pixels, int width, int height)
{
	FILE* file = fopen(path, "wb");
	if (file == NULL)
		return;
	fprintf(file, "P6\n%d %d\n255\n", width, height);
	// GL's rows go up: write them top first
	for (int y = height - 1; y >= 0; y--) {
		for (int x = 0; x < width; x++)
			fwrite(&pixels[(y * width + x) * 4], 1, 3, file);
	}
	fclose(file);
}


static EGLDisplay sDisplay;
static EGLContext sContext;


static int
init_egl(void)
{
	sDisplay = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, NULL,
		NULL);
	EGLint major, minor;
	if (sDisplay == NULL || !eglInitialize(sDisplay, &major, &minor)) {
		// air/OS' EGL has the one display
		sDisplay = eglGetDisplay(NULL);
		if (sDisplay == NULL || !eglInitialize(sDisplay, &major, &minor)) {
			fprintf(stderr, "EGL: no display (%#x)\n", eglGetError());
			return 1;
		}
	}
	static const EGLint kConfig[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_SURFACE_TYPE, 0, EGL_NONE };
	EGLConfig config;
	EGLint count = 0;
	if (!eglChooseConfig(sDisplay, kConfig, &config, 1, &count) || count < 1) {
		fprintf(stderr, "EGL: no config (%#x)\n", eglGetError());
		return 1;
	}
	eglBindAPI(EGL_OPENGL_ES_API);
	static const EGLint kContext[] = { EGL_CONTEXT_CLIENT_VERSION, 2,
		EGL_NONE };
	sContext = eglCreateContext(sDisplay, config, NULL, kContext);
	if (sContext == NULL || !eglMakeCurrent(sDisplay, NULL, NULL, sContext)) {
		fprintf(stderr, "EGL: no context (%#x)\n", eglGetError());
		return 1;
	}
	fprintf(stderr, "GL_RENDERER %s, GL_VERSION %s\n",
		glGetString(GL_RENDERER), glGetString(GL_VERSION));
	return 0;
}


static void
fini_egl(void)
{
	eglMakeCurrent(sDisplay, NULL, NULL, NULL);
	eglDestroyContext(sDisplay, sContext);
	eglTerminate(sDisplay);
}


#ifdef __HAIKU__
#include <image.h>

/*!	A crash: where, as image and offset (addr2line on the build host),
	and the frame pointer chain. The minimum lab image has no Debugger.
*/
static void
print_address(const char* what, unsigned long address)
{
	image_info info;
	int32 cookie = 0;
	while (get_next_image_info(0, &cookie, &info) == B_OK) {
		unsigned long start = (unsigned long)info.text;
		if (address >= start && address < start + info.text_size) {
			fprintf(stderr, "  %s %#lx: %s + %#lx\n", what, address,
				info.name, address - start);
			return;
		}
	}
	fprintf(stderr, "  %s %#lx\n", what, address);
}


static void
crash_handler(int signal, siginfo_t* info, void* _context)
{
	ucontext_t* context = (ucontext_t*)_context;
	fprintf(stderr, "agxgl: signal %d at address %p\n", signal,
		info->si_addr);
	print_address("pc", context->uc_mcontext.elr);
	print_address("lr", context->uc_mcontext.lr);
	unsigned long* frame = (unsigned long*)context->uc_mcontext.x[29];
	for (int i = 0; i < 24 && frame != NULL; i++) {
		print_address("frame", frame[1]);
		frame = (unsigned long*)frame[0];
	}
	_exit(128 + signal);
}


static void
install_crash_handler(void)
{
	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = crash_handler;
	action.sa_flags = SA_SIGINFO;
	sigaction(SIGSEGV, &action, NULL);
	sigaction(SIGBUS, &action, NULL);
	sigaction(SIGILL, &action, NULL);
	sigaction(SIGABRT, &action, NULL);
	sigaction(SIGFPE, &action, NULL);
}
#else
static void install_crash_handler(void) {}
#endif


//	#pragma mark - tri


static int
run_triangle(int runs, const char* ppm)
{
	enum { WIDTH = 64, HEIGHT = 64 };
	static const char* kVertex =
		"attribute vec2 position;\n"
		"attribute vec3 color;\n"
		"varying vec3 v_color;\n"
		"void main() {\n"
		"	v_color = color;\n"
		"	gl_Position = vec4(position, 0.0, 1.0);\n"
		"}\n";
	static const char* kFragment =
		"precision mediump float;\n"
		"varying vec3 v_color;\n"
		"void main() {\n"
		"	gl_FragColor = vec4(v_color, 1.0);\n"
		"}\n";

	GLuint framebuffer, renderbuffer;
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glGenRenderbuffers(1, &renderbuffer);
	glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, WIDTH, HEIGHT);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		GL_RENDERBUFFER, renderbuffer);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		fprintf(stderr, "framebuffer incomplete\n");
		return 1;
	}
	const char* attributes[] = { "position", "color" };
	glUseProgram(link_program(kVertex, kFragment, attributes, 2));

	static const GLfloat kPositions[] = { -0.8f, -0.8f, 0.8f, -0.8f,
		0.0f, 0.8f };
	static const GLfloat kColors[] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kPositions);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 0, kColors);
	glEnableVertexAttribArray(1);
	glViewport(0, 0, WIDTH, HEIGHT);

	static uint8_t pixels[WIDTH * HEIGHT * 4];
	uint32_t first = 0;
	int differ = 0;
	double start = now_seconds();
	for (int run = 0; run < runs; run++) {
		glClearColor(0.0f, 0.0f, 0.25f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		glFinish();
		memset(pixels, 0, sizeof(pixels));
		glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
		uint32_t hash = fnv1a(pixels, sizeof(pixels), 0x811c9dc5);
		if (run == 0)
			first = hash;
		else if (hash != first)
			differ++;
	}
	double seconds = now_seconds() - start;
	uint32_t covered = 0;
	for (size_t i = 0; i < WIDTH * HEIGHT; i++) {
		if (pixels[i * 4] != 0 || pixels[i * 4 + 1] != 0
			|| pixels[i * 4 + 2] != 0x40)
			covered++;
	}
	printf("tri: %dx%d RGBA8, FNV-1a %08x, %u of %u not the clear colour; "
		"centre %02x%02x%02x%02x; %d runs, %d with another hash; %.3f ms a "
		"run; GL error %#x\n", WIDTH, HEIGHT, first, covered, WIDTH * HEIGHT,
		pixels[(32 * WIDTH + 32) * 4], pixels[(32 * WIDTH + 32) * 4 + 1],
		pixels[(32 * WIDTH + 32) * 4 + 2], pixels[(32 * WIDTH + 32) * 4 + 3],
		runs, differ, seconds * 1000 / runs, glGetError());
	if (ppm != NULL)
		write_ppm(ppm, pixels, WIDTH, HEIGHT);
	return differ != 0;
}


//	#pragma mark - scene


/*!	sin() and cos() of its own: the C libraries' (glibc's, Haiku's) may
	round differently, and the GPU's pixels are to be compared, not the
	CPU's arithmetic. Only IEEE double basics (built with
	-ffp-contract=off: no fused multiply-adds either).
*/
static double
own_sin(double x)
{
	const double pi = 3.14159265358979323846;
	while (x > pi)
		x -= 2 * pi;
	while (x < -pi)
		x += 2 * pi;
	double term = x, sum = x, x2 = x * x;
	for (int n = 1; n < 12; n++) {
		term = -term * x2 / ((2 * n) * (2 * n + 1));
		sum += term;
	}
	return sum;
}


static float
own_sinf(float x)
{
	return (float)own_sin(x);
}


static float
own_cosf(float x)
{
	return (float)own_sin((double)x + 1.57079632679489661923);
}


static float
own_tanf(float x)
{
	return (float)(own_sin(x) / own_sin((double)x + 1.57079632679489661923));
}


static float
own_sqrtf(float x)
{
	// Newton's method in double; exact enough for a normalised axis
	double r = x > 1 ? x : 1;
	for (int i = 0; i < 60; i++)
		r = 0.5 * (r + x / r);
	return (float)r;
}

#define cosf own_cosf
#define sinf own_sinf
#define tanf own_tanf
#define sqrtf own_sqrtf


static void
matrix_multiply(float* out, const float* a, const float* b)
{
	float r[16];
	for (int c = 0; c < 4; c++) {
		for (int row = 0; row < 4; row++) {
			float sum = 0;
			for (int k = 0; k < 4; k++)
				sum += a[k * 4 + row] * b[c * 4 + k];
			r[c * 4 + row] = sum;
		}
	}
	memcpy(out, r, sizeof(r));
}


static void
matrix_perspective(float* m, float fovy, float aspect, float zNear, float zFar)
{
	float f = 1.0f / tanf(fovy / 2);
	memset(m, 0, 16 * sizeof(float));
	m[0] = f / aspect;
	m[5] = f;
	m[10] = (zFar + zNear) / (zNear - zFar);
	m[11] = -1;
	m[14] = 2 * zFar * zNear / (zNear - zFar);
}


static void
matrix_rotation(float* m, float angle, float x, float y, float z, float tz)
{
	float c = cosf(angle), s = sinf(angle);
	float length = sqrtf(x * x + y * y + z * z);
	x /= length; y /= length; z /= length;
	float t[16] = {
		x * x * (1 - c) + c, y * x * (1 - c) + z * s, x * z * (1 - c) - y * s, 0,
		x * y * (1 - c) - z * s, y * y * (1 - c) + c, y * z * (1 - c) + x * s, 0,
		x * z * (1 - c) + y * s, y * z * (1 - c) - x * s, z * z * (1 - c) + c, 0,
		0, 0, tz, 1
	};
	memcpy(m, t, sizeof(t));
}


static int
run_scene(int frames, int width, int height, const char* ppm)
{
	static const char* kTorusVertex =
		"attribute vec3 position;\n"
		"attribute vec3 normal;\n"
		"attribute vec2 uv;\n"
		"uniform mat4 mvp;\n"
		"uniform mat4 model;\n"
		"varying vec3 v_normal;\n"
		"varying vec2 v_uv;\n"
		"void main() {\n"
		"	v_normal = (model * vec4(normal, 0.0)).xyz;\n"
		"	v_uv = uv;\n"
		"	gl_Position = mvp * vec4(position, 1.0);\n"
		"}\n";
	static const char* kTorusFragment =
		"precision mediump float;\n"
		"uniform vec3 light;\n"
		"uniform sampler2D checker;\n"
		"varying vec3 v_normal;\n"
		"varying vec2 v_uv;\n"
		"void main() {\n"
		"	float d = max(dot(normalize(v_normal), light), 0.0);\n"
		"	vec3 base = texture2D(checker, v_uv * vec2(8.0, 2.0)).rgb;\n"
		"	gl_FragColor = vec4(base * (0.2 + 0.8 * d), 1.0);\n"
		"}\n";
	static const char* kQuadVertex =
		"attribute vec2 position;\n"
		"varying vec2 v_uv;\n"
		"void main() {\n"
		"	v_uv = position * 0.5 + 0.5;\n"
		"	gl_Position = vec4(position, 0.0, 1.0);\n"
		"}\n";
	static const char* kQuadFragment =
		"precision mediump float;\n"
		"uniform sampler2D image;\n"
		"varying vec2 v_uv;\n"
		"void main() {\n"
		"	gl_FragColor = texture2D(image, v_uv);\n"
		"}\n";
	static const char* kBlendVertex =
		"attribute vec2 position;\n"
		"void main() {\n"
		"	gl_Position = vec4(position, 0.0, 1.0);\n"
		"}\n";
	static const char* kBlendFragment =
		"precision mediump float;\n"
		"void main() {\n"
		"	gl_FragColor = vec4(1.0, 0.8, 0.1, 0.35);\n"
		"}\n";

	// the torus: rings x sides quads (AGXGL_RINGS, AGXGL_SIDES: more
	// geometry, up to 65536 vertices, for the tiler heap's growth)
	int RINGS = getenv("AGXGL_RINGS") != NULL ? atoi(getenv("AGXGL_RINGS"))
		: 48;
	int SIDES = getenv("AGXGL_SIDES") != NULL ? atoi(getenv("AGXGL_SIDES"))
		: 24;
	if (RINGS < 3 || SIDES < 3 || (RINGS + 1) * (SIDES + 1) > 65536) {
		fprintf(stderr, "AGXGL_RINGS/AGXGL_SIDES out of range\n");
		return 1;
	}
	int vertexCount = (RINGS + 1) * (SIDES + 1);
	float* vertices = (float*)malloc(vertexCount * 8 * sizeof(float));
	uint16_t* indices = (uint16_t*)malloc(RINGS * SIDES * 6 * sizeof(uint16_t));
	int v = 0;
	for (int i = 0; i <= RINGS; i++) {
		float u = (float)i / RINGS * 2 * (float)M_PI;
		for (int j = 0; j <= SIDES; j++) {
			float w = (float)j / SIDES * 2 * (float)M_PI;
			float cx = cosf(u), cy = sinf(u);
			float nx = cosf(w) * cx, ny = cosf(w) * cy, nz = sinf(w);
			float* out = &vertices[v * 8];
			out[0] = cx * 0.7f + nx * 0.3f;
			out[1] = cy * 0.7f + ny * 0.3f;
			out[2] = nz * 0.3f;
			out[3] = nx; out[4] = ny; out[5] = nz;
			out[6] = (float)i / RINGS;
			out[7] = (float)j / SIDES;
			v++;
		}
	}
	int indexCount = 0;
	for (int i = 0; i < RINGS; i++) {
		for (int j = 0; j < SIDES; j++) {
			uint16_t a = i * (SIDES + 1) + j, b = a + SIDES + 1;
			uint16_t quad[6] = { a, b, (uint16_t)(a + 1), (uint16_t)(a + 1), b,
				(uint16_t)(b + 1) };
			memcpy(&indices[indexCount], quad, sizeof(quad));
			indexCount += 6;
		}
	}
	GLuint buffers[2];
	glGenBuffers(2, buffers);
	glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
	glBufferData(GL_ARRAY_BUFFER, vertexCount * 8 * sizeof(float), vertices,
		GL_STATIC_DRAW);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, indexCount * sizeof(uint16_t),
		indices, GL_STATIC_DRAW);
	free(vertices);
	free(indices);

	// a checker texture with mipmaps
	enum { CHECKER = 64 };
	static uint8_t checker[CHECKER * CHECKER * 4];
	for (int y = 0; y < CHECKER; y++) {
		for (int x = 0; x < CHECKER; x++) {
			uint8_t* p = &checker[(y * CHECKER + x) * 4];
			int on = ((x / 8) ^ (y / 8)) & 1;
			p[0] = on ? 230 : 40;
			p[1] = on ? 90 : 160;
			p[2] = on ? 60 : 220;
			p[3] = 255;
		}
	}
	GLuint textures[2];
	glGenTextures(2, textures);
	glBindTexture(GL_TEXTURE_2D, textures[0]);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, CHECKER, CHECKER, 0, GL_RGBA,
		GL_UNSIGNED_BYTE, checker);
	glGenerateMipmap(GL_TEXTURE_2D);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
		GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

	// pass 1 renders into this texture, with a depth buffer
	glBindTexture(GL_TEXTURE_2D, textures[1]);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA,
		GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	GLuint framebuffers[2], renderbuffers[2];
	glGenFramebuffers(2, framebuffers);
	glGenRenderbuffers(2, renderbuffers);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffers[0]);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
		textures[1], 0);
	glBindRenderbuffer(GL_RENDERBUFFER, renderbuffers[0]);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, width, height);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
		GL_RENDERBUFFER, renderbuffers[0]);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		fprintf(stderr, "framebuffer 1 incomplete\n");
		return 1;
	}
	// pass 2: the result
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffers[1]);
	glBindRenderbuffer(GL_RENDERBUFFER, renderbuffers[1]);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, width, height);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		GL_RENDERBUFFER, renderbuffers[1]);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		fprintf(stderr, "framebuffer 2 incomplete\n");
		return 1;
	}

	const char* torusAttributes[] = { "position", "normal", "uv" };
	GLuint torus = link_program(kTorusVertex, kTorusFragment, torusAttributes,
		3);
	const char* quadAttributes[] = { "position" };
	GLuint quad = link_program(kQuadVertex, kQuadFragment, quadAttributes, 1);
	GLuint blend = link_program(kBlendVertex, kBlendFragment, quadAttributes,
		1);
	GLint mvpLocation = glGetUniformLocation(torus, "mvp");
	GLint modelLocation = glGetUniformLocation(torus, "model");
	glUseProgram(torus);
	glUniform3f(glGetUniformLocation(torus, "light"), 0.48f, 0.64f, 0.6f);
	glUniform1i(glGetUniformLocation(torus, "checker"), 0);
	glUseProgram(quad);
	glUniform1i(glGetUniformLocation(quad, "image"), 0);

	static const GLfloat kQuad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
	static const GLfloat kTriangle[] = { -0.9f, 0.9f, 0.2f, -0.6f, 0.9f, 0.7f };
	float projection[16];
	matrix_perspective(projection, 0.9f, (float)width / height, 0.5f, 10.0f);

	size_t size = (size_t)width * height * 4;
	uint8_t* pixels = (uint8_t*)malloc(size);
	// AGXGL_LIST=1: every frame's hash
	int listFrames = getenv("AGXGL_LIST") != NULL;
	// AGXGL_READ_EVERY=n: read back every n-th frame only (0: the last),
	// so that frames queue up on the GPU (for the kill test)
	int readEvery = getenv("AGXGL_READ_EVERY") != NULL
		? atoi(getenv("AGXGL_READ_EVERY")) : 1;
	uint32_t all = 0x811c9dc5, firstHash = 0, lastHash = 0;
	// AGXGL_TIMER=1: each frame's GPU time (GL_TIME_ELAPSED_EXT) against
	// the processor's for draw and read back, and a GL_TIMESTAMP_EXT at its
	// start against glGetInteger64v(GL_TIMESTAMP_EXT) just before
	int timer = getenv("AGXGL_TIMER") != NULL;
	GenQueries genQueries = NULL;
	BeginQuery beginQuery = NULL;
	EndQuery endQuery = NULL;
	QueryCounter queryCounter = NULL;
	GetQueryObjectui64 getQueryObject = NULL;
	GetInteger64 getInteger64 = NULL;
	GLuint queries[2];
	double gpuSum = 0, cpuSum = 0, gpuMin = 1e30, gpuMax = 0;
	double stampMin = 1e30, stampMax = -1e30;
	int timed = 0;
	if (timer) {
		genQueries = (GenQueries)eglGetProcAddress("glGenQueriesEXT");
		beginQuery = (BeginQuery)eglGetProcAddress("glBeginQueryEXT");
		endQuery = (EndQuery)eglGetProcAddress("glEndQueryEXT");
		queryCounter = (QueryCounter)eglGetProcAddress("glQueryCounterEXT");
		getQueryObject = (GetQueryObjectui64)eglGetProcAddress(
			"glGetQueryObjectui64vEXT");
		getInteger64 = (GetInteger64)eglGetProcAddress("glGetInteger64vEXT");
		if (genQueries == NULL || beginQuery == NULL || endQuery == NULL
			|| queryCounter == NULL || getQueryObject == NULL
			|| getInteger64 == NULL) {
			fprintf(stderr, "no EXT_disjoint_timer_query\n");
			return 1;
		}
		genQueries(2, queries);
	}
	double start = now_seconds();
	for (int frame = 0; frame < frames; frame++) {
		double frameStart = now_seconds();
		int64_t cpuStamp = 0;
		if (timer) {
			getInteger64(GL_TIMESTAMP_EXT, &cpuStamp);
			queryCounter(queries[1], GL_TIMESTAMP_EXT);
			beginQuery(GL_TIME_ELAPSED_EXT, queries[0]);
		}
		// pass 1: the torus, turned by a degree a frame
		glBindFramebuffer(GL_FRAMEBUFFER, framebuffers[0]);
		glViewport(0, 0, width, height);
		glEnable(GL_DEPTH_TEST);
		glEnable(GL_CULL_FACE);
		glDisable(GL_BLEND);
		glClearColor(0.05f, 0.05f, 0.1f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		glUseProgram(torus);
		float model[16], mvp[16];
		matrix_rotation(model, frame * (float)M_PI / 180, 1.0f, 0.6f, 0.3f,
			-2.6f);
		matrix_multiply(mvp, projection, model);
		glUniformMatrix4fv(mvpLocation, 1, GL_FALSE, mvp);
		glUniformMatrix4fv(modelLocation, 1, GL_FALSE, model);
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, textures[0]);
		glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
		glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 32, (void*)0);
		glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 32, (void*)12);
		glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 32, (void*)24);
		glEnableVertexAttribArray(0);
		glEnableVertexAttribArray(1);
		glEnableVertexAttribArray(2);
		glDrawElements(GL_TRIANGLES, indexCount, GL_UNSIGNED_SHORT, (void*)0);
		glDisableVertexAttribArray(1);
		glDisableVertexAttribArray(2);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

		// pass 2: the texture on a quad, a blended triangle over it
		glBindFramebuffer(GL_FRAMEBUFFER, framebuffers[1]);
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_CULL_FACE);
		glUseProgram(quad);
		glBindTexture(GL_TEXTURE_2D, textures[1]);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kQuad);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glUseProgram(blend);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kTriangle);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		if (timer) {
			endQuery(GL_TIME_ELAPSED_EXT);
			glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
			uint64_t elapsed = 0, stamp = 0;
			getQueryObject(queries[0], GL_QUERY_RESULT_EXT, &elapsed);
			getQueryObject(queries[1], GL_QUERY_RESULT_EXT, &stamp);
			double cpu = (now_seconds() - frameStart) * 1e9;
			gpuSum += elapsed;
			cpuSum += cpu;
			if (elapsed < gpuMin)
				gpuMin = elapsed;
			if (elapsed > gpuMax)
				gpuMax = elapsed;
			double difference = (double)stamp - (double)cpuStamp;
			if (difference < stampMin)
				stampMin = difference;
			if (difference > stampMax)
				stampMax = difference;
			timed++;
			if (listFrames) {
				printf("frame %d: GPU %llu ns, processor %.0f ns, time stamp "
					"%+.0f ns after glGetInteger64v()'s\n", frame,
					(unsigned long long)elapsed, cpu, difference);
			}
		}

		if (frame != frames - 1
			&& (readEvery <= 0 || frame % readEvery != 0))
			continue;
		glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
		uint32_t hash = fnv1a(pixels, size, 0x811c9dc5);
		if (listFrames)
			printf("frame %d %08x\n", frame, hash);
		if (frame == 0)
			firstHash = hash;
		lastHash = hash;
		all = fnv1a((const uint8_t*)&hash, sizeof(hash), all);
	}
	double seconds = now_seconds() - start;
	printf("scene: %d frames %dx%d, FNV-1a of all %08x, first %08x, last %08x;"
		" %.1f frames/s (%.2f ms a frame, read back included); GL error %#x\n",
		frames, width, height, all, firstHash, lastHash, frames / seconds,
		seconds * 1000 / frames, glGetError());
	if (timed > 0) {
		printf("timer: %d frames, GPU %.0f ns a frame (%.0f to %.0f), the "
			"processor's draw and wait %.0f ns; GL_TIMESTAMP_EXT %+.0f to "
			"%+.0f ns from glGetInteger64v()'s\n", timed, gpuSum / timed,
			gpuMin, gpuMax, cpuSum / timed, stampMin, stampMax);
	}
	if (ppm != NULL)
		write_ppm(ppm, pixels, width, height);
	free(pixels);
	return 0;
}


int
main(int argc, char** argv)
{
	const char* mode = argc > 1 ? argv[1] : "tri";
	setvbuf(stdout, NULL, _IOLBF, 0);
	install_crash_handler();
	if (init_egl() != 0)
		return 1;
	int result = 0;
	if (strcmp(mode, "tri") == 0) {
		int runs = argc > 2 ? atoi(argv[2]) : 1;
		result = run_triangle(runs > 0 ? runs : 1, argc > 3 ? argv[3] : NULL);
	} else if (strcmp(mode, "scene") == 0) {
		int frames = argc > 2 ? atoi(argv[2]) : 300;
		int width = argc > 4 ? atoi(argv[3]) : 256;
		int height = argc > 4 ? atoi(argv[4]) : 256;
		result = run_scene(frames > 0 ? frames : 1, width, height,
			argc > 5 ? argv[5] : NULL);
	} else if (strcmp(mode, "info") == 0) {
		const char* extensions = (const char*)glGetString(GL_EXTENSIONS);
		printf("GL_RENDERER %s\nGL_VERSION %s\nGL_EXTENSIONS %zu bytes\n",
			glGetString(GL_RENDERER), glGetString(GL_VERSION),
			extensions != NULL ? strlen(extensions) : 0);
	} else {
		fprintf(stderr, "usage: agxgl tri [runs [out.ppm]] | scene [frames "
			"[width height [out.ppm]]] | info\n");
		result = 1;
	}
	fini_egl();
	return result;
}
