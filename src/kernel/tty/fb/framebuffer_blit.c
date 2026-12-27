// SPDX-License-Identifier: BSD-2-Clause
#include "kernel/errno.h"
#include "kernel/framebuffer_device.h"
#include "kernel/vmm.h"

#define MAX_BUFFER_BYTES (64ULL << 20)

/* Copy from a retained page list. Neither virtual address translations nor
 * the caller's mapping lock are needed while touching the display aperture. */
static void
copy_row(const struct shm_object *object, uint64_t hhdm, uint64_t offset,
	volatile uint8_t *dst, size_t remaining)
{
	while (remaining) {
		size_t within = offset % SHM_PAGE_SIZE;
		size_t bytes = SHM_PAGE_SIZE - within;
		if (bytes > remaining)
			bytes = remaining;
		const uint8_t *src = (const uint8_t *)(uintptr_t)
		    (hhdm + object->pages[offset / SHM_PAGE_SIZE] + within);
		size_t i = 0;
		if ((uintptr_t)dst & 4) {
			*(volatile uint32_t *)dst = *(const uint32_t *)src;
			i = 4;
		}
		for (; i + 8 <= bytes; i += 8) {
			uint64_t pair;
			__builtin_memcpy(&pair, src + i, sizeof(pair));
			*(volatile uint64_t *)(dst + i) = pair;
		}
		if (i < bytes)
			*(volatile uint32_t *)(dst + i) = *(const uint32_t *)(src + i);
		dst += bytes;
		offset += bytes;
		remaining -= bytes;
	}
}

bool
framebuffer_damage_valid(uint64_t width, uint64_t height,
	const struct os_framebuffer_present *req)
{
	if (!req || req->flags || !req->count || req->count > OS_FB_MAX_DAMAGE ||
	    !width || !height || (req->pitch & 3) || width > req->pitch / 4 ||
	    req->pitch > MAX_BUFFER_BYTES / height)
		return false;

	/* Bound work even for overlapping rectangles. The caller can always
	 * replace a larger damage list with one full-screen rectangle. */
	uint64_t budget = width * height;
	for (unsigned i = 0; i < req->count; i++) {
		const struct os_framebuffer_damage *r = &req->damage[i];
		uint64_t area = (uint64_t)r->width * r->height;
		if (!area || area > budget || r->x >= width || r->y >= height ||
		    r->width > width - r->x || r->height > height - r->y)
			return false;
		budget -= area;
	}
	return true;
}

static bool
valid_target(const struct limine_framebuffer *fb,
	const struct os_framebuffer_present *req)
{
	if (!fb || !fb->address || fb->bpp != 32 ||
	    !framebuffer_damage_valid(fb->width, fb->height, req) ||
	    ((uintptr_t)fb->address | fb->pitch) & 3 || fb->width > fb->pitch / 4 ||
	    fb->pitch > (UINTPTR_MAX - (uintptr_t)fb->address) / fb->height)
		return false;
	return true;
}

int
framebuffer_blit_shared(const struct limine_framebuffer *fb,
	const struct os_framebuffer_present *req)
{
	if (!valid_target(fb, req))
		return -EINVAL;
	struct shm_object *object = vmm_shm_acquire(vmm_active_address_space(),
	    req->base, req->pitch * fb->height);
	if (!object)
		return -EFAULT;
	int error = framebuffer_blit_object(fb, req, object);
	return shm_object_release(object) ? error : -EIO;
}

/* The caller retains the backing pages until the last store completes. */
int
framebuffer_blit_object(const struct limine_framebuffer *fb,
	const struct os_framebuffer_present *req, const struct shm_object *object)
{
	if (!valid_target(fb, req) || !object ||
	    object->page_count < (req->pitch * fb->height + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE)
		return -EINVAL;
	uint64_t hhdm = vmm_hhdm_offset();
	for (unsigned i = 0; i < req->count; i++) {
		const struct os_framebuffer_damage *r = &req->damage[i];
		for (uint64_t row = r->y; row < (uint64_t)r->y + r->height; row++) {
			uint64_t x = (uint64_t)r->x * 4;
			volatile uint8_t *dst = (uint8_t *)fb->address + row * fb->pitch + x;
			copy_row(object, hhdm, row * req->pitch + x, dst, (size_t)r->width * 4);
		}
	}
	__asm__ volatile ("sfence" ::: "memory");
	return 0;
}
