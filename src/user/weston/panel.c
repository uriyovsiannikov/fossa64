/* Private desktop-shell client. Only the socketpair created by Weston may
 * bind this protocol. Ordinary applications use the public xdg-shell. */
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <unistd.h>
#include "ui.h"
#include "weston-desktop-shell-client-protocol.h"

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_output *output;
static struct wl_seat *seat;
static struct weston_desktop_shell *shell;
static struct wl_surface *panel, *background;
static int ready;
static volatile sig_atomic_t quitting;
static pid_t windows[8];

static void stop(int sig)
{
	quitting = 1;
}

static void launch(struct wl_surface *surface, struct wl_seat *input,
	uint32_t serial, int x, int y)
{
	if (surface != panel || x < 196 || x >= 374)
		return;
	for (size_t i = 0; i < sizeof windows / sizeof windows[0]; i++) {
		if (windows[i] > 0 && waitpid(windows[i], NULL, WNOHANG) == 0)
			continue;
		windows[i] = fork();
		if (!windows[i]) {
			execl("/usr/bin/weston", "weston", "--client", (char *)NULL);
			_exit(127);
		}
		return;
	}
}

static void wallpaper(uint32_t *pixels, int w, int h)
{
	/* A dusk sky behind three ridgelines. Compute heights once per column. */
	for (int x = 0; x < w; x++) {
		double t = (double)x / w;
		int far = h * (.56 + .09 * sin(t*9) + .04 * cos(t*25));
		int mid = h * (.68 + .11 * cos(t*7) + .03 * sin(t*19));
		int near = h * (.86 + .07 * sin(t*8) - .11 * t);
		for (int y = 0; y < h; y++) {
			int dx = x - w*3/4, dy = y - h/3;
			int k = 100 * y / h;
			uint32_t sky = ((21 + k) << 16) | ((39 + 2*k) << 8) | (76 + k);
			pixels[y*w+x] = y > near ? 0x0b1c2c : y > mid ? 0x12374b :
				y > far ? 0x20556a : dx*dx + dy*dy < h*h/144 ? 0xffdaae : sky;
		}
	}
}

static void configure(void *data, struct weston_desktop_shell *desktop,
	uint32_t edges, struct wl_surface *surface, int32_t w, int32_t h)
{
	if (w <= 0 || h <= 0)
		return;
	struct surface_buffer image;
	if (surface == panel)
		h = 42;
	if (buffer_create(&image, shm, w, h, WL_SHM_FORMAT_XRGB8888, 0)) {
		perror("weston: panel buffer");
		exit(1);
	}
	if (surface == panel) {
		for (int i = 0; i < w*h; i++) {
			int x = i % w, y = i / w;
			image.pixels[i] = y == 41 ? 0x39506a :
				x >= 196 && x < 374 && y >= 5 && y < 37 ? 0x215064 : 0x0c1727;
		}
		label(image.pixels, w, h, 18, 10, "OpenSillicon", 0xf1f6fc);
		label(image.pixels, w, h, 213, 10, "+ New window", 0x86f4d6);
		if (w > 840)
			label(image.pixels, w, h, w - 415, 10, "Super+Tab  Switch     F12  Exit", 0xb9cde6);
	} else {
		wallpaper(image.pixels, w, h);
	}
	wl_surface_attach(surface, image.buffer, 0, 0);
	wl_surface_damage(surface, 0, 0, w, h);
	wl_surface_commit(surface);
	/* Single output with a fixed mode. Keep each wl_buffer until disconnect. */
	munmap(image.pixels, image.size);
	ready |= surface == panel ? 1 : 2;
}

static void unlock(void *data, struct weston_desktop_shell *desktop)
{
	weston_desktop_shell_unlock(desktop);
}

static void grab(void *data, struct weston_desktop_shell *desktop, uint32_t cursor)
{
}

static const struct weston_desktop_shell_listener events = {
	.configure = configure, .prepare_lock_surface = unlock, .grab_cursor = grab
};

static void global(void *data, struct wl_registry *registry, uint32_t id,
	const char *name, uint32_t version)
{
#define BIND(target, type) if (!strcmp(name, #type)) \
	target = wl_registry_bind(registry, id, &type##_interface, 1)
	BIND(compositor, wl_compositor);
	BIND(shm, wl_shm);
	BIND(output, wl_output);
	BIND(seat, wl_seat);
	BIND(shell, weston_desktop_shell);
#undef BIND
}

static const struct wl_registry_listener registry_events = { .global = global };

int panel_main(void)
{
	if (!getenv("WAYLAND_SOCKET"))
		return 1;
	struct wl_display *d = wl_display_connect(NULL);
	if (!d)
		return 1;
	struct wl_registry *registry = wl_display_get_registry(d);
	wl_registry_add_listener(registry, &registry_events, NULL);
	if (wl_display_roundtrip(d) < 0 || !shell || !compositor || !output || !shm ||
	    pointer_init(compositor, shm, seat, launch))
		return 1;
	struct sigaction action = { .sa_handler = stop };
	sigaction(SIGTERM, &action, NULL);
	weston_desktop_shell_add_listener(shell, &events, NULL);
	background = wl_compositor_create_surface(compositor);
	panel = wl_compositor_create_surface(compositor);
	weston_desktop_shell_set_grab_surface(shell, wl_compositor_create_surface(compositor));
	weston_desktop_shell_set_background(shell, output, background);
	weston_desktop_shell_set_panel(shell, output, panel);
	while (ready != 3)
		if (wl_display_dispatch(d) < 0)
			return 1;
	weston_desktop_shell_desktop_ready(shell);
	fprintf(stderr, "weston: desktop ready\n");
	while (!quitting && wl_display_dispatch(d) >= 0)
		;
	for (size_t i = 0; i < sizeof windows / sizeof windows[0]; i++) {
		if (windows[i] > 0 && waitpid(windows[i], NULL, WNOHANG) == 0) {
			kill(windows[i], SIGTERM);
			waitpid(windows[i], NULL, 0);
		}
	}
	return 0;
}
