/*
 * wltest: an in-process Wayland client for the wayland-server changes of
 * airos-works/haiku#289 and #291, without a GPU.
 *
 *   wltest exit [frames]     a window, some frames, then exit() at once with
 *                            its destroy requests still queued (#291)
 *   wltest area [frames]     frames from an area pool (haiku_shm_area_v1)
 *   wltest direct [frames] [cover]
 *                            frames from an area pool, each also asked for a
 *                            place in the screen (haiku_wl_direct_api), a
 *                            "GPU copy" of 0.5 ms pretended; with "cover" a
 *                            native window is put over half of it a while
 *
 * Prints one line per event worth checking; exit status 0 when all went as
 * expected.
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <Application.h>
#include <OS.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
#include "haiku-shm-area-v1-client-protocol.h"
#include "haiku_wl_direct.h"

static const int kWidth = 320, kHeight = 240, kStride = kWidth * 4;
static struct wl_display *sDisplay;

// registered before the connection: runs after the server's own exit hook
static void roundtrip_at_exit()
{
	bigtime_t start = system_time();
	int result = wl_display_roundtrip(sDisplay);
	printf("roundtrip at exit: %d after %" B_PRIdBIGTIME " us\n", result, system_time() - start);
	fflush(stdout);
}

static struct wl_compositor *sCompositor;
static struct wl_shm *sShm;
static struct xdg_wm_base *sWmBase;
static struct haiku_shm_area_v1 *sAreaShm;
static bool sConfigured;
static bool sFrameDone;

static void global(void *, struct wl_registry *registry, uint32_t name,
	const char *interface, uint32_t version)
{
	if (strcmp(interface, wl_compositor_interface.name) == 0)
		sCompositor = (struct wl_compositor *)wl_registry_bind(registry, name, &wl_compositor_interface, 4);
	else if (strcmp(interface, wl_shm_interface.name) == 0)
		sShm = (struct wl_shm *)wl_registry_bind(registry, name, &wl_shm_interface, 1);
	else if (strcmp(interface, xdg_wm_base_interface.name) == 0)
		sWmBase = (struct xdg_wm_base *)wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
	else if (strcmp(interface, haiku_shm_area_v1_interface.name) == 0)
		sAreaShm = (struct haiku_shm_area_v1 *)wl_registry_bind(registry, name, &haiku_shm_area_v1_interface, 1);
}
static void global_remove(void *, struct wl_registry *, uint32_t) {}
static const struct wl_registry_listener sRegistryListener = {global, global_remove};

static void wm_ping(void *, struct xdg_wm_base *base, uint32_t serial) {xdg_wm_base_pong(base, serial);}
static const struct xdg_wm_base_listener sWmListener = {wm_ping};

static void surface_configure(void *, struct xdg_surface *surface, uint32_t serial)
{
	xdg_surface_ack_configure(surface, serial);
	sConfigured = true;
}
static const struct xdg_surface_listener sXdgSurfaceListener = {surface_configure};

static void toplevel_configure(void *, struct xdg_toplevel *, int32_t, int32_t, struct wl_array *) {}
static void toplevel_close(void *, struct xdg_toplevel *) {}
static const struct xdg_toplevel_listener sToplevelListener = {toplevel_configure, toplevel_close};

static void frame_done(void *, struct wl_callback *callback, uint32_t)
{
	wl_callback_destroy(callback);
	sFrameDone = true;
}
static const struct wl_callback_listener sFrameListener = {frame_done};


// Dispatches until *flag (the in-process client library does not wait)
static bool wait_for(struct wl_display *display, bool *flag, bigtime_t timeout)
{
	bigtime_t end = system_time() + timeout;
	while (!*flag) {
		wl_display_flush(display);
		if (wl_display_dispatch_pending(display) < 0)
			return false;
		if (*flag)
			break;
		if (system_time() > end)
			return false;
		snooze(1000);
		wl_display_roundtrip(display);
	}
	return true;
}


int main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "area";
	int frames = argc > 2 ? atoi(argv[2]) : 60;
	bool cover = argc > 3 && strcmp(argv[3], "cover") == 0;
	bool useArea = strcmp(mode, "exit") != 0;

	if (argc > 3 && strcmp(argv[3], "rt") == 0)
		atexit(roundtrip_at_exit);
	struct wl_display *display = wl_display_connect(NULL);
	sDisplay = display;
	if (display == NULL) {
		printf("FAIL no display\n");
		return 1;
	}
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &sRegistryListener, NULL);
	wl_display_roundtrip(display);
	if (sCompositor == NULL || sShm == NULL || sWmBase == NULL) {
		printf("FAIL globals missing\n");
		return 1;
	}
	printf("haiku_shm_area_v1: %s\n", sAreaShm != NULL ? "yes" : "no");
	if (useArea && sAreaShm == NULL)
		return 1;
	xdg_wm_base_add_listener(sWmBase, &sWmListener, NULL);

	struct wl_surface *surface = wl_compositor_create_surface(sCompositor);
	struct xdg_surface *xdgSurface = xdg_wm_base_get_xdg_surface(sWmBase, surface);
	xdg_surface_add_listener(xdgSurface, &sXdgSurfaceListener, NULL);
	struct xdg_toplevel *toplevel = xdg_surface_get_toplevel(xdgSurface);
	xdg_toplevel_add_listener(toplevel, &sToplevelListener, NULL);
	xdg_toplevel_set_title(toplevel, "wltest");
	wl_surface_commit(surface);
	if (!wait_for(display, &sConfigured, 2000000)) {
		printf("FAIL no configure\n");
		return 1;
	}

	// two buffers
	const size_t size = (size_t)kStride * kHeight * 2;
	uint8_t *pixels = NULL;
	struct wl_shm_pool *pool;
	area_id area = -1;
	if (useArea) {
		area = create_area("wltest frames", (void **)&pixels, B_ANY_ADDRESS,
			(size + B_PAGE_SIZE - 1) & ~(B_PAGE_SIZE - 1), B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
		if (area < 0) {
			printf("FAIL create_area\n");
			return 1;
		}
		pool = haiku_shm_area_v1_create_pool(sAreaShm, area, 0, (int32_t)size);
	} else {
		char path[] = "/tmp/wltest-XXXXXX";
		int fd = mkstemp(path);
		unlink(path);
		ftruncate(fd, size);
		pixels = (uint8_t *)mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		pool = wl_shm_create_pool(sShm, fd, (int32_t)size);
		close(fd);
	}
	struct wl_buffer *buffers[2];
	for (int i = 0; i < 2; i++)
		buffers[i] = wl_shm_pool_create_buffer(pool, i * kStride * kHeight, kWidth, kHeight, kStride, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	if (useArea) {
		// the server has its own clone: ours may go
		wl_display_roundtrip(display);
	}

	const struct haiku_wl_direct_api *api = NULL;
	void *handle = NULL;
	if (strcmp(mode, "direct") == 0) {
		void *server = dlopen("wayland-server-inproc.so", RTLD_LAZY);
		const struct haiku_wl_direct_api *(*get)(void) = server != NULL
			? (const struct haiku_wl_direct_api *(*)(void))dlsym(server, "haiku_wl_direct_api") : NULL;
		api = get != NULL ? get() : NULL;
		printf("direct api: %s\n", api != NULL ? "yes" : "no");
		if (api == NULL)
			return 1;
	}

	BWindow *coverWindow = NULL;
	int direct = 0, notDirect = 0, failures = 0;
	uint32_t lastCount = 0;
	int32_t lastOrigin[2] = {-1, -1};
	for (int frame = 0; frame < frames; frame++) {
		int index = frame % 2;
		uint32_t color = 0xff000000 | ((frame * 37) & 0xff) << 16 | ((frame * 11) & 0xff) << 8 | 0x40;
		uint32_t *p = (uint32_t *)(pixels + index * kStride * kHeight);
		for (int i = 0; i < kWidth * kHeight; i++)
			p[i] = color;

		if (api != NULL) {
			if (handle == NULL)
				handle = api->attach(display, wl_proxy_get_id((struct wl_proxy *)surface), 0);
			struct haiku_wl_direct_target target;
			if (handle != NULL && api->target(handle, kWidth, kHeight, &target)) {
				direct++;
				if (target.rect_count != lastCount || target.origin_x != lastOrigin[0] || target.origin_y != lastOrigin[1]) {
					printf("frame %d: into the screen at %d,%d, %ux%u, %u rects:", frame,
						target.origin_x, target.origin_y, target.dest_width, target.dest_height, target.rect_count);
					for (uint32_t r = 0; r < target.rect_count; r++)
						printf(" [%d,%d-%d,%d]", target.rects[r * 4], target.rects[r * 4 + 1], target.rects[r * 4 + 2], target.rects[r * 4 + 3]);
					printf("\n");
					lastCount = target.rect_count;
					lastOrigin[0] = target.origin_x;
					lastOrigin[1] = target.origin_y;
				}
				if (target.dest_width < (uint32_t)kWidth || target.dest_height < (uint32_t)kHeight) {
					printf("FAIL frame %d: destination smaller than the frame\n", frame);
					failures++;
				}
				api->presented(handle, HAIKU_WL_DIRECT_PRESENTED_ASYNC);
				// "the GPU's copy"
				snooze(500);
				api->completed(handle);
			} else {
				notDirect++;
			}
		}

		wl_surface_attach(surface, buffers[index], 0, 0);
		wl_surface_damage_buffer(surface, 0, 0, kWidth, kHeight);
		sFrameDone = false;
		struct wl_callback *callback = wl_surface_frame(surface);
		wl_callback_add_listener(callback, &sFrameListener, NULL);
		wl_surface_commit(surface);
		if (!wait_for(display, &sFrameDone, 1000000)) {
			printf("FAIL frame %d: no frame callback\n", frame);
			failures++;
		}

		if (cover && frame == frames / 3 && coverWindow == NULL && be_app != NULL) {
			BScreen screen;
			BRect where(lastOrigin[0] + kWidth / 2, lastOrigin[1] - 20, lastOrigin[0] + kWidth / 2 + 200, lastOrigin[1] + 100);
			coverWindow = new BWindow(where, "cover", B_TITLED_WINDOW, B_NOT_ZOOMABLE);
			coverWindow->Show();
			snooze(300000);
			printf("frame %d: cover window at %g,%g-%g,%g\n", frame, where.left, where.top, where.right, where.bottom);
		}
		if (cover && frame == 2 * frames / 3 && coverWindow != NULL) {
			coverWindow->Lock();
			coverWindow->Quit();
			coverWindow = NULL;
			snooze(300000);
			printf("frame %d: cover window gone\n", frame);
		}
	}
	if (api != NULL)
		printf("direct: %d frames into the screen, %d not\n", direct, notDirect);

	if (strcmp(mode, "exit") == 0) {
		// the requests that take the window down are queued, not dispatched,
		// when the team starts exiting (vkcube's end)
		xdg_toplevel_destroy(toplevel);
		xdg_surface_destroy(xdgSurface);
		wl_surface_destroy(surface);
		wl_display_flush(display);
		if (argc > 3 && strcmp(argv[3], "dc") == 0)
			wl_display_disconnect(display);
		printf("exit\n");
		fflush(stdout);
		exit(0);
	}

	if (handle != NULL)
		api->detach(handle);
	xdg_toplevel_destroy(toplevel);
	xdg_surface_destroy(xdgSurface);
	wl_surface_destroy(surface);
	for (int i = 0; i < 2; i++)
		wl_buffer_destroy(buffers[i]);
	wl_display_roundtrip(display);
	wl_display_disconnect(display);
	if (area >= 0)
		delete_area(area);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
