// SPDX-License-Identifier: BSD-2-Clause
/* Arrow Lake-P. Register and PTE layout references in README.md. */
#include "display.h"
#include "arch/x86_64/pci_resource.h"

#define GGC 0x108040U
#define STOLEN_RESERVED 0x1082c0U
#define GGTT_BASE (8ULL << 20)
#define DSM_BASE (8ULL << 20)
#define PAGE_BYTES 4096ULL
#define PTE_PRESENT 1ULL
#define PTE_LOCAL 2ULL
#define PTE_PAT (3ULL << 52)
#define PTE_ADDR ((1ULL << 46) - PAGE_BYTES)

static uint64_t
stolen_bytes(uint16_t ggc)
{
	unsigned gms = ggc >> 8;
	if ((ggc & 0xc0) != 0xc0)
		return 0;
	if (gms <= 4)
		return (uint64_t)gms << 25;
	if (gms >= 0xf0 && gms <= 0xfe)
		return (uint64_t)(gms - 0xef) << 22;
	return 0;
}

/* The firmware linear plane uses a GGTT virtual address. Only accept
 * local PTEs pointing at consecutive GSM-relative offsets in BAR2.
 * Never turn a GPU-provided address into a CPU pointer. */
const char *
i915_check_ggtt(const struct pci_device_lease *claim,
	const struct pci_bar_resource *mmio, const struct i915_plane *plane,
	uint64_t offset, uint64_t *dsm_bytes, uint64_t *reserved, uint32_t *verified)
{
	struct pci_mmio_lease mapping = {0};
	volatile void *ptr;
	uint64_t bytes = (uint64_t)plane->pitch * plane->height;
	uint64_t pages = (bytes + PAGE_BYTES - 1) / PAGE_BYTES;
	uint64_t first = plane->surface / PAGE_BYTES;
	*dsm_bytes = 0;
	*reserved = 0;
	*verified = 0;
	if (!bytes || (plane->surface | offset) & (PAGE_BYTES - 1) ||
	    offset < DSM_BASE || pages > (1ULL << 20) - first)
		return "invalid GGTT range";
	if (!pci_mmio_map_readonly(claim, mmio, GGC, STOLEN_RESERVED - GGC + 4, &mapping))
		return "GGC map failed";
	if (pci_mmio_lease_address(&mapping, &ptr)) {
		const volatile uint32_t *regs = ptr;
		*dsm_bytes = stolen_bytes(*(volatile const uint16_t *)ptr);
		/* Size encoding in bits 8:7. This is a minimum exclusion
		 * at the top of DSM, not an inventory of firmware users. */
		uint32_t value = regs[(STOLEN_RESERVED - GGC) / 4];
		if (value != UINT32_MAX)
			*reserved = 1ULL << (20 + ((value >> 7) & 3U));
	}
	if (!pci_mmio_release(&mapping))
		return "GGC unmap failed";
	if (!*dsm_bytes || offset - DSM_BASE >= *dsm_bytes ||
	    pages * PAGE_BYTES > *dsm_bytes - (offset - DSM_BASE))
		return "unsupported GGC or framebuffer outside stolen memory";

	if (!*reserved || *reserved >= *dsm_bytes)
		return "invalid stolen memory reservation";
	if (offset - DSM_BASE + pages * PAGE_BYTES > *dsm_bytes - *reserved)
		return "boot framebuffer overlaps reserved stolen memory";

	if (!pci_mmio_map_readonly(claim, mmio, GGTT_BASE + first * 8,
	    pages * 8, &mapping))
		return "GGTT map failed";
	const char *status = "GGTT address unavailable";
	if (pci_mmio_lease_address(&mapping, &ptr)) {
		const volatile uint64_t *entries = ptr;
		status = "plane 1A matches boot framebuffer";
		for (uint64_t i = 0; i < pages; i++) {
			uint64_t pte = entries[i];
			if (!(pte & PTE_PRESENT)) {
				status = "GGTT page absent";
				break;
			}
			if (!(pte & PTE_LOCAL) || (pte & ~(PTE_ADDR | PTE_PAT | 3ULL))) {
				status = "unsupported GGTT page type";
				break;
			}
			if ((pte & PTE_ADDR) != offset + i * PAGE_BYTES) {
				status = "GGTT translation mismatch";
				break;
			}
			(*verified)++;
		}
	}
	if (!pci_mmio_release(&mapping)) {
		*verified = 0;
		return "GGTT unmap failed";
	}
	return status;
}
