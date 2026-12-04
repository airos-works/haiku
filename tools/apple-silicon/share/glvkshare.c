/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * glvkshare: OpenGL ES (Mesa's asahi) and Vulkan (honeykrisp) on the same
 * image in one process (airos-works/haiku#290: GL_EXT_memory_object_fd,
 * GL_EXT_semaphore_fd against VK_KHR_external_memory_fd and
 * _semaphore_fd). Per round and tiling (OPTIMAL, LINEAR):
 *
 *   Vulkan  an exported image, many clears and then a pattern copied in,
 *           signaling an exported semaphore
 *   GL      imports the memory (glImportMemoryFdEXT, glTexStorageMem2DEXT
 *           with the same tiling) and the semaphore, waits for it, reads
 *           the image back through a framebuffer and checks the pattern;
 *           draws four quadrants of its own (scissored clears), signals a
 *           semaphore Vulkan exported and GL imported
 *   Vulkan  waits for that semaphore, copies the image out and checks the
 *           quadrants
 *
 * Also: GL's and Vulkan's device UUIDs are the same (GL_EXT_memory_object
 * says so to programs that check). The driver's counts are what they were
 * before at the end.
 *
 *   glvkshare [rounds]   (default 20)
 */


#include "vkshare_util.h"

#include <dlfcn.h>


// EGL and GL ES, declared here: the sysroot has their libraries only
typedef void* EGLDisplay;
typedef void* EGLConfig;
typedef void* EGLContext;
typedef void* EGLSurface;
typedef int32_t EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef intptr_t EGLAttrib;

#define EGL_NONE					0x3038
#define EGL_RENDERABLE_TYPE			0x3040
#define EGL_OPENGL_ES3_BIT			0x0040
#define EGL_SURFACE_TYPE			0x3033
#define EGL_CONTEXT_MAJOR_VERSION	0x3098
#define EGL_OPENGL_ES_API			0x30A0
#define EGL_PLATFORM_SURFACELESS_MESA	0x31DD

extern EGLDisplay eglGetDisplay(void*);
extern EGLDisplay eglGetPlatformDisplay(EGLenum, void*, const EGLAttrib*);
extern EGLBoolean eglInitialize(EGLDisplay, EGLint*, EGLint*);
extern EGLBoolean eglChooseConfig(EGLDisplay, const EGLint*, EGLConfig*,
	EGLint, EGLint*);
extern EGLBoolean eglBindAPI(EGLenum);
extern EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext,
	const EGLint*);
extern EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface,
	EGLContext);
extern EGLBoolean eglDestroyContext(EGLDisplay, EGLContext);
extern EGLBoolean eglTerminate(EGLDisplay);
extern EGLint eglGetError(void);
extern void* eglGetProcAddress(const char*);

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef uint64_t GLuint64;
typedef unsigned int GLbitfield;
typedef float GLfloat;

#define GL_NO_ERROR					0
#define GL_TEXTURE_2D				0x0DE1
#define GL_RGBA						0x1908
#define GL_RGBA8					0x8058
#define GL_UNSIGNED_BYTE			0x1401
#define GL_FRAMEBUFFER				0x8D40
#define GL_COLOR_ATTACHMENT0		0x8CE0
#define GL_FRAMEBUFFER_COMPLETE		0x8CD5
#define GL_COLOR_BUFFER_BIT			0x4000
#define GL_SCISSOR_TEST				0x0C11
#define GL_RENDERER					0x1F01
#define GL_EXTENSIONS				0x1F03
#define GL_TEXTURE_TILING_EXT		0x9580
#define GL_DEDICATED_MEMORY_OBJECT_EXT	0x9581
#define GL_OPTIMAL_TILING_EXT		0x9584
#define GL_LINEAR_TILING_EXT		0x9585
#define GL_HANDLE_TYPE_OPAQUE_FD_EXT	0x9586
#define GL_LAYOUT_GENERAL_EXT		0x958D
#define GL_LAYOUT_COLOR_ATTACHMENT_EXT	0x958E
#define GL_DEVICE_UUID_EXT			0x9597

