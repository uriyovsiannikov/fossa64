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
}

static void test_dma(struct i915_guc_info info)
{
	struct i915_guc_dma trace;
	const uint32_t fw = 0xfee00000, rsa = 0x10000000;
	assert(i915_guc_dma_build(&trace, &info, fw, rsa));
	const uint32_t regs[] = {0xc200, 0xc300, 0xc304, 0xc308, 0xc30c, 0xc310, 0xc314};
	const uint32_t values[] = {rsa, fw, 0, 0x2000, 0x70000, info.dma_bytes, 0x110011};
	assert(trace.used == 7);
	for (unsigned i = 0; i < trace.used; i++) {
		assert(trace.writes[i].reg == regs[i]);
		assert(trace.writes[i].value == values[i]);
	}
	assert(i915_guc_dma_build(&trace, &info, fw, fw - 4096));
	assert(!i915_guc_dma_build(&trace, &info, fw, fw) && !trace.used);
	assert(!i915_guc_dma_build(&trace, &info, fw, rsa + 1));
	assert(!i915_guc_dma_build(&trace, &info, fw, 4096));
	assert(!i915_guc_dma_build(&trace, &info, rsa, fw - 4096));
	info.dma_bytes = UINT32_MAX - 3;
	assert(!i915_guc_dma_build(&trace, &info, fw, rsa) && !trace.used);
}

int main(int argc, char **argv)
{
	test_modules();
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
