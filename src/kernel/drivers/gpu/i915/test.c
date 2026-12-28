// SPDX-License-Identifier: BSD-2-Clause
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "kernel/boot.h"
#include <string.h>
#include "arch/x86_64/pci_resource.h"
#include "kernel/i915.h"
#include "kernel/framebuffer_device.h"
#include "kernel/log.h"
#include "display.h"
#include "scanout.h"
#include "test_edid.h"
#include "aux.h"
#include "guc.h"

void i915_guc_pin_trial(const struct pci_device_lease *owner, const struct pci_bar_resource *bar,
    const struct boot_info *boot, uint64_t gsm, struct i915_snapshot *s, enum i915_probe_mode mode)
{
	(void)mode;
	(void)owner; (void)bar; (void)boot; (void)gsm; (void)s;
	abort();
}

void i915_wopcm_probe(const struct pci_device_lease *owner,
    const struct pci_bar_resource *bar, struct i915_snapshot *s, bool request_reset,
    struct i915_buffer *pool, struct i915_binding *windows, const struct i915_guc_upload *upload)
{
	(void)upload;
	(void)pool; (void)windows;
	(void)request_reset;
	(void)owner;
	(void)bar;
	(void)s;
	abort();
}

void i915_guc_trial(const struct boot_info *boot, struct i915_snapshot *s)
{
	(void)boot;
	(void)s;
	abort();
}

const char *i915_buffer_test(uint32_t pitch, uint32_t height, struct i915_binding windows[2],
	bool live, struct i915_snapshot *trial)
{
	(void)trial;
	(void)live;
	(void)windows;
	(void)pitch;
	(void)height;
	abort();
}

const char *i915_frame_sample(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, struct i915_snapshot *s)
{
	(void)claim;
	(void)bar;
	(void)s;
	abort();
}

const char *i915_aux_probe(const struct pci_device_lease *lease,
	const struct pci_bar_resource *bar, struct i915_snapshot *snapshot)
{
	(void)lease;
	(void)bar;
	(void)snapshot;
	abort();
}

static struct pci_device_info gpu = {
	.vendor_id = 0x8086, .device_id = 0x7d51, .device = 2,
	.class_code = 3, .command = 6,
};
static struct os_framebuffer_info fb = {
	.width = 3120, .height = 2080, .pitch = 12544, .size = 12544 * 2080,
	.bits_per_pixel = 32, .red_mask_size = 8, .green_mask_size = 8,
	.blue_mask_size = 8, .red_mask_shift = 16, .green_mask_shift = 8,
};
static uint32_t regs[0x50 / 4] = {
	[0] = 0x84000000, [2] = 196, [4] = (2079U << 16) | 3119,
	[7] = 0x200000, [11] = 0x200000,
};
static _Alignas(8) uint32_t config[0x280 / 4 + 1] = {
	0x02c0, [0x80 / 4] = 0x80800000, [0xc0 / 4] = 0x80000000
};
static uint32_t allowed = 1;
static bool safe = true;
bool vmm_physical_range_mmio_safe(uint64_t pa, uint64_t length)
{
	assert(pa == 0x80000000 && length == 0x800000);
	return safe;
}
#define ggc config[0]
#define reservation config[0x280 / 4]
static uint64_t entries[(12544 * 2080 + 4095) / 4096];
static volatile void *window;
static bool claimed, mapped, fail_address, matched, flip;
static unsigned claims, maps;
static bool board_supported = true;
static uint64_t base = 0x4000800000ULL;

void i915_vbt_boot(const struct boot_info *boot, struct i915_vbt *out)
{
	(void)boot;
	*out = (struct i915_vbt){0};
}

void klog(const char *s)
{
	if (!strcmp(s, "plane 1A matches boot framebuffer"))
		matched = true;
}

void klog_u64(uint64_t value) { (void)value; }

void framebuffer_device_set_refresh(uint32_t millihz)
{
	(void)millihz;
	abort(); /* No verified frame counter in this fixture. */
}

bool framebuffer_device_info(struct os_framebuffer_info *info)
{
	*info = fb;
	return true;
}

