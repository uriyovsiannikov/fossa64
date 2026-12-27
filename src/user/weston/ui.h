#ifndef OPENSILLICON_WESTON_UI_H
#define OPENSILLICON_WESTON_UI_H
#include "buffer.h"

void label(uint32_t *pixels, int width, int height, int x, int y,
	const char *text, uint32_t color);
typedef void (*click_handler)(struct wl_surface *, struct wl_seat *, uint32_t, int, int);
int pointer_init(struct wl_compositor *, struct wl_shm *, struct wl_seat *, click_handler);
#endif
