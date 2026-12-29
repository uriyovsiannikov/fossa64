// SPDX-License-Identifier: BSD-2-Clause
/* Independent BCS0 packet decoder for the host. No driver bitfield macros. */
#include <assert.h>
#include <string.h>
#include "blt.h"
#include "guc_ct.h"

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
			assert(end - p >= 18 && p[4] == output.address);
			assert(!p[5] && p[6] == 0x80000000);
			for (unsigned i = 8; i < 16; i++)
				assert(!p[i]);
			unsigned pitch = (p[1] & 0x1fffff) + 1;
			assert((p[1] & 0xffe00000) == 0x02400000);
			unsigned x = p[2] & 65535, y = p[2] >> 16;
			unsigned right = p[3] & 65535, bottom = p[3] >> 16;
			if (pitch == 4096)
				assert(!p[2] && bottom == N && right == 1024);
			else
				assert(pitch == DST && x < right && right <= W && y < bottom && bottom <= H);
			for (; y < bottom; y++)
				for (unsigned col = x; col < right; col++)
					dst[(y * pitch / 4 + col) / (DST / 4)][(y * pitch / 4 + col) % (DST / 4)] = p[7];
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

static void test_ct_write(void)
{
	uint32_t ring[1024] = {0}, tail = 1023;
	const uint32_t msg[] = {0x40, 0x1234};
	assert(!i915_ct_write(ring, 2, &tail, 1, msg, 2, false));
	assert(!i915_ct_write(ring, 3, &tail, 1, msg, 256, false));
	assert(!i915_ct_write(ring, 1024, &tail, 1, msg, 2, false));
	assert(!i915_ct_write(ring, 3, &tail, 0, msg, 2, false));
	assert(!i915_ct_write(ring, 3, &tail, 1, (uint32_t[]){0xf0000000}, 1, false));
	assert(tail == 1023 && !ring[1023] && !ring[0] && !ring[1]);
	assert(i915_ct_write(ring, 3, &tail, 0xffff, msg, 2, true));
	assert(tail == 2 && ring[1023] == 0xffff0002 && ring[0] == 0x20000040 &&
	    ring[1] == 0x1234 && !ring[2]);
}

static void test_registration(void)
{
	uint32_t ring[1024] = {0}, tail = 1018;
	const uint32_t base = 0x02000000;
	assert(!i915_bcs_registration(ring, 7, &tail, 2, 42, base));
	assert(!i915_bcs_registration(ring, 8, &tail, 2, 0xffff, base));
	assert(!i915_bcs_registration(ring, 8, &tail, 2, 42, base + 1));
	assert(!i915_bcs_registration(ring, 8, &tail, 2, 42, 0x1000));
	assert(!i915_bcs_registration(ring, 8, &tail, 2, 42, 0xfedfb000));
	assert(tail == 1018 && !ring[1018]);
	assert(i915_bcs_registration(ring, 8, &tail, 2, 42, base));
	const uint32_t expected[] = {
		0x0002000c, 0x20004502, 1, 42, 3, 1, 0, 0, 0, 0, 0, 0x0200011d, 0
	};
	for (unsigned i = 0; i < 13; i++)
		assert(ring[(1018 + i) % 1024] == expected[i]);
	assert(tail == 7 && !ring[7] && !ring[1017]);
}

