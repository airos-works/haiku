/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * agxtri: one triangle, offscreen, with OpenGL ES 2 on Linux' asahi driver
 * (EGL without a window: EGL_MESA_platform_surfaceless). A 64x64 RGBA8
 * render buffer cleared to dark blue, a triangle with a red, a green and a
 * blue corner, read back with glReadPixels(): the pixels' FNV-1a hash and a
 * PPM. Under agxcap.so it gives the reference air/OS' driver replays.
 * Needs no headers but the C library's: the few EGL and GL entry points are
 * declared here.
 *
 *	gcc -O2 -o agxtri agxtri.c /usr/lib64/libEGL.so.1 /usr/lib64/libGLESv2.so.2
 *	ASAHI_MESA_DEBUG=nosoft,nocompress ./agxtri out.ppm
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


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
#define EGL_PBUFFER_BIT					0x0001
#define EGL_OPENGL_ES_API				0x30A0
#define EGL_CONTEXT_CLIENT_VERSION		0x3098
#define EGL_VENDOR						0x3053
#define EGL_EXTENSIONS					0x3055

extern EGLDisplay eglGetPlatformDisplay(EGLenum, void*, const EGLAttrib*);
extern EGLBoolean eglInitialize(EGLDisplay, EGLint*, EGLint*);
extern EGLBoolean eglChooseConfig(EGLDisplay, const EGLint*, EGLConfig*,
	EGLint, EGLint*);
extern EGLBoolean eglBindAPI(EGLenum);
extern EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext,
	const EGLint*);
extern EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface,
	EGLContext);
extern EGLint eglGetError(void);
extern EGLBoolean eglTerminate(EGLDisplay);

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef unsigned char GLubyte;
typedef char GLchar;

#define GL_FRAMEBUFFER			0x8D40
#define GL_RENDERBUFFER			0x8D41
#define GL_RGBA8				0x8058
#define GL_COLOR_ATTACHMENT0	0x8CE0
#define GL_FRAMEBUFFER_COMPLETE	0x8CD5
#define GL_VERTEX_SHADER		0x8B31
#define GL_FRAGMENT_SHADER		0x8B30
#define GL_COMPILE_STATUS		0x8B81
#define GL_LINK_STATUS			0x8B82
#define GL_COLOR_BUFFER_BIT		0x4000
#define GL_FLOAT				0x1406
#define GL_FALSE				0
#define GL_TRIANGLES			0x0004
#define GL_RGBA					0x1908
#define GL_UNSIGNED_BYTE		0x1401
#define GL_RENDERER				0x1F01
#define GL_VERSION				0x1F02

extern void glGenFramebuffers(GLsizei, GLuint*);
extern void glBindFramebuffer(GLenum, GLuint);
extern void glGenRenderbuffers(GLsizei, GLuint*);
extern void glBindRenderbuffer(GLenum, GLuint);
extern void glRenderbufferStorage(GLenum, GLenum, GLsizei, GLsizei);
extern void glFramebufferRenderbuffer(GLenum, GLenum, GLenum, GLuint);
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
extern void glViewport(GLint, GLint, GLsizei, GLsizei);
extern void glClearColor(GLfloat, GLfloat, GLfloat, GLfloat);
extern void glClear(GLuint);
extern void glVertexAttribPointer(GLuint, GLint, GLenum, unsigned char,
	GLsizei, const void*);
extern void glEnableVertexAttribArray(GLuint);
extern void glDrawArrays(GLenum, GLint, GLsizei);
extern void glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum,
	void*);
extern void glFinish(void);
extern const GLubyte* glGetString(GLenum);


#define WIDTH	64
#define HEIGHT	64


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


int
main(int argc, char** argv)
{
	EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA,
		NULL, NULL);
	EGLint major, minor;
	if (display == NULL || !eglInitialize(display, &major, &minor)) {
		fprintf(stderr, "EGL: no display (%#x)\n", eglGetError());
		return 1;
	}
	static const EGLint kConfig[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_SURFACE_TYPE, 0, EGL_NONE };
	EGLConfig config;
	EGLint count = 0;
	if (!eglChooseConfig(display, kConfig, &config, 1, &count) || count < 1) {
		fprintf(stderr, "EGL: no config (%#x)\n", eglGetError());
		return 1;
	}
	eglBindAPI(EGL_OPENGL_ES_API);
	static const EGLint kContext[] = { EGL_CONTEXT_CLIENT_VERSION, 2,
		EGL_NONE };
	EGLContext context = eglCreateContext(display, config, NULL, kContext);
	if (context == NULL || !eglMakeCurrent(display, NULL, NULL, context)) {
		fprintf(stderr, "EGL: no context (%#x)\n", eglGetError());
		return 1;
	}
	fprintf(stderr, "GL_RENDERER %s, GL_VERSION %s\n",
		glGetString(GL_RENDERER), glGetString(GL_VERSION));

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

	GLuint program = glCreateProgram();
	glAttachShader(program, compile(GL_VERTEX_SHADER, kVertex));
	glAttachShader(program, compile(GL_FRAGMENT_SHADER, kFragment));
	glBindAttribLocation(program, 0, "position");
	glBindAttribLocation(program, 1, "color");
	glLinkProgram(program);
	GLint linked = 0;
	glGetProgramiv(program, GL_LINK_STATUS, &linked);
	if (!linked) {
		fprintf(stderr, "link failed\n");
		return 1;
	}
	glUseProgram(program);

	static const GLfloat kPositions[] = { -0.8f, -0.8f, 0.8f, -0.8f,
		0.0f, 0.8f };
	static const GLfloat kColors[] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kPositions);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 0, kColors);
	glEnableVertexAttribArray(1);

	glViewport(0, 0, WIDTH, HEIGHT);
	glClearColor(0.0f, 0.0f, 0.25f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glFinish();

	static uint8_t pixels[WIDTH * HEIGHT * 4];
	glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);

	uint32_t hash = 0x811c9dc5;
	uint32_t covered = 0;
	for (size_t i = 0; i < sizeof(pixels); i++) {
		hash ^= pixels[i];
		hash *= 0x01000193;
	}
	for (size_t i = 0; i < WIDTH * HEIGHT; i++) {
		if (pixels[i * 4] != 0 || pixels[i * 4 + 1] != 0
			|| pixels[i * 4 + 2] != 0x40)
			covered++;
	}
	printf("pixels: %dx%d RGBA8, FNV-1a %08x, %u of %u not the clear colour; "
		"centre %02x%02x%02x%02x\n", WIDTH, HEIGHT, hash, covered,
		WIDTH * HEIGHT, pixels[(32 * WIDTH + 32) * 4],
		pixels[(32 * WIDTH + 32) * 4 + 1], pixels[(32 * WIDTH + 32) * 4 + 2],
		pixels[(32 * WIDTH + 32) * 4 + 3]);

	if (argc > 1) {
		FILE* file = fopen(argv[1], "wb");
		if (file != NULL) {
			fprintf(file, "P6\n%d %d\n255\n", WIDTH, HEIGHT);
			// GL's rows go up: write them top first
			for (int y = HEIGHT - 1; y >= 0; y--) {
				for (int x = 0; x < WIDTH; x++)
					fwrite(&pixels[(y * WIDTH + x) * 4], 1, 3, file);
			}
			fclose(file);
		}
	}
	eglTerminate(display);
	return 0;
}