extern const GLubyte* glGetString(GLenum);
extern GLenum glGetError(void);
extern void glGenTextures(GLsizei, GLuint*);
extern void glDeleteTextures(GLsizei, const GLuint*);
extern void glBindTexture(GLenum, GLuint);
extern void glTexParameteri(GLenum, GLenum, GLint);
extern void glGenFramebuffers(GLsizei, GLuint*);
extern void glDeleteFramebuffers(GLsizei, const GLuint*);
extern void glBindFramebuffer(GLenum, GLuint);
extern void glFramebufferTexture2D(GLenum, GLenum, GLenum, GLuint, GLint);
extern GLenum glCheckFramebufferStatus(GLenum);
extern void glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum,
	void*);
extern void glClearColor(GLfloat, GLfloat, GLfloat, GLfloat);
extern void glClear(GLbitfield);
extern void glEnable(GLenum);
extern void glDisable(GLenum);
extern void glScissor(GLint, GLint, GLsizei, GLsizei);
extern void glViewport(GLint, GLint, GLsizei, GLsizei);
extern void glFlush(void);
extern void glFinish(void);

static void (*CreateMemoryObjects)(GLsizei, GLuint*);
static void (*DeleteMemoryObjects)(GLsizei, const GLuint*);
static void (*MemoryObjectParameteriv)(GLuint, GLenum, const GLint*);
static void (*ImportMemoryFd)(GLuint, GLuint64, GLenum, GLint);
static void (*TexStorageMem2D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei,
	GLuint, GLuint64);
static void (*GenSemaphores)(GLsizei, GLuint*);
static void (*DeleteSemaphores)(GLsizei, const GLuint*);
static void (*ImportSemaphoreFd)(GLuint, GLenum, GLint);
static void (*WaitSemaphore)(GLuint, GLuint, const GLuint*, GLuint,
	const GLuint*, const GLenum*);
static void (*SignalSemaphore)(GLuint, GLuint, const GLuint*, GLuint,
	const GLuint*, const GLenum*);
static void (*GetUnsignedBytei_v)(GLenum, GLuint, GLubyte*);


static EGLDisplay sDisplay;
static EGLContext sContext;


static bool
gl_init(void)
{
	sDisplay = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, NULL,
		NULL);
	EGLint major, minor;
	if (sDisplay == NULL || !eglInitialize(sDisplay, &major, &minor)) {
		sDisplay = eglGetDisplay(NULL);
		if (sDisplay == NULL || !eglInitialize(sDisplay, &major, &minor)) {
			fprintf(stderr, "EGL: no display (%#x)\n", eglGetError());
			return false;
		}
	}
	static const EGLint kConfig[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_SURFACE_TYPE, 0, EGL_NONE };
	EGLConfig config;
	EGLint count = 0;
	if (!eglChooseConfig(sDisplay, kConfig, &config, 1, &count) || count < 1) {
		fprintf(stderr, "EGL: no config (%#x)\n", eglGetError());
		return false;
	}
	eglBindAPI(EGL_OPENGL_ES_API);
	static const EGLint kContext[] = { EGL_CONTEXT_MAJOR_VERSION, 3,
		EGL_NONE };
	sContext = eglCreateContext(sDisplay, config, NULL, kContext);
	if (sContext == NULL || !eglMakeCurrent(sDisplay, NULL, NULL, sContext)) {
		fprintf(stderr, "EGL: no context (%#x)\n", eglGetError());
		return false;
	}
	const char* extensions = (const char*)glGetString(GL_EXTENSIONS);
	printf("GL_RENDERER %s\n", glGetString(GL_RENDERER));
	if (extensions == NULL
		|| strstr(extensions, "GL_EXT_memory_object_fd") == NULL
		|| strstr(extensions, "GL_EXT_semaphore_fd") == NULL) {
		fprintf(stderr, "GL: no GL_EXT_memory_object_fd or "
			"GL_EXT_semaphore_fd\n");
		return false;
	}