static void test_lrc(void)
{
	static _Alignas(4096) uint32_t image[I915_LRC_PAGES][1024];
	uint32_t *pages[I915_LRC_PAGES];
	for (unsigned i = 0; i < I915_LRC_PAGES; i++)
		pages[i] = image[i];
	const uint64_t root = 0x12345678000ULL;
	const uint32_t base = 0x02000000;
	memset(image, 0xff, sizeof(image));
	assert(!i915_lrc_build(&mtl, root + 1, base, pages, 1));
	assert(!i915_lrc_build(&mtl, 1ULL << 46, base, pages, 1));
	assert(!i915_lrc_build(&mtl, root, 0xffffe000, pages, 1));
	assert(!i915_lrc_build(&mtl, root, base, pages, 0));
	pages[4] = pages[1];
	assert(!i915_lrc_build(&mtl, root, base, pages, 1));
	assert(image[0][0] == UINT32_MAX);
	pages[4] = image[4];
	assert(i915_lrc_build(&mtl, root, base, pages, 42));
	const uint32_t *r = pages[1], *wa = pages[2] + 512;
	assert(!r[0] && r[1] == 0x1108101d && r[2] == 0x22244 && r[3] == 0x90009);
	assert(r[4] == 0x22034 && !r[5] && r[6] == 0x22030 && r[7] == 88);
	assert(r[9] == base + 0x4000 && r[11] == 1 && r[33] == 0x11081011);
	assert(r[48] == 0x22274 && r[49] == (root >> 32));
	assert(r[50] == 0x22270 && r[51] == (uint32_t)root && r[52] == 0x05000001);
	assert(r[113] == 0x1000000 && !pages[5][0]);
	assert(r[19] == base + 0x3005 && r[21] == base + 0x2002 && r[23] == 0x340);
	const uint32_t *ind = pages[2], *per = pages[3];
	assert(ind[0] == 0x14c80002 && ind[1] == 0x600 && ind[2] == base + 0x108c);
	assert(ind[6] == 0x3a8 && ind[9] == 0x3a8 && ind[12] == base + 0x1214);
	assert(ind[14] == 0x11020001 && ind[15] == 0x4248 && ind[16] == 1);
	assert(ind[17] == 0xe01c003 && ind[19] == 0x4248 && !ind[31]);
	assert(per[0] == 0x5100000e && per[1] == 0x240003f && per[3] == 0x40001);
	assert(per[4] == 0x3ff000 && !per[5] && per[13] == 0x20004004);
	assert(per[14] == 16 && !per[15] && per[16] == 0x5000000);
	assert(wa[0] == 0x10400002 && wa[1] == base + 0x2ff8 && !wa[3]);
	assert(wa[4] == 0x05008000 && wa[5] == 0x00800000);
	assert(wa[6] == wa[0] && wa[7] == wa[1] && wa[9] == 1 && wa[10] == 0x05000000);
	const uint32_t ring[] = {
		0x04000001, 0x14c80002, 0x3b8, base + 0x2ff8, 0,
		0x18800101, 0x200000, 0, 0x18800001, base + 0x2800, 0, 0x04000000,
		0x13000002, 0, 0, 0, 0x13004002, base + 0x5004, 0, 42,
		0x01000000, 0x04000001, 0x02800000, 0, 0
	};
	assert(!memcmp(pages[4], ring, sizeof(ring)));
	struct i915_gt_info later = mtl;
	later.release = 74;
	assert(i915_lrc_build(&later, root, base, pages, 43));
	assert(per[0] == 0x5000000 && !per[1]);
}

int main(void)
{
	test_ct_write();
	test_registration();
	test_lrc();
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
	struct os_framebuffer_damage area = {1020, H - 3, W - 1020, 3};
	assert(!i915_blt_fill(&batch, (struct os_framebuffer_damage){W, 0, 1, 1}, 0));
	assert(!i915_blt_fill(&batch, (struct os_framebuffer_damage){1, 0, UINT32_MAX, 1}, 0));
	assert(i915_blt_fill(&batch, area, 0xff135724) && i915_blt_end(&batch));
	assert(!i915_blt_fill(&batch, area, 0));
	execute();
	for (unsigned y = H - 4; y < H; y++)
		for (unsigned x = 1019; x < DST / 4; x++)
			assert(dst[y][x] == (x >= W ? 0xabcdef01 :
			    y >= H - 3 && x >= 1020 ? 0xff135724 : src[y][x]));

	assert(i915_blt_begin(&batch, &mtl, input, output));
	for (unsigned i = 0; i < 102; i++)
		assert(i915_blt_copy(&batch, (struct os_framebuffer_damage){0, 0, W, 1}));
	assert(!i915_blt_fill(&batch, area, 0) && batch.used == 1020);
	assert(!i915_blt_clear(&batch, 0) && batch.used == 1020);
	assert(i915_blt_end(&batch));
	execute();
	assert(!memcmp(src[0], dst[0], SRC));
	return 0;
}
