// SPDX-License-Identifier: BSD-2-Clause
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "guc.h"
#include "kernel/boot.h"

static void test_modules(void)
{
	struct limine_firmware_type_response fw = {.firmware_type=LIMINE_FIRMWARE_TYPE_EFI64};
	struct limine_hhdm_response hhdm = {.offset=4096};
	struct limine_memmap_entry entry = {.length=4096};
	struct limine_memmap_entry *entries[] = {&entry};
	struct limine_memmap_response map = {.entry_count=1, .entries=entries};
	struct limine_rsdp_response rsdp = {.address=&map};
	struct limine_file init = {.address=&map, .size=1, .string="initramfs"};
	struct limine_file guc = {.address=&fw, .size=1, .string="i915/mtl_guc_70.bin"};
	struct limine_file *files[] = {&init, &guc, &guc};
	struct limine_module_response mods = {.module_count=2, .modules=files};
	struct boot_info boot;
	assert(boot_info_parse(&fw, &hhdm, &map, NULL, &mods, &rsdp, &boot) == BOOT_INFO_OK);
	assert(boot.i915_guc == &guc && boot.initramfs == &init);
	mods.module_count = 3;
	assert(boot_info_parse(&fw, &hhdm, &map, NULL, &mods, &rsdp, &boot) == BOOT_INFO_INVALID_MODULE);
	guc.string = "i915/mtl_guc_70.bin.old";
	assert(boot_info_parse(&fw, &hhdm, &map, NULL, &mods, &rsdp, &boot) == BOOT_INFO_OK);
	assert(!boot.i915_guc);
	guc.string = "i915/panel.edid";
	mods.module_count = 2;
	assert(boot_info_parse(&fw, &hhdm, &map, NULL, &mods, &rsdp, &boot) == BOOT_INFO_INVALID_MODULE);
	guc.size = 256;
	assert(boot_info_parse(&fw, &hhdm, &map, NULL, &mods, &rsdp, &boot) == BOOT_INFO_OK);
	assert(boot.i915_edid == &guc && !boot.i915_guc);
	mods.module_count = 3;
	assert(boot_info_parse(&fw, &hhdm, &map, NULL, &mods, &rsdp, &boot) == BOOT_INFO_INVALID_MODULE);
}

static void test_dma(struct i915_guc_info info)
{
	struct i915_guc_dma trace;
	const uint32_t fw = 0xfc000000, rsa = 0x10000000;
	assert(i915_guc_dma_build(&trace, &info, fw, rsa));
	const uint32_t regs[] = {0xc200, 0xc300, 0xc304, 0xc308, 0xc30c, 0xc310, 0xc314};
	const uint32_t values[] = {rsa, fw, 0, 0x2000, 0x70000, info.dma_bytes, 0x110011};
	assert(trace.used == 7);
	for (unsigned i = 0; i < trace.used; i++) {
		assert(trace.writes[i].reg == regs[i]);
		assert(trace.writes[i].value == values[i]);
	}
	assert(i915_guc_dma_build(&trace, &info, fw, fw - 4096));
	assert(!i915_guc_dma_build(&trace, &info, fw + 4096, rsa));
	assert(!i915_guc_dma_build(&trace, &info, fw + (2U << 20), rsa));
	assert(!i915_guc_dma_build(&trace, &info, 0xfee00000, rsa));
	assert(!i915_guc_dma_build(&trace, &info, fw, fw) && !trace.used);
	assert(!i915_guc_dma_build(&trace, &info, fw, rsa + 1));
	assert(!i915_guc_dma_build(&trace, &info, fw, 4096));
	assert(!i915_guc_dma_build(&trace, &info, rsa, fw - 4096));
	info.dma_bytes = UINT32_MAX - 3;
	assert(!i915_guc_dma_build(&trace, &info, fw, rsa) && !trace.used);
}

