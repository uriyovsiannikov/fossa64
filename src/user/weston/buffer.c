#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "buffer.h"

int buffer_create(struct surface_buffer *out, struct wl_shm *shm,
	int width, int height, uint32_t format, int test_resize)
{
	if (width < 1 || height < 1 || width > 8192 || height > 8192)
		return -1;
	size_t size = (size_t)width * height * 4;
	int fd = shm_open(SHM_ANON, O_RDWR, 0600);
	if (fd < 0)
		return -1;
	if (ftruncate(fd, size))
		goto fail;
	void *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (pixels == MAP_FAILED)
		goto fail;
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	if (!pool)
		goto unmap;
	struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, width, height,
		width * 4, format);
	if (test_resize && buf) {
		if (ftruncate(fd, size + 4096)) {
			wl_buffer_destroy(buf);
			buf = NULL;
		} else {
			wl_shm_pool_resize(pool, size + 4096);
		}
	}
	wl_shm_pool_destroy(pool);
	if (!buf)
		goto unmap;
	close(fd);
	*out = (struct surface_buffer){buf, pixels, size};
	return 0;
unmap:
	munmap(pixels, size);
fail:
	close(fd);
	return -1;
}

/* Once committed, the server's view keeps the frames alive. */
void buffer_release(struct surface_buffer *out)
{
	munmap(out->pixels, out->size);
	wl_buffer_destroy(out->buffer);
}
