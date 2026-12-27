// SPDX-License-Identifier: BSD-2-Clause
#include <assert.h>
#include <string.h>
#include "arch/x86_64/pci_resource.h"
#include "kernel/i915.h"
#include "kernel/framebuffer_device.h"
#include "kernel/log.h"
#include "display.h"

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
	[7] = 0x200000,
};
static bool claimed, mapped, fail_address, matched;
static unsigned claims, maps;
static uint64_t mmio_size = 16U << 20;
static uint64_t base = 0x4000200000ULL;

void klog(const char *s)
{
	if (!strcmp(s, "plane 1A matches boot framebuffer"))
		matched = true;
}

void klog_u64(uint64_t value) { (void)value; }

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

bool pci_bar_probe_size(const struct pci_device_lease *lease, unsigned index,
	struct pci_bar_resource *bar)
{
	assert(claimed && lease->generation == 1 && !mapped);
	pci_bar_decode(&gpu, index, bar);
	bar->aperture_size = index ? 256U << 20 : mmio_size;
	return true;
}

bool pci_mmio_map_readonly(const struct pci_device_lease *lease,
	const struct pci_bar_resource *bar, uint64_t offset, size_t length,
	struct pci_mmio_lease *mapping)
{
	assert(claimed && lease->generation == 1 && !mapped && bar->index == 0);
	assert(offset == 0x70180 && length == sizeof(regs));
	mapping->generation = 2;
	maps++;
	return mapped = true;
}

bool pci_mmio_lease_address(const struct pci_mmio_lease *mapping, volatile void **p)
{
	assert(mapped && mapping->generation == 2);
	*p = regs;
	return !fail_address;
}

bool pci_mmio_release(struct pci_mmio_lease *mapping)
{
	assert(mapped && mapping->generation == 2);
	mapped = false;
	return true;
}

int main(void)
{
	struct i915_plane p;
	assert(i915_read_plane_a(regs, &p));
	assert(p.width == 3120 && p.height == 2080 && p.pitch == 12544);
	assert(i915_plane_matches(&p, &fb, 0x200000 + fb.size, 0x200000));
	assert(!i915_plane_matches(&p, &fb, 0x200000 + fb.size - 1, 0x200000));
	assert(!i915_plane_matches(&p, &fb, 1U << 28, 0));
	uint32_t bad[] = {0, 0xffffffff, 0x84800000, 0x84000400, 0x84008000,
	    0x84000010, 0x84000100, 0x84000002};
	for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		regs[0] = bad[i];
		assert(!i915_read_plane_a(regs, &p));
	}
	regs[0] = 0x84100000;
	assert(i915_read_plane_a(regs, &p));
	assert(!i915_plane_matches(&p, &fb, 1U << 28, 0x200000));
	regs[0] = 0x84000000;
	regs[2] = 194;
	assert(!i915_read_plane_a(regs, &p));
	regs[2] = 196;
	regs[9] = 1;
	assert(!i915_read_plane_a(regs, &p));
	regs[9] = 0;

	gpu.device_id++;
	i915_boot_probe(&gpu, true);
	gpu.device_id--;
	i915_boot_probe(&gpu, false);
	gpu.command = 0;
	i915_boot_probe(&gpu, true);
	gpu.command = 6;
	assert(!claims);
	mmio_size = 4096;
	i915_boot_probe(&gpu, true);
	assert(!maps && !claimed);
	mmio_size = 16U << 20;
	fail_address = true;
	i915_boot_probe(&gpu, true);
	assert(maps == 1 && !mapped && !claimed && !matched);
	fail_address = false;
	base += 4096;
	i915_boot_probe(&gpu, true);
	assert(!matched && !claimed && !mapped);
	base -= 4096;
	i915_boot_probe(&gpu, true);
	assert(matched && !claimed && !mapped);
	return 0;
}