static void test_prepare(void)
{
	struct i915_gt_info gt = {.major=12, .release=71, .step=3, .uc_index=9};
	struct i915_guc_prepare p;
	const uint32_t log = 0x11000000, ads = 0x12000000;
	assert(i915_guc_prepare(&p, &gt, log, ads, true) && !p.writes[3].value);
	assert(i915_guc_prepare(&p, &gt, log, ads, false) && p.writes[3].value == 0x4000);
	const uint32_t scratch[15] = {0, 0x110003d7, 0x410000, 0x4000, 0x40, 0x24000, 0x7d510003};
	for (unsigned i = 0; i < 15; i++) {
		assert(p.writes[i].reg == 0xc180 + 4 * i);
		assert(p.writes[i].value == scratch[i]);
	}
	assert(p.writes[15].reg == 0xc064 && p.writes[15].value == 0x8602);
	assert(p.writes[16].reg == 0x13816c && p.writes[16].value == 1);
	gt.release = 70;
	assert(i915_guc_prepare(&p, &gt, log, ads, false) && p.writes[2].value == 0x434000);
	gt.step = 4;
	assert(i915_guc_prepare(&p, &gt, log, ads, false) && p.writes[2].value == 0x410000);
	assert(!i915_guc_prepare(&p, &gt, log, log + 274 * 4096, false));
	assert(!i915_guc_prepare(&p, &gt, log + 4, ads, false));
	assert(!i915_guc_prepare(&p, &gt, log, 0xfee00000, false));
	gt.estimated = true;
	assert(!i915_guc_prepare(&p, &gt, log, ads, false) && !p.writes[16].value);
}

static uint32_t word(const uint8_t *data, size_t offset)
{
	uint32_t n;
	memcpy(&n, data + offset, sizeof(n));
	return n;
}

static void test_ads(void)
{
	struct i915_gt_info gt = {.major=12, .release=71, .doorbells_per_sqidi=64};
	size_t len;
	assert(i915_guc_ads_pages(0) == 9 && i915_guc_ads_pages(4097) == 11);
	assert(i915_guc_ads_pages(8U << 20) == 2057 && !i915_guc_ads_pages(UINT32_MAX));
	const uint32_t base = I915_GUC_ADS_BASE + 288 * 4096;
	const uint8_t *p = i915_guc_ads_build(&gt, base, 4097, &len);
	assert(p && len == 21692);
	assert(word(p, 4100) == base + 4572 && word(p, 4104) == base + 4668);
	assert(word(p, 4116 + 12) == base + 0x6000 && word(p, 4180 + 12) == 3712);
	assert(word(p, 4244) == base + 0x9000);
	for (unsigned off = 4252; off < 4516; off += 4)
		assert(word(p, off) == base + 0x8000);
	assert(word(p, 4636) == 500000 && word(p, 4640) == 1);
	assert(word(p, 4644) == 15 && word(p, 4648) == 1);
	for (unsigned i = 0; i < 512; i++)
		assert(p[4668 + i] == (i == 96 ? 0 : 32));
	for (unsigned i = 0; i < 16; i++)
		assert(word(p, 5180 + 4*i) == (i == 3));
	assert(word(p, 5252) == 64);
	p = i915_guc_ads_build(&gt, I915_GUC_ADS_BASE, 0, &len);
	assert(p && !word(p, 4244));
	gt.doorbells_per_sqidi = 0;
	assert(!i915_guc_ads_build(&gt, I915_GUC_ADS_BASE, 0, &len) && !len);
}

int main(int argc, char **argv)
{
	test_modules();
	test_prepare();
	test_ads();
	struct i915_guc_info info;
	uint32_t image[226] = {
		[0]=6, [1]=225, [2]=0x10000, [4]=0x8086, [6]=226,
		[7]=96, [8]=96, [9]=1, [16]=0x460c01, [17]=0x010200
	};
	assert(i915_guc_parse(image, sizeof(image), &info));
	test_dma(info);
	assert(info.dma_bytes == 132 && info.signature_bytes == 384);
	assert(i915_guc_parse(image, 516, &info));
	for (size_t i = 0; i < sizeof(image); i++)
		if (i != 516)
			assert(!i915_guc_parse(image, i, &info));
	const unsigned fields[] = {0, 1, 2, 4, 6, 7, 8, 9, 16, 17};
	for (unsigned i = 0; i < sizeof(fields)/sizeof(fields[0]); i++) {
		uint32_t *field = &image[fields[i]], orig = *field;
		*field = UINT32_MAX;
		assert(!i915_guc_parse(image, 516, &info) && !info.dma_bytes);
		*field = orig;
	}
	image[16]--;
	assert(!i915_guc_parse(image, 516, &info));
	if (argc == 2) {
		static unsigned char data[(2U << 20) + 1];
		FILE *file = fopen(argv[1], "rb");
		assert(file);
		size_t n = fread(data, 1, sizeof(data), file);
		assert(!ferror(file) && feof(file));
		fclose(file);
		assert(i915_guc_parse(data, n, &info));
		test_dma(info);
		printf("GuC %u.%u.%u API %u.%u.%u DMA %u signature %u private %u\n",
		    info.fw.major, info.fw.minor, info.fw.patch,
		    info.api.major, info.api.minor, info.api.patch,
		    info.dma_bytes, info.signature_bytes, info.private_bytes);
	}
}
