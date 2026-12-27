#ifndef KERNEL_FRAMEBUFFER_DEVICE_H
#define KERNEL_FRAMEBUFFER_DEVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/framebuffer.h"
#include "limine.h"

bool framebuffer_device_init(const struct limine_framebuffer *framebuffer);
/* Called by the display owner during hardware initialization only. */
void framebuffer_device_set_refresh(uint32_t millihz);
bool framebuffer_device_info(struct os_framebuffer_info *info);
/* Kernel-only boot metadata. Limine framebuffer.address uses the HHDM;
 * this is a CPU physical aperture address, not a GPU VRAM address. */
bool framebuffer_device_boot_physical(uint64_t *base, uint64_t *size);
/* Read-only kernel sampling of the existing boot aperture, in DWORDs. */
bool framebuffer_device_boot_read(uint64_t offset, uint32_t *words, size_t count);
bool framebuffer_damage_valid(uint64_t width, uint64_t height,
	const struct os_framebuffer_present *request);
struct shm_object;
int framebuffer_blit_object(const struct limine_framebuffer *fb,
	const struct os_framebuffer_present *request, const struct shm_object *object);
int framebuffer_device_present_object(const struct os_framebuffer_present *request,
	const struct shm_object *object);
int framebuffer_blit_shared(const struct limine_framebuffer *fb,
	const struct os_framebuffer_present *request);
int framebuffer_device_present_shared(const struct os_framebuffer_present *request);
int framebuffer_device_present_rect(const struct os_framebuffer_rect *rect);

#endif
