/* Separate process using the Wayland wire protocol, including SCM_RIGHTS. */
#include <stdio.h>
#include "ui.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *input;
static struct xdg_toplevel *top;
static struct wl_surface *window;
static struct surface_buffer image;
static int configured, frame_done, closing, maximized;
static int width = 260, height = 260;

static void click(struct wl_surface *surface, struct wl_seat *seat,
	uint32_t serial, int x, int y)
{
	if (surface != window)
		return;
	if (y < 34) {
		if (x > width - 36)
			closing = 1;
		else if (x > width - 74) {
			if (maximized)
				xdg_toplevel_unset_maximized(top);
			else
				xdg_toplevel_set_maximized(top);
		} else {
			xdg_toplevel_move(top, seat, serial);
		}
	} else if (x >= width - 22 && y >= height - 22) {
		xdg_toplevel_resize(top, seat, serial, XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT);
	}
}

static void resize(void *data, struct xdg_toplevel *t, int32_t w, int32_t h,
	struct wl_array *states)
{
	uint32_t *state;
	maximized = 0;
	wl_array_for_each(state, states)
		if (*state == XDG_TOPLEVEL_STATE_MAXIMIZED)
			maximized = 1;
	if (w > 0 && h > 0) {
		width = w < 260 ? 260 : w;
		height = h < 180 ? 180 : h;
	}
}

static void close_window(void *data, struct xdg_toplevel *t)
{
	closing = 1;
}

static const struct xdg_toplevel_listener window_events = {
	.configure = resize, .close = close_window
};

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
	if (!strcmp(name, "wl_seat"))
		input = wl_registry_bind(registry, id, &wl_seat_interface, 1);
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

static int draw(struct wl_display *d, int check)
{
	struct surface_buffer next;
	if (buffer_create(&next, shm, width, height, WL_SHM_FORMAT_XRGB8888, check)) {
		perror("demo: shared memory");
		return 1;
	}
	/* Force the server to import the fd before writing any pixels. */
	if (check && wl_display_roundtrip(d) < 0)
		return 1;
	/* Barycentric RGB interpolation in a software-rendered wl_shm buffer. */
	int half = (width < height ? width : height) / 4;
	for (int y = 0; y < height; y++) {
		uint32_t *row = next.pixels + y * width;
		double t = (double)(y - height / 2 + half) / (2 * half);
		for (int x = 0; x < width; x++) {
			double dx = (double)(x - width / 2) / half;
			double red = 0.5 * t - 0.8660254 * dx;
			double green = t - red;
			row[x] = 0x001121;
			if (red >= 0 && green >= 0 && t <= 1)
				row[x] = ((uint32_t)(255 * red) << 16) |
					((uint32_t)(255 * green) << 8) |
					(uint32_t)(255 * (1 - t));
		}
	}
	for (int i = 0; i < width * 34; i++)
		next.pixels[i] = 0x172637;
	label(next.pixels, width, height, 14, 6, "Wayland demo", 0xf1f6fc);
	label(next.pixels, width, height, width - 60, 6, maximized ? "-" : "+", 0x86f4d6);
	label(next.pixels, width, height, width - 24, 6, "x", 0xffb899);
	for (int j = 5; j < 20; j += 5)
		for (int i = 0; i < j; i++)
			next.pixels[(height - 3 - i) * width + width - 3 - j + i] = 0xb9cde6;
	wl_surface_attach(window, next.buffer, 0, 0);
	wl_surface_damage(window, 0, 0, width, height);
	wl_callback_add_listener(wl_surface_frame(window), &frame_events, NULL);
	wl_surface_commit(window);
	if (image.buffer)
		buffer_release(&image);
	image = next;
	return 0;
}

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
	window = wl_compositor_create_surface(compositor);
	struct xdg_surface *xdg = xdg_wm_base_get_xdg_surface(wm, window);
	xdg_surface_add_listener(xdg, &surface_events, NULL);
	top = xdg_surface_get_toplevel(xdg);
	xdg_toplevel_add_listener(top, &window_events, NULL);
	xdg_toplevel_set_title(top, "OpenSillicon");
	wl_surface_commit(window);
	while (!configured)
		if (wl_display_dispatch(d) < 0)
			return 1;

	if (pointer_init(compositor, shm, input, click))
		return 1;
	do {
		if (configured) {
			configured = 0;
			if (draw(d, check))
				return 1;
		}
		if (wl_display_dispatch(d) < 0)
			return 1;
	} while (!closing && !(check && frame_done));
	buffer_release(&image);
	wl_display_disconnect(d);
	return 0;
}
