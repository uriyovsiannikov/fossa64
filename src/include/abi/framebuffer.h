#ifndef ABI_FRAMEBUFFER_H
#define ABI_FRAMEBUFFER_H

#include <stdint.h>

struct os_framebuffer_info {
	uint64_t width;
	uint64_t height;
	uint64_t pitch;
	uint64_t size;
	uint16_t bits_per_pixel;
	uint8_t red_mask_size;
	uint8_t red_mask_shift;
	uint8_t green_mask_size;
	uint8_t green_mask_shift;
	uint8_t blue_mask_size;
	uint8_t blue_mask_shift;
	uint8_t reserved[2];
	/* Verified nominal rate of the boot scanout. Zero if unknown.
	 * Occupies the last four previously reserved bytes of this ABI. */
	uint32_t refresh_millihz;
};

struct os_framebuffer_rect {
	uint64_t source;
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
	/* Bytes between source rows; at least width * sizeof(uint32_t).
	 * source addresses the first pixel of this rectangle. */
	uint64_t source_pitch;
};

/* OS_TIOCPRESENT uses the current 32-bit framebuffer pixel format.
 * base is the start of a shared mapping, pitch is in bytes. Coordinates
 * are identical in the source and destination. Keep the pixels stable
 * until ioctl returns. No framebuffer or MMIO mapping is exported. */
#define OS_FB_MAX_DAMAGE 64U
struct os_framebuffer_damage {
	uint32_t x, y, width, height;
};

struct os_framebuffer_present {
	uint64_t base;
	uint64_t pitch;
	uint32_t count;
	uint32_t flags; /* must be zero */
	struct os_framebuffer_damage damage[OS_FB_MAX_DAMAGE];
};

#endif
