// SPDX-License-Identifier: BSD-2-Clause
/* Independent BCS0 packet decoder for the host. No driver bitfield macros. */
#include <assert.h>
#include <string.h>
#include "blt.h"

static const struct i915_gt_info mtl = {.major = 12, .release = 71, .uc_index = 9};
enum { W = 3120, H = 2080, SRC = 12480, DST = 12544, N = 6370 };
static uint32_t src[H][SRC / 4], dst[H][DST / 4];
static struct i915_blt_batch batch;
static const struct i915_blt_surface input = {0x4000000, 6338, SRC, W, H};
static const struct i915_blt_surface output = {0x8000000, N, DST, W, H};

static void execute(void)
{
	assert(batch.sealed && batch.used <= 1024);
	const uint32_t *p = batch.words;
	const uint32_t *end = p + batch.used;
	while (end - p > 2) {
		if (*p == 0x5110000e) {
			assert(end - p >= 18 && p[1] == 0x02400fff && !p[2]);
			assert(p[3] == ((N << 16) | 1024) && p[4] == output.address);
			assert(!p[5] && p[6] == 0x80000000);
			for (unsigned i = 8; i < 16; i++)
				assert(!p[i]);
			for (unsigned y = 0; y < H; y++)
				for (unsigned x = 0; x < DST / 4; x++)
					dst[y][x] = p[7];
			p += 16;
		} else {
			assert(*p == 0x50800008 && end - p >= 12);
			assert(p[1] == (0x03000000 | DST) && p[7] == SRC);
			assert(p[4] == output.address && p[8] == input.address);
			assert(!p[5] && !p[9] && p[2] == p[6]);
			unsigned x = p[2] & 65535, y = p[2] >> 16;
			unsigned right = p[3] & 65535, bottom = p[3] >> 16;
			assert(x < right && right <= W && y < bottom && bottom <= H);
			for (; y < bottom; y++)
				memcpy(&dst[y][x], &src[y][x], (right - x) * 4);
			p += 10;
		}
	}
	assert(end - p == 2 && p[0] == 0x05000000 && !p[1]);
}

int main(void)
{
	struct i915_gt_info gt = mtl;
	gt.estimated = true;
	assert(!i915_blt_begin(&batch, &gt, input, output));
	assert(!i915_blt_begin(&batch, &mtl, input, input));
	struct i915_blt_surface bad = output;
	bad.pages--;
	assert(!i915_blt_begin(&batch, &mtl, input, bad));
	bad = output;
	bad.address = 0xfffff000;
	assert(!i915_blt_begin(&batch, &mtl, input, bad));
	assert(!i915_blt_clear(&batch, 1));
	assert(i915_blt_begin(&batch, &mtl, input, output));
	assert(!i915_blt_end(&batch));
	assert(!i915_blt_copy(&batch, (struct os_framebuffer_damage){W-1, 0, UINT32_MAX, 1}));
	assert(!batch.used && i915_blt_clear(&batch, 0xabcdef01));
	for (unsigned y = 0; y < H; y++)
		for (unsigned x = 0; x < W; x++)
			src[y][x] = y * W + x;
	assert(i915_blt_copy(&batch, (struct os_framebuffer_damage){1019, 1, W-1019, H-1}));
	assert(i915_blt_end(&batch) && batch.used == 28);
	assert(!i915_blt_end(&batch) && !i915_blt_clear(&batch, 42));
	execute();
	for (unsigned y = 0; y < H; y++)
		for (unsigned x = 0; x < DST / 4; x++)
			assert(dst[y][x] == (y && x >= 1019 && x < W ? src[y][x] : 0xabcdef01));

	assert(i915_blt_begin(&batch, &mtl, input, output));
	for (unsigned i = 0; i < 102; i++)
		assert(i915_blt_copy(&batch, (struct os_framebuffer_damage){0, 0, W, 1}));
	assert(!i915_blt_clear(&batch, 0) && batch.used == 1020);
	assert(i915_blt_end(&batch));
	execute();
	assert(!memcmp(src[0], dst[0], SRC));
	return 0;
}
