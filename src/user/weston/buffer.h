#ifndef OPENSILLICON_WESTON_BUFFER_H
#define OPENSILLICON_WESTON_BUFFER_H
#include <wayland-client.h>

struct surface_buffer {
	struct wl_buffer *buffer;
	uint32_t *pixels;
	size_t size;
};

int buffer_create(struct surface_buffer *out, struct wl_shm *shm,
	int width, int height, uint32_t format, int test_resize);
void buffer_release(struct surface_buffer *out);
#endif
