// SPDX-License-Identifier: BSD-2-Clause
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "kernel/errno.h"
#include "kernel/framebuffer_device.h"
#include "kernel/vmm.h"

static _Alignas(4096) uint32_t pages[3][1024];
static uint32_t output[2][1032];
static struct shm_object *view;
static unsigned pins, releases;

struct address_space *vmm_active_address_space(void) { return NULL; }
uint64_t vmm_hhdm_offset(void) { return (uintptr_t)pages; }
struct shm_object *vmm_shm_acquire(struct address_space *space, uint64_t base,
	uint64_t bytes)
{
	assert(!space && pins == releases);
	if (base != SHM_ARENA_START || bytes > 3 * SHM_PAGE_SIZE)
		return NULL;
	pins++;
	return view;
}

bool shm_object_release(struct shm_object *object)
{
	assert(object == view && pins == releases + 1);
	releases++;
	return true;
}

int main(void)
{
	view = calloc(1, sizeof(*view) + sizeof(uint64_t) * 3);
	assert(view);
	view->page_count = 3;
	view->pages[0] = 8192;
	view->pages[1] = 0;
	view->pages[2] = 4096;
	for (unsigned i = 0; i < 3072; i++)
		pages[(i / 1024 + 2) % 3][i % 1024] = i + 1;
	struct limine_framebuffer fb = {.address=output, .width=1029, .height=2,
	    .pitch=sizeof(output[0]), .bpp=32};
	struct os_framebuffer_present req = {.base=SHM_ARENA_START,
	    .pitch=1030 * 4, .count=2, .damage={{1023,0,6,1},{1,1,1028,1}}};
	assert(framebuffer_damage_valid(fb.width, fb.height, &req));
	assert(!framebuffer_damage_valid(fb.width, 0, &req));
	assert(!framebuffer_damage_valid(UINT64_MAX, fb.height, &req));
	assert(!framebuffer_damage_valid(fb.width, fb.height, NULL));
	req.damage[1].width++;
	assert(framebuffer_blit_shared(&fb, &req) == -EINVAL && !pins);
	req.damage[1].width--;
	req.flags = 1;
	assert(framebuffer_blit_shared(&fb, &req) == -EINVAL);
	req.flags = 0;
	req.pitch = UINT64_MAX - 3;
	assert(framebuffer_blit_shared(&fb, &req) == -EINVAL);
	req.pitch = 8192;
	assert(framebuffer_blit_shared(&fb, &req) == -EFAULT);
	req.pitch = 1030 * 4;
	req.base++;
	assert(framebuffer_blit_shared(&fb, &req) == -EFAULT);
	req.base--;
	assert(!pins && framebuffer_blit_shared(&fb, &req) == 0);
	assert(pins == 1 && releases == 1);
	for (unsigned x = 0; x < 1032; x++) {
		assert(output[0][x] == (x >= 1023 && x < 1029 ? x + 1 : 0));
		assert(output[1][x] == (x >= 1 && x < 1029 ? 1031 + x : 0));
	}
	req.damage[0] = (struct os_framebuffer_damage){0,0,1029,2};
	assert(framebuffer_blit_shared(&fb, &req) == -EINVAL);
	req.count = 1;
	assert(framebuffer_blit_shared(&fb, &req) == 0 && releases == 2);
	assert(output[0][0] == 1 && output[1][0] == 1031 && !output[1][1029]);
	free(view);
	return 0;
}