bool framebuffer_device_boot_physical(uint64_t *address, uint64_t *size)
{
	*address = base;
	*size = fb.size;
	return true;
}

bool pci_bar_decode(const struct pci_device_info *d, unsigned index,
	struct pci_bar_resource *bar)
{
	assert(d == &gpu && (index == 0 || index == 2));
	*bar = (struct pci_bar_resource){
		.type = PCI_BAR_MEMORY64, .index = index, .slots = 2,
		.base = index ? 0x4000000000ULL : 0x4018000000ULL,
	};
	return true;
}

bool pci_device_claim(const struct pci_device_info *d, struct pci_device_lease *lease)
{
	assert(d == &gpu && !claimed);
	lease->generation = 1;
	claims++;
	return claimed = true;
}

bool pci_device_release(struct pci_device_lease *lease)
{
	assert(claimed && !mapped && lease->generation == 1);
	claimed = false;
	return true;
}

bool pci_arl_p_display_current(const struct pci_device_lease *lease)
{
	return claimed && lease->generation == 1 && (gpu.command & 4U);
}

bool pci_arl_p_display_bar(const struct pci_device_lease *lease,
	struct pci_bar_resource *bar)
{
	assert(claimed && lease->generation == 1 && !mapped);
	if (!board_supported)
		return false;
	pci_bar_decode(&gpu, 0, bar);
	bar->aperture_size = 16U << 20;
	return true;
}

static uint32_t gmd, dbs;
bool pci_mmio_map_readonly(const struct pci_device_lease *lease,
	const struct pci_bar_resource *bar, uint64_t offset, size_t length,
	struct pci_mmio_lease *mapping)
{
	assert(claimed && lease->generation == 1 && !mapped && bar->index == 0);
	if (offset == 0xd8c && length == 4)
		window = &gmd;
	else if (offset == 0xd08 && length == 4)
		window = &dbs;
	else if (offset == 0x70180 && length == sizeof(regs))
		window = regs;
	else if (offset == 0x108040 && length == sizeof(config))
		window = &ggc;
	else {
		assert(offset == 0x138914 && length == 4);
		window = &allowed;
	}
	mapping->generation = 2;
	maps++;
	return mapped = true;
}

bool pci_arl_p_gsm_window(const struct pci_device_lease *device,
	const struct pci_bar_resource *bar, const struct boot_info *boot,
	uint64_t gsm, uint32_t first, size_t count, struct pci_mmio_lease *lease)
{
	(void)device; (void)bar; (void)boot; (void)gsm;
	(void)first; (void)count; (void)lease;
	abort();
}

bool pci_firmware_map_readonly(const struct pci_device_lease *lease,
	const struct pci_bar_resource *bar, uint64_t address, size_t length,
	struct pci_mmio_lease *mapping)
{
	assert(claimed && lease->generation == 1 && !mapped && bar->index == 0);
	assert(address == 0x80001000 && length == sizeof(entries) && safe && allowed == 1);
	window = entries;
	mapping->generation = 2;
	maps++;
	return mapped = true;
}

bool pci_mmio_lease_address(const struct pci_mmio_lease *mapping, volatile void **p)
{
	assert(mapped && mapping->generation == 2);
	*p = window;
	return !fail_address;
}

bool pci_mmio_release(struct pci_mmio_lease *mapping)
{
	assert(mapped && mapping->generation == 2);
	if (window == entries && flip)
		regs[11] = regs[7] = 0x300000;
	mapped = false;
	return true;
}