#define LOAD(var, name) \
	*(void**)&var = eglGetProcAddress(name); \
	if (var == NULL) { \
		fprintf(stderr, "GL: no %s\n", name); \
		return false; \
	}
	LOAD(CreateMemoryObjects, "glCreateMemoryObjectsEXT");
	LOAD(DeleteMemoryObjects, "glDeleteMemoryObjectsEXT");
	LOAD(MemoryObjectParameteriv, "glMemoryObjectParameterivEXT");
	LOAD(ImportMemoryFd, "glImportMemoryFdEXT");
	LOAD(TexStorageMem2D, "glTexStorageMem2DEXT");
	LOAD(GenSemaphores, "glGenSemaphoresEXT");
	LOAD(DeleteSemaphores, "glDeleteSemaphoresEXT");
	LOAD(ImportSemaphoreFd, "glImportSemaphoreFdEXT");
	LOAD(WaitSemaphore, "glWaitSemaphoreEXT");
	LOAD(SignalSemaphore, "glSignalSemaphoreEXT");
	LOAD(GetUnsignedBytei_v, "glGetUnsignedBytei_vEXT");
#undef LOAD
	return true;
}


static void
gl_fini(void)
{
	eglMakeCurrent(sDisplay, NULL, NULL, NULL);
	eglDestroyContext(sDisplay, sContext);
	eglTerminate(sDisplay);
}


static const uint32_t kQuadrants[4] = { 0xff0000ffu, 0xff00ff00u,
	0xffff0000u, 0xff808080u };


static uint32_t
quadrant_of(uint32_t x, uint32_t y)
{
	return (y >= SHARE_HEIGHT / 2 ? 2 : 0) + (x >= SHARE_WIDTH / 2 ? 1 : 0);
}


static void
round_of(struct vk* vk, VkImageTiling tiling, uint32_t seed,
	struct host_buffer* buffer)
{
	const char* name = tiling == VK_IMAGE_TILING_OPTIMAL ? "optimal" : "linear";
	struct shared_image image;
	shared_image_create(vk, tiling,
		VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, DRM_FORMAT_MOD_NONE_VALUE,
		0, -1, 0, 0, &image);
	VkSemaphore vkDone = semaphore_create(vk,
		VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT);
	VkSemaphore glDone = semaphore_create(vk,
		VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT);

