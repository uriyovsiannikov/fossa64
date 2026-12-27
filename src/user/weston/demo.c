/* Separate process using the Wayland wire protocol, including SCM_RIGHTS. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static int configured, frame_done;

static void ping(void *data, struct xdg_wm_base *base, uint32_t serial)
{
	xdg_wm_base_pong(base, serial);
}

static const struct xdg_wm_base_listener wm_events = { .ping = ping };

static void global(void *data, struct wl_registry *registry, uint32_t id,
		   const char *name, uint32_t version)
{
	if (!strcmp(name, "wl_compositor"))
		compositor = wl_registry_bind(registry, id, &wl_compositor_interface, 1);
	if (!strcmp(name, "wl_shm"))
		shm = wl_registry_bind(registry, id, &wl_shm_interface, 1);
	if (!strcmp(name, "xdg_wm_base")) {
		wm = wl_registry_bind(registry, id, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(wm, &wm_events, NULL);
	}
}

static void configure(void *data, struct xdg_surface *surface, uint32_t serial)
{
	xdg_surface_ack_configure(surface, serial);
	configured = 1;
}

static void done(void *data, struct wl_callback *callback, uint32_t time)
{
	wl_callback_destroy(callback);
	frame_done = 1;
}

static const struct wl_registry_listener registry_events = { .global = global };
static const struct xdg_surface_listener surface_events = { .configure = configure };
static const struct wl_callback_listener frame_events = { .done = done };

int demo_client(int check)
{
	struct wl_display *d = wl_display_connect("wayland-0");
	if (!d) {
		perror("demo: connect");
		return 1;
	}
	struct wl_registry *registry = wl_display_get_registry(d);
	wl_registry_add_listener(registry, &registry_events, NULL);
	if (wl_display_roundtrip(d) < 0 || !compositor || !wm || !shm) {
		fprintf(stderr, "demo: registry failed\n");
		return 1;
	}
	struct wl_surface *s = wl_compositor_create_surface(compositor);
	struct xdg_surface *xdg = xdg_wm_base_get_xdg_surface(wm, s);
	xdg_surface_add_listener(xdg, &surface_events, NULL);
	struct xdg_toplevel *top = xdg_surface_get_toplevel(xdg);
	xdg_toplevel_set_title(top, "OpenSillicon");
	wl_surface_commit(s);
	while (!configured)
		if (wl_display_dispatch(d) < 0)
			return 1;

	enum { width = 480, height = 300, stride = width * 4 };
	char name[] = "/tmp/weston-demo-XXXXXX";
	int fd = mkstemp(name);
	if (fd < 0)
		return 1;
	unlink(name);
	for (int y = 0; y < height; y++) {
		uint32_t row[width];
		for (int x = 0; x < width; x++) {
			int dx = x - width / 2, dy = y - height / 2;
			int r = dx * dx + dy * dy;
			row[x] = r < 3600 ? 0x28c4ac : r > 4900 && r < 5184 ?
				0xe7fff9 : 0x101c30 + (y / 10) * 0x010102;
		}
		if (write(fd, row, stride) != stride) {
			perror("demo: pixels");
			return 1;
		}
	}
	if (check && write(fd, "more", 4) != 4)
		return 1;
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, height * stride);
	close(fd);
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height,
		stride, WL_SHM_FORMAT_XRGB8888);
	wl_surface_attach(s, buffer, 0, 0);
	wl_surface_damage(s, 0, 0, width, height);
	wl_callback_add_listener(wl_surface_frame(s), &frame_events, NULL);
	wl_surface_commit(s);
	if (check)
		wl_shm_pool_resize(pool, height * stride + 4);
	wl_shm_pool_destroy(pool);
	while (!frame_done || !check)
		if (wl_display_dispatch(d) < 0)
			return 1;
	wl_display_disconnect(d);
	return 0;
}
