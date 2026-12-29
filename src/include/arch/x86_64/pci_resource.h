#ifndef ARCH_X86_64_PCI_RESOURCE_H
#define ARCH_X86_64_PCI_RESOURCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/pci.h"

#define PCI_MMIO_LEASE_SLOTS 32U

struct pci_mmio_range {
	uint64_t physical_page_base;
	size_t page_count;
	size_t resource_offset;
};

struct pci_mmio_lease {
	uint64_t generation;
	uint64_t address;
	size_t length;
	uint16_t slot;
};

/* BAR size is accepted only when its source has supplied a validated,
 * nonzero aperture. */
bool pci_bar_resource_valid(const struct pci_bar_resource *resource);
bool pci_mmio_range_calculate(const struct pci_bar_resource *resource,
	uint64_t offset, size_t length, struct pci_mmio_range *range);
/* Mapping accepts only the exact BAR sized under this active device claim
 * and pins the claim until the mapping is released. */
bool pci_mmio_map(const struct pci_device_lease *device,
	const struct pci_bar_resource *resource, uint64_t offset, size_t length,
	struct pci_mmio_lease *lease);
/* Maps an MMIO range without granting kernel writes through that lease. */
bool pci_mmio_map_readonly(const struct pci_device_lease *device,
	const struct pci_bar_resource *resource, uint64_t offset, size_t length,
	struct pci_mmio_lease *lease);
/* For firmware device tables outside BAR space. The caller must validate
 * the assignment. The VMM rejects overlap with non-reserved memory. */
bool pci_firmware_map_readonly(const struct pci_device_lease *device,
	const struct pci_bar_resource *resource, uint64_t address, size_t length,
	struct pci_mmio_lease *lease);
struct boot_info;
/* Signature, log, ADS, private data, BCS0 and CT. Round both limits
 * out to complete 512-entry GSM mapping pages, including guards. */
/* The firmware plane on 7d51 starts at 0xfe600000 and covers
 * 0xfee00000. Reserve the DMA source below it, outside scanout slots. */
#define ARL_GUC_FW_BASE    0xfc000000U
#define ARL_GUC_FW_GUARD   (ARL_GUC_FW_BASE / 4096U - 1)
#define ARL_GUC_FW_COUNT   514U
#define ARL_GUC_RSA_GUARD  (0x12000U - 277)
#define ARL_GUC_STRIDE     16U
#define ARL_GUC_FIRST_PAGE 0x11e00U
#define ARL_GUC_END_PAGE   0x13200U

/* Alternate ranges above the 2 GiB scanout limit, separated on a
 * GSM page boundary. Keep ADS and the DMA source 64 KiB aligned. */
#define ARL_GUC_ALT_FIRST 0x80000U
#define ARL_GUC_ALT_SPLIT 0x88000U
#define ARL_GUC_ALT_END   0x89000U
#define ARL_GUC_ALT_RSA   (ARL_GUC_ALT_FIRST + (ARL_GUC_RSA_GUARD % ARL_GUC_STRIDE))
#define ARL_GUC_ALT_FW    (ARL_GUC_ALT_SPLIT + ARL_GUC_STRIDE - 1)

static inline bool
arl_guc_range(uint32_t first, size_t count, uint32_t start, uint32_t end)
{
	return first >= start && first < end && !((first - start) % ARL_GUC_STRIDE) &&
	    count <= end - first;
}

static inline bool
arl_guc_fw_range(uint32_t first, size_t count)
{
	return count >= 3 && count <= ARL_GUC_FW_COUNT &&
	    (arl_guc_range(first, count, ARL_GUC_FW_GUARD, ARL_GUC_FW_GUARD + ARL_GUC_FW_COUNT) ||
	    arl_guc_range(first, count, ARL_GUC_ALT_FW, ARL_GUC_ALT_END));
}

/* Only guarded GGTT windows on the claimed Arrow Lake-P display. */
bool pci_arl_p_gsm_window(const struct pci_device_lease *device,
	const struct pci_bar_resource *bar, const struct boot_info *boot,
	uint64_t gsm, uint32_t first, size_t count, struct pci_mmio_lease *lease);
bool pci_arl_p_guc_window(const struct pci_device_lease *device,
	const struct pci_bar_resource *bar, const struct boot_info *boot,
	uint64_t gsm, uint32_t first, size_t count, struct pci_mmio_lease *lease);
bool pci_mmio_lease_address(const struct pci_mmio_lease *lease,
	volatile void **address);
bool pci_mmio_release(struct pci_mmio_lease *lease);

#endif