static void check_panel(const char *file)
{
	uint8_t data[512] = {0};
	test_edid(data);
	struct i915_panel panel;
	assert(!i915_panel_parse(data, 255, &panel));
	data[135]++;
	fix_sum(data + 129, 47);
	fix_sum(data + 128, 127);
	assert(!i915_panel_parse(data, 256, &panel));
	data[135]--;
	fix_sum(data + 128, 127);
	assert(!i915_panel_parse(data, 256, &panel));
	fix_sum(data + 129, 47);
	fix_sum(data + 128, 127);
	data[130] = 48;
	data[176] = 0;
	data[180] = 1;
	fix_sum(data + 129, 52);
	fix_sum(data + 128, 127);
	assert(!i915_panel_parse(data, 256, &panel));
	data[180] = 0;
	fix_sum(data + 129, 52);
	fix_sum(data + 128, 127);
	if (file) {
		FILE *f = fopen(file, "rb");
		assert(f && fread(data, 1, sizeof(data), f) == 256);
		fclose(f);
	}
	struct limine_memmap_entry e = {.base=4096, .length=255,
	    .type=LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE};
	struct limine_memmap_entry *entry = &e;
	struct limine_memmap_response map = {.entry_count=1, .entries=&entry};
	struct limine_framebuffer screen = {.edid=data, .edid_size=256};
	struct boot_info boot = {.memmap=&map, .framebuffer=&screen,
	    .hhdm_offset=(uintptr_t)data - 4096};
	i915_boot_probe(&gpu, I915_IDENTIFY, &boot);
	assert(!i915_boot_snapshot()->panel.count);
	e.length++;
	i915_boot_probe(&gpu, I915_IDENTIFY, &boot);
	panel = i915_boot_snapshot()->panel;
	assert(panel.count == 2 && panel.modes[0].preferred);
	assert(panel.modes[0].h.active == 3120 && panel.modes[0].v.active == 2080);
	assert(panel.modes[0].h.total == 3400 && panel.modes[0].v.total == 2208);
	assert(panel.modes[0].clock_khz == 900864 && panel.modes[0].millihz == 120000);
	assert(panel.modes[1].millihz == 60000 && !panel.modes[1].preferred);
	data[255]++;
	assert(!i915_panel_parse(data, 256, &panel) && !panel.count);
}

