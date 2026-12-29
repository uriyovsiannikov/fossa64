#include "ui.h"
#include "font.h"
#include <linux/input.h>

static struct wl_surface *cursor, *focus;
static struct wl_seat *seat;
static int x, y;
static click_handler clicked;

void label(uint32_t *pixels, int width, int height, int x, int y,
	const char *text, uint32_t color)
{
	for (; *text && x + 12 <= width; text++, x += 12) {
		unsigned char c = *text;
		if (c > 127 || x < 0 || y < 0 || y + 22 > height)
			continue;
		for (int row = 0; row < 22; row++)
			for (int col = 0; col < 12; col++) {
				uint32_t *pixel = &pixels[(y + row) * width + x + col];
				*pixel = font_pixel(maple_mono12x22[c][row], col, color, *pixel);
			}
	}
}

static void motion(void *data, struct wl_pointer *pointer, uint32_t time,
	wl_fixed_t sx, wl_fixed_t sy)
{
	x = wl_fixed_to_int(sx);
	y = wl_fixed_to_int(sy);
}

static void enter(void *data, struct wl_pointer *pointer, uint32_t serial,
	struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy)
{
	focus = surface;
	motion(data, pointer, 0, sx, sy);
	wl_pointer_set_cursor(pointer, serial, cursor, 1, 1);
}

static void leave(void *data, struct wl_pointer *pointer, uint32_t serial,
	struct wl_surface *surface)
{
	focus = NULL;
}

static void button(void *data, struct wl_pointer *pointer, uint32_t serial,
	uint32_t time, uint32_t code, uint32_t state)
{
	if (focus && code == BTN_LEFT && state == WL_POINTER_BUTTON_STATE_PRESSED)
		clicked(focus, seat, serial, x, y);
}

static void axis(void *data, struct wl_pointer *pointer, uint32_t time,
	uint32_t axis, wl_fixed_t value)
{
}

static const struct wl_pointer_listener events = {
	.enter = enter, .leave = leave, .motion = motion, .button = button, .axis = axis
};

int pointer_init(struct wl_compositor *compositor, struct wl_shm *shm,
	struct wl_seat *input, click_handler click)
{
	struct surface_buffer arrow;
	if (!input || buffer_create(&arrow, shm, 18, 24, WL_SHM_FORMAT_ARGB8888, 0))
		return -1;
	seat = input;
	clicked = click;
	cursor = wl_compositor_create_surface(compositor);
	for (int j = 0; j < 20; j++) {
		for (int i = 0; i <= j * 3 / 4; i++) {
			if (j > 14 && i > 19 - j)
				continue;
			arrow.pixels[j * 18 + i] = !i || i == j * 3 / 4 ||
			    (j >= 14 && i >= 19 - j) ? 0xff101728 : 0xffffffff;
		}
	}
	wl_surface_attach(cursor, arrow.buffer, 0, 0);
	wl_surface_damage(cursor, 0, 0, 18, 24);
	wl_surface_commit(cursor);
	return wl_pointer_add_listener(wl_seat_get_pointer(seat), &events, NULL);
}
