// SPDX-License-Identifier: BSD-2-Clause
/* Exercise real PCI enumeration, config checks, MMIO leases and the probe
 * with synthetic ECAM and register pages on the build host. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "kernel/i915.h"
#include "kernel/framebuffer_device.h"
#include "kernel/log.h"
#include "kernel/vmm.h"

#define ECAM_BASE 0xe0000000U
#define REG_BASE 0x4018000000ULL
#define PAGE 4096U

static _Alignas(PAGE) uint32_t ecam[(1 << 20) / 4];
static _Alignas(PAGE) uint64_t window[16 * PAGE / 8];
static uint64_t pages[16];
static unsigned mapped;
static struct pci_device_info device;

size_t acpi_mcfg_regions(struct acpi_mcfg_region *out, size_t capacity)
{
	assert(capacity);
	*out = (struct acpi_mcfg_region){.base = ECAM_BASE};
	return 1;
}

uint64_t vmm_vmalloc_start(void) { return (uintptr_t)ecam - sizeof(ecam); }
uint64_t vmm_vmalloc_device_start(void) { return (uintptr_t)window; }
uint64_t vmm_vmalloc_device_end(void) { return (uintptr_t)window + sizeof(window); }
struct address_space *vmm_kernel_address_space(void) { return NULL; }

bool vmm_physical_range_mmio_safe(uint64_t pa, uint64_t size)
{
	return (pa == ECAM_BASE && size == sizeof(ecam)) ||
	    (pa >= REG_BASE && pa < REG_BASE + (16U << 20) &&
	    size <= REG_BASE + (16U << 20) - pa);
}

bool vmm_map_page(struct address_space *space, uint64_t va, uint64_t pa,
	unsigned flags)
{
	(void)space;
	if (pa < REG_BASE) {
		assert(va == (uintptr_t)ecam + (pa - ECAM_BASE));
		return true;
	}
	assert(flags == VMM_UNCACHED);
	unsigned n = (va - (uintptr_t)window) / PAGE;
	assert(n < 16 && !pages[n]);
	pages[n] = pa;
	mapped++;
	uint32_t *r = (uint32_t *)(uintptr_t)va;
	memset(r, 0, PAGE);
	if (pa == REG_BASE + 0x70000) {
		r[0x180 / 4] = 0x84000000;
		r[0x188 / 4] = 196;
		r[0x190 / 4] = (2079U << 16) | 3119;
		r[0x19c / 4] = 0x200000;
	} else if (pa == REG_BASE + 0x108000) {
		r[0x40 / 4] = 0x02c0;
	} else {
		assert(pa >= REG_BASE + 0x801000);
		for (unsigned i = 0; i < PAGE / 8; i++)
			window[n * PAGE / 8 + i] = 0x800003ULL +
			    ((pa - REG_BASE - 0x801000) / 8 + i) * PAGE;
	}
	return true;
}

bool vmm_unmap_page(struct address_space *space, uint64_t va, uint64_t *pa)
{
	(void)space;
	unsigned n = (va - (uintptr_t)window) / PAGE;
	assert(n < 16 && pages[n]);
	*pa = pages[n];
	pages[n] = 0;
	return true;
}

void klog(const char *msg) { (void)msg; }
void klog_u64(uint64_t n) { (void)n; }
_Noreturn void kernel_halt(void) { abort(); }

bool framebuffer_device_info(struct os_framebuffer_info *fb)
{
	*fb = (struct os_framebuffer_info){
		.width = 3120, .height = 2080, .pitch = 12544, .size = 12544 * 2080,
		.bits_per_pixel = 32, .red_mask_size = 8, .green_mask_size = 8,
		.blue_mask_size = 8, .red_mask_shift = 16, .green_mask_shift = 8,
	};
	return true;
}

bool framebuffer_device_boot_physical(uint64_t *base, uint64_t *size)
{
	*base = 0x4000800000ULL;
	*size = 12544 * 2080;
	return true;
}

static bool found(const struct pci_device_info *d, void *ctx)
{
	(void)ctx;
	assert(i915_matches(d));
	device = *d;
	return true;
}

static void probe(bool accepted)
{
	mapped = 0;
	assert(!mprotect(ecam, sizeof(ecam), PROT_READ));
	i915_boot_probe(&device, true, NULL);
	assert(!mprotect(ecam, sizeof(ecam), PROT_READ | PROT_WRITE));
	assert((mapped != 0) == accepted);
	assert(i915_boot_snapshot()->verified_pages ==
	    (accepted ? (12544U * 2080 + PAGE - 1) / PAGE : 0));
	for (unsigned i = 0; i < 16; i++)
		assert(!pages[i]);
	struct pci_device_lease lease;
	assert(pci_device_claim(&device, &lease));
	assert(pci_device_release(&lease));
}

int main(void)
{
	memset(ecam, 0xff, sizeof(ecam));
	uint32_t *cfg = ecam + (2U << 15) / 4;
	memset(cfg, 0, PAGE);
	cfg[0] = 0x7d518086;
	cfg[1] = 6;
	cfg[2] = 0x03000003;
	cfg[4] = 0x1800000c;
	cfg[5] = 0x40;
	cfg[6] = 0x0c;
	cfg[7] = 0x40;
	cfg[11] = 0x20651ee7;
	assert(pci_enumerate(found, NULL));
	probe(true);
	cfg[11]++;
	probe(false);
	cfg[11]--;
	cfg[2]--;
	probe(false);
	cfg[2]++;
	cfg[4] = device.bars[0] = 0x0c;
	probe(false);
	cfg[4] = device.bars[0] = 0x1800100c;
	probe(false);
	return 0;
}