	// GL's objects first (the semaphores' signal operations come later)
	GLuint memory, texture, framebuffer, semaphores[2];
	CreateMemoryObjects(1, &memory);
	GLint dedicated = 1;
	MemoryObjectParameteriv(memory, GL_DEDICATED_MEMORY_OBJECT_EXT,
		&dedicated);
	ImportMemoryFd(memory, image.size, GL_HANDLE_TYPE_OPAQUE_FD_EXT,
		memory_fd(vk, image.memory,
			VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT));
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_TILING_EXT,
		tiling == VK_IMAGE_TILING_OPTIMAL ? GL_OPTIMAL_TILING_EXT
			: GL_LINEAR_TILING_EXT);
	TexStorageMem2D(GL_TEXTURE_2D, 1, GL_RGBA8, SHARE_WIDTH, SHARE_HEIGHT,
		memory, 0);
	CHECK(glGetError() == GL_NO_ERROR);
	GenSemaphores(2, semaphores);
	ImportSemaphoreFd(semaphores[0], GL_HANDLE_TYPE_OPAQUE_FD_EXT,
		semaphore_fd(vk, vkDone,
			VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT));
	ImportSemaphoreFd(semaphores[1], GL_HANDLE_TYPE_OPAQUE_FD_EXT,
		semaphore_fd(vk, glDone,
			VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT));
	CHECK(glGetError() == GL_NO_ERROR);

	// Vulkan writes the pattern
	fill_pattern(buffer->data, seed);
	VkCommandBuffer upload = commands_begin(vk);
	image_barrier(upload, image.image, VK_IMAGE_LAYOUT_UNDEFINED,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
		VK_QUEUE_FAMILY_IGNORED);
	record_upload(upload, image.image, buffer->buffer, 64);
	image_barrier(upload, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, vk->family,
		VK_QUEUE_FAMILY_EXTERNAL);
	submit(vk, upload, VK_NULL_HANDLE, vkDone, VK_NULL_HANDLE);

	// GL waits for it and reads it
	GLenum layout = GL_LAYOUT_COLOR_ATTACHMENT_EXT;
	WaitSemaphore(semaphores[0], 0, NULL, 1, &texture, &layout);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
		texture, 0);
	CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
	uint32_t* pixels = malloc(SHARE_WIDTH * SHARE_HEIGHT * 4);
	glReadPixels(0, 0, SHARE_WIDTH, SHARE_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE,
		pixels);
	uint32_t wrong = check_pattern(pixels, seed);
	if (wrong != 0)
		fprintf(stderr, "  %s: GL read %u pixels wrong\n", name, wrong);
	CHECK(wrong == 0);

	// GL draws its quadrants and signals
	glViewport(0, 0, SHARE_WIDTH, SHARE_HEIGHT);
	glEnable(GL_SCISSOR_TEST);
	for (uint32_t q = 0; q < 4; q++) {
		uint32_t c = kQuadrants[q];
		glScissor((q & 1) * SHARE_WIDTH / 2, (q >> 1) * SHARE_HEIGHT / 2,
			SHARE_WIDTH / 2, SHARE_HEIGHT / 2);
		glClearColor((c & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f,
			((c >> 16) & 0xff) / 255.0f, 1);
		glClear(GL_COLOR_BUFFER_BIT);
	}
	glDisable(GL_SCISSOR_TEST);
	layout = GL_LAYOUT_GENERAL_EXT;
	SignalSemaphore(semaphores[1], 0, NULL, 1, &texture, &layout);
	glFlush();
	CHECK(glGetError() == GL_NO_ERROR);

	// Vulkan waits for GL and reads what it drew
	memset(buffer->data, 0, buffer->size);
	VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VkFence fence;
	VK(vkCreateFence(vk->device, &fenceInfo, NULL, &fence));
	VkCommandBuffer download = commands_begin(vk);
	image_barrier(download, image.image, VK_IMAGE_LAYOUT_GENERAL,
		VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL,
		vk->family);
	record_download(download, image.image, buffer->buffer);
	submit(vk, download, glDone, VK_NULL_HANDLE, fence);
	VK(vkWaitForFences(vk->device, 1, &fence, VK_TRUE, UINT64_MAX));
	// GL's row 0 is the image's row 0 (no flip: a framebuffer of a texture)
	wrong = 0;
	const uint32_t* seen = buffer->data;
	for (uint32_t y = 0; y < SHARE_HEIGHT; y++) {
		for (uint32_t x = 0; x < SHARE_WIDTH; x++) {
			if (seen[y * SHARE_WIDTH + x] != kQuadrants[quadrant_of(x, y)])
				wrong++;
		}
	}
	if (wrong != 0) {
		fprintf(stderr, "  %s: Vulkan read %u pixels of GL's wrong (first "
			"%#x)\n", name, wrong, seen[0]);
	}
	CHECK(wrong == 0);

	glFinish();
	free(pixels);
	glDeleteFramebuffers(1, &framebuffer);
	glDeleteTextures(1, &texture);
	DeleteMemoryObjects(1, &memory);
	DeleteSemaphores(2, semaphores);
	VK(vkQueueWaitIdle(vk->queue));
	vkFreeCommandBuffers(vk->device, vk->pool, 1, &upload);
	vkFreeCommandBuffers(vk->device, vk->pool, 1, &download);
	vkDestroyFence(vk->device, fence, NULL);
	vkDestroySemaphore(vk->device, vkDone, NULL);
	vkDestroySemaphore(vk->device, glDone, NULL);
	shared_image_destroy(vk, &image);
}


int
main(int argc, char** argv)
{
	int rounds = argc > 1 ? atoi(argv[1]) : 20;
	struct driver_counts before = driver_counts();

	struct vk vk;
	if (!vk_init(&vk))
		return 2;
	if (!gl_init())
		return 2;

	uint8_t uuid[16] = { 0 };
	GetUnsignedBytei_v(GL_DEVICE_UUID_EXT, 0, uuid);
	CHECK(memcmp(uuid, vk.device_uuid, sizeof(uuid)) == 0);

	struct host_buffer buffer;
	host_buffer_create(&vk, SHARE_WIDTH * SHARE_HEIGHT * 4, &buffer);
	for (int r = 0; r < rounds && sFailures == 0; r++) {
		round_of(&vk, VK_IMAGE_TILING_OPTIMAL, r * 2 + 1, &buffer);
		round_of(&vk, VK_IMAGE_TILING_LINEAR, r * 2 + 2, &buffer);
	}
	host_buffer_destroy(&vk, &buffer);
	gl_fini();
	vk_fini(&vk);

	struct driver_counts after = driver_counts();
	CHECK(same_driver_counts(before, after));
	printf("glvkshare: %d rounds: %s\n", rounds,
		sFailures == 0 ? "all passed" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