int main(int argc, char **argv)
{
	check_panel(NULL);
	if (argc == 2)
		check_panel(argv[1]);
	struct i915_plane p;
	assert(i915_read_plane_a(regs, &p));
	assert(p.width == 3120 && p.height == 2080 && p.pitch == 12544);
	assert(i915_layout_matches(&p, &fb));
	fb.size--;
	assert(!i915_layout_matches(&p, &fb));
	fb.size++;
	uint32_t bad[] = {0, 0xffffffff, 0x84800000, 0x84000400, 0x84008000,
	    0x84000010, 0x84000100, 0x84000002};
	for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		regs[0] = bad[i];
		assert(!i915_read_plane_a(regs, &p));
	}
	regs[0] = 0x84100000;
	assert(i915_read_plane_a(regs, &p));
	assert(!i915_layout_matches(&p, &fb));
	regs[0] = 0x84000000;
	regs[2] = 194;
	assert(!i915_read_plane_a(regs, &p));
	regs[2] = 196;
	regs[9] = 1;
	assert(!i915_read_plane_a(regs, &p));
	regs[9] = 0;

	gpu.device_id = 0x7dd1;
	assert(!i915_matches(&gpu));
	gpu.device_id = 0x7d51;
	assert(i915_matches(&gpu));
	gpu.device_id++;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	gpu.device_id--;
	i915_boot_probe(&gpu, I915_IDENTIFY, NULL);
	gpu.command = 0;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	gpu.command = 6;
	assert(!claims);
	board_supported = false;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(!maps && !claimed);
	board_supported = true;
	fail_address = true;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(maps == 2 && !mapped && !claimed && !matched);
	fail_address = false;
	struct pci_device_lease lease;
	struct pci_bar_resource bar;
	struct i915_gt_info gt;
	assert(pci_device_claim(&gpu, &lease) && pci_arl_p_display_bar(&lease, &bar));
	i915_gt_probe(&lease, &bar, &gt);
	assert(gt.estimated && gt.major == 12 && gt.release == 70 && !gt.uc_index);
	gmd = UINT32_MAX;
	i915_gt_probe(&lease, &bar, &gt);
	assert(!gt.major && !gt.uc_index);
	gmd = (12U << 22) | (75U << 14);
	i915_gt_probe(&lease, &bar, &gt);
	assert(gt.major == 12 && gt.release == 75 && !gt.uc_index && !gt.doorbells_per_sqidi);
	gmd = (12U << 22) | (71U << 14);
	dbs = 0xafff0000;
	i915_gt_probe(&lease, &bar, &gt);
	assert(gt.doorbells_per_sqidi == 256);
	dbs = UINT32_MAX;
	i915_gt_probe(&lease, &bar, &gt);
	assert(!gt.doorbells_per_sqidi && gt.uc_index == 9);
	assert(pci_device_release(&lease));
	unsigned count = sizeof(entries) / sizeof(*entries);
	for (unsigned i = 0; i < count; i++)
		entries[i] = (3ULL << 52) | (0x800003ULL + i * 4096);
	allowed = 0;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(strstr(i915_boot_snapshot()->status, "access unavailable") && !claimed && !mapped);
	allowed = 1;
	config[0x80 / 4] += 0x100000;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(strstr(i915_boot_snapshot()->status, "invalid direct") && !claimed && !mapped);
	config[0x80 / 4] -= 0x100000;
	safe = false;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(strstr(i915_boot_snapshot()->status, "invalid direct") && !claimed && !mapped);
	safe = true;
	ggc = 0x0200;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(!matched && !claimed && !mapped);
	ggc = 0xf7c0;
	reservation = UINT32_MAX;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(!i915_boot_snapshot()->verified_pages && !mapped && !claimed);
	reservation = 3U << 7;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(i915_boot_snapshot()->reserved_bytes == 8U << 20);
	assert(strstr(i915_boot_snapshot()->status, "overlaps reserved"));
	assert(!i915_boot_snapshot()->verified_pages && !mapped && !claimed);
	reservation = 2U << 7;
	regs[11] = 0x300000;
	assert(!i915_read_plane_a(regs, &p));
	regs[11] = regs[7] = 0xfffff000;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(!matched && !claimed && !mapped);
	regs[11] = regs[7] = 0x200000;
	flip = true;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(!matched && !claimed && !mapped && !i915_boot_snapshot()->verified_pages);
	assert(strstr(i915_boot_snapshot()->status, "changed during verification"));
	flip = false;
	regs[11] = regs[7] = 0x200000;
	for (unsigned bit = 0; bit < 3; bit++) {
		entries[count - 1] ^= 1ULL << bit;
		i915_boot_probe(&gpu, I915_DISPLAY, NULL);
		assert(!matched && !claimed && !mapped);
		entries[count - 1] ^= 1ULL << bit;
	}
	uint64_t alias = base;
	base = 0x400ffffff0ULL;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(strstr(i915_boot_snapshot()->status, "crosses BAR2") && !claimed);
	base = 0x807ff000ULL;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(strstr(i915_boot_snapshot()->status, "below DSM") && !mapped && !claimed);
	base = 0x82800000ULL;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(strstr(i915_boot_snapshot()->status, "outside stolen") && !mapped && !claimed);
	base = 0x80801000ULL;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(strstr(i915_boot_snapshot()->status, "translation mismatch") && !matched);
	base = 0x80800000ULL;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(matched && i915_boot_snapshot()->verified_pages == count && !mapped && !claimed);
	matched = false;
	base = alias + 4096;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(!matched && !claimed && !mapped);
	base -= 4096;
	i915_boot_probe(&gpu, I915_DISPLAY, NULL);
	assert(matched && !claimed && !mapped);
	const struct i915_snapshot *s = i915_boot_snapshot();
	assert(s->width == 3120 && s->height == 2080 && s->pitch == 12544);
	assert(s->reserved_bytes == 4U << 20);
	assert(s->verified_pages == count && s->stolen_bytes == 32U << 20);
	assert(!strcmp(s->status, "plane 1A matches boot framebuffer"));
	i915_boot_probe(&gpu, I915_IDENTIFY, NULL);
	assert(!s->width && !s->stolen_bytes && !s->verified_pages);
	return 0;
}
