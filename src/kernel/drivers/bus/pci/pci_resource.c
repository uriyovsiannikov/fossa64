#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/pci_resource.h"
#include "kernel/log.h"
#include "kernel/boot.h"
#include "kernel/spinlock.h"
#include "kernel/vmm.h"

#define PCI_RESOURCE_PAGE_SIZE 4096ULL
#define PCI_MMIO_MAX_PAGES (VMM_DEVICE_WINDOW_SIZE / PCI_RESOURCE_PAGE_SIZE)

struct lease_record {
	uint64_t generation;
	uint64_t virtual_base;
	uint64_t physical_page_base;
	size_t page_count;
	size_t mapped_pages;
	size_t released_pages;
	struct pci_device_lease device;
	bool active;
};

static struct lease_record leases[PCI_MMIO_LEASE_SLOTS];
static struct spinlock lease_lock = SPINLOCK_INITIALIZER;

static bool
power_of_two_u64(uint64_t value)
{
	return value != 0 && (value & (value - 1)) == 0;
}

bool
pci_bar_resource_valid(const struct pci_bar_resource *resource)
{
	uint64_t end;

	if (resource == NULL ||
	    (resource->type != PCI_BAR_MEMORY32 &&
	    resource->type != PCI_BAR_MEMORY64) ||
	    resource->base < 0x100000ULL ||
	    resource->aperture_size < 16 ||
	    !power_of_two_u64(resource->aperture_size) ||
	    (resource->base & (resource->aperture_size - 1)) != 0 ||
	    resource->base > UINT64_MAX - resource->aperture_size)
		return false;
	end = resource->base + resource->aperture_size;
	if (resource->type == PCI_BAR_MEMORY32 &&
	    (resource->base > UINT32_MAX || end > (1ULL << 32)))
		return false;
	return resource->slots == (resource->type == PCI_BAR_MEMORY64 ? 2 : 1);
}

bool
pci_mmio_range_calculate(const struct pci_bar_resource *resource,
	uint64_t offset, size_t length, struct pci_mmio_range *range)
{
	uint64_t start;
	uint64_t requested_end;
	uint64_t aperture_end;
	uint64_t page_start;
	uint64_t page_end;
	uint64_t aperture_page_start;
	uint64_t aperture_page_end;

	if (range == NULL || !pci_bar_resource_valid(resource) || length == 0 ||
	    offset > resource->aperture_size ||
	    (uint64_t)length > resource->aperture_size - offset ||
	    resource->base > UINT64_MAX - offset)
		return false;
	start = resource->base + offset;
	if (start > UINT64_MAX - length)
		return false;
	requested_end = start + length;
	aperture_end = resource->base + resource->aperture_size;
	page_start = start & ~(PCI_RESOURCE_PAGE_SIZE - 1);
	if (requested_end > UINT64_MAX - (PCI_RESOURCE_PAGE_SIZE - 1))
		return false;
	page_end = (requested_end + PCI_RESOURCE_PAGE_SIZE - 1) &
	    ~(PCI_RESOURCE_PAGE_SIZE - 1);
	aperture_page_start = resource->base & ~(PCI_RESOURCE_PAGE_SIZE - 1);
	if (aperture_end > UINT64_MAX - (PCI_RESOURCE_PAGE_SIZE - 1))
		return false;
	aperture_page_end = (aperture_end + PCI_RESOURCE_PAGE_SIZE - 1) &
	    ~(PCI_RESOURCE_PAGE_SIZE - 1);
	if (page_start < aperture_page_start || page_end > aperture_page_end ||
	    page_end <= page_start ||
	    (page_end - page_start) / PCI_RESOURCE_PAGE_SIZE > PCI_MMIO_MAX_PAGES)
		return false;
	range->physical_page_base = page_start;
	range->page_count = (size_t)((page_end - page_start) /
	    PCI_RESOURCE_PAGE_SIZE);
	range->resource_offset = (size_t)(start - page_start);
	return true;
}

static bool
lease_overlaps(uint64_t base, size_t pages,
	const struct lease_record *lease)
{
	uint64_t bytes = (uint64_t)pages * PCI_RESOURCE_PAGE_SIZE;
	uint64_t other_bytes = (uint64_t)lease->page_count * PCI_RESOURCE_PAGE_SIZE;

	return base < lease->virtual_base + other_bytes &&
	    lease->virtual_base < base + bytes;
}

static bool
find_virtual_range(size_t page_count, uint64_t *base_out)
{
	uint64_t start = vmm_vmalloc_device_start();
	uint64_t end = vmm_vmalloc_device_end();
	uint64_t bytes = (uint64_t)page_count * PCI_RESOURCE_PAGE_SIZE;
	uint64_t candidate;

	if (base_out == NULL || page_count == 0 || start >= end ||
	    bytes > end - start)
		return false;
	candidate = start;
	while (candidate <= end - bytes) {
		bool overlap = false;
		uint64_t next = candidate;

		for (size_t i = 0; i < PCI_MMIO_LEASE_SLOTS; i++) {
			if (leases[i].active && lease_overlaps(candidate, page_count,
			    &leases[i])) {
				uint64_t lease_end = leases[i].virtual_base +
				    (uint64_t)leases[i].page_count * PCI_RESOURCE_PAGE_SIZE;
				if (lease_end > next)
					next = lease_end;
				overlap = true;
			}
		}
		if (!overlap) {
			*base_out = candidate;
			return true;
		}
		candidate = next;
	}
	return false;
}

static bool
map_device_range(const struct pci_device_lease *device,
	const struct pci_bar_resource *resource, struct pci_mmio_range range,
	size_t length, struct pci_mmio_lease *lease, unsigned int map_flags)
{
	struct lease_record *record = NULL;
	uint64_t virtual_base;
	uint64_t flags;
	size_t mapped;

	if (!lease || !pci_device_mmio_acquire(device, resource))
		return false;
	if (!vmm_physical_range_mmio_safe(range.physical_page_base,
	    range.page_count * (size_t)PCI_RESOURCE_PAGE_SIZE)) {
		pci_device_mmio_drop(device);
		return false;
	}
	flags = spinlock_lock_irqsave(&lease_lock);
	if (!find_virtual_range(range.page_count, &virtual_base)) {
		spinlock_unlock_irqrestore(&lease_lock, flags);
		pci_device_mmio_drop(device);
		return false;
	}
	for (size_t i = 0; i < PCI_MMIO_LEASE_SLOTS; i++) {
		if (!leases[i].active) {
			record = &leases[i];
			break;
		}
	}
	if (record == NULL) {
		spinlock_unlock_irqrestore(&lease_lock, flags);
		pci_device_mmio_drop(device);
		return false;
	}
	for (mapped = 0; mapped < range.page_count; mapped++) {
		if (!vmm_map_page(vmm_kernel_address_space(),
		    virtual_base + mapped * PCI_RESOURCE_PAGE_SIZE,
		    range.physical_page_base + mapped * PCI_RESOURCE_PAGE_SIZE,
		    map_flags | VMM_UNCACHED))
			break;
	}
	if (mapped != range.page_count) {
		while (mapped != 0) {
			uint64_t ignored;
			mapped--;
			if (!vmm_unmap_page(vmm_kernel_address_space(),
			    virtual_base + mapped * PCI_RESOURCE_PAGE_SIZE, &ignored)) {
				klog("panic: partial pci mmio map rollback failed\n");
				kernel_halt();
			}
		}
		spinlock_unlock_irqrestore(&lease_lock, flags);
		pci_device_mmio_drop(device);
		return false;
	}
	record->generation++;
	if (record->generation == 0)
		record->generation++;
	record->virtual_base = virtual_base;
	record->physical_page_base = range.physical_page_base;
	record->page_count = range.page_count;
	record->mapped_pages = range.page_count;
	record->released_pages = 0;
	record->device = *device;
	record->active = true;
	*lease = (struct pci_mmio_lease){
		.generation = record->generation,
		.address = virtual_base + range.resource_offset,
		.length = length,
		.slot = (uint16_t)(record - leases)
	};
	spinlock_unlock_irqrestore(&lease_lock, flags);
	return true;
}

static bool
pci_mmio_map_with_flags(const struct pci_device_lease *device,
	const struct pci_bar_resource *resource, uint64_t offset, size_t length,
	struct pci_mmio_lease *lease, unsigned int map_flags)
{
	struct pci_mmio_range range;
	return pci_mmio_range_calculate(resource, offset, length, &range) &&
	    map_device_range(device, resource, range, length, lease, map_flags);
}

/* Firmware may expose device tables outside BAR space. The driver
 * validates the hardware assignment. Never grant writes or map RAM. */
bool
pci_firmware_map_readonly(const struct pci_device_lease *device,
	const struct pci_bar_resource *resource, uint64_t address, size_t length,
	struct pci_mmio_lease *lease)
{
	const uint64_t mask = PCI_RESOURCE_PAGE_SIZE - 1;
	if (address < 0x100000 || !length || length > VMM_DEVICE_WINDOW_SIZE ||
	    address >= (1ULL << 52) || length > (1ULL << 52) - address)
		return false;
	struct pci_mmio_range range = {
		.physical_page_base = address & ~mask,
		.resource_offset = address & mask,
		.page_count = ((address & mask) + length + mask) / PCI_RESOURCE_PAGE_SIZE
	};
	return range.page_count <= PCI_MMIO_MAX_PAGES &&
	    map_device_range(device, resource, range, length, lease, 0);
}

/* Only the fixed display profile may request a writable GSM lease.
 * Require explicit firmware reservation even when the ordinary MMIO
 * policy would accept a hole in the boot memory map. */
static bool
arl_gsm_map(const struct pci_device_lease *device,
	const struct pci_bar_resource *bar, const struct boot_info *boot,
	uint64_t gsm, uint32_t first, size_t count, struct pci_mmio_lease *lease)
{
	const uint64_t bytes = 8ULL << 20;
	if (!boot || !boot->memmap || !bar || bar->index || !lease ||
	    gsm < 0x100000 || gsm >= (1ULL << 46) - bytes || (gsm & 0xfffff) ||
	    first < 65536 || count < 3 || count > 8194 ||
	    first > bytes / 8 - count || !pci_arl_p_display_current(device))
		return false;
	bool reserved = false;
	for (uint64_t i = 0; i < boot->memmap->entry_count; i++) {
		const struct limine_memmap_entry *e = boot->memmap->entries[i];
		if (e && e->type == LIMINE_MEMMAP_RESERVED && e->base <= gsm &&
		    e->length >= bytes && gsm - e->base <= e->length - bytes)
			reserved = true;
	}
	if (!reserved || !vmm_physical_range_mmio_safe(gsm, bytes))
		return false;
	struct pci_mmio_lease regs = {0};
	volatile void *ptr;
	if (!pci_mmio_map_readonly(device, bar, 0x1080c0, 0x48, &regs))
		return false;
	bool ok = pci_mmio_lease_address(&regs, &ptr);
	if (ok) {
		const volatile uint64_t *base = ptr;
		ok = (base[0] & ~0xfffffULL) == gsm + bytes &&
		    (base[8] & ~0xfffffULL) == gsm;
	}
	if (!pci_mmio_release(&regs) || !ok ||
	    !pci_mmio_map_readonly(device, bar, 0x138914, 4, &regs))
		return false;
	ok = pci_mmio_lease_address(&regs, &ptr) && *(const volatile uint32_t *)ptr == 1;
	if (!pci_mmio_release(&regs) || !ok)
		return false;
	struct pci_mmio_range range = {
		.physical_page_base = gsm + (uint64_t)(first & ~511U) * 8,
		.resource_offset = (first & 511U) * 8,
		.page_count = ((first & 511U) + count + 511) / 512
	};
	return map_device_range(device, bar, range, count * 8, lease, VMM_WRITE);
}

bool
pci_arl_p_gsm_window(const struct pci_device_lease *device,
	const struct pci_bar_resource *bar, const struct boot_info *boot,
	uint64_t gsm, uint32_t first, size_t count, struct pci_mmio_lease *lease)
{
	return !(first & 511) && first < 524288 && count <= 524288 - first &&
	    (first + count <= ARL_GUC_FIRST_PAGE || first >= ARL_GUC_END_PAGE) &&
	    arl_gsm_map(device, bar, boot, gsm, first, count, lease);
}

/* Only the two GuC slots with one guard entry at either end. The
 * primary firmware slot spans at most 2 MiB below the firmware plane.
 * The lower slot contains signature, log and bounded ADS storage. */
bool
pci_arl_p_guc_window(const struct pci_device_lease *device,
	const struct pci_bar_resource *bar, const struct boot_info *boot,
	uint64_t gsm, uint32_t first, size_t count, struct pci_mmio_lease *lease)
{
	/* Allow aligned subranges only, with both guards inside the reservation. */
	bool data = count >= 276 + 9 + 2 && count <= 276 + 9 + 4096 + 2 &&
	    (arl_guc_range(first, count, ARL_GUC_RSA_GUARD, ARL_GUC_END_PAGE) ||
	    arl_guc_range(first, count, ARL_GUC_ALT_RSA, ARL_GUC_ALT_SPLIT));
	if (!arl_guc_fw_range(first, count) && !data)
		return false;
	return arl_gsm_map(device, bar, boot, gsm, first, count, lease);
}

bool
pci_mmio_map(const struct pci_device_lease *device,
	const struct pci_bar_resource *resource, uint64_t offset, size_t length,
	struct pci_mmio_lease *lease)
{
	return pci_mmio_map_with_flags(device, resource, offset, length, lease,
	    VMM_WRITE);
}

bool
pci_mmio_map_readonly(const struct pci_device_lease *device,
	const struct pci_bar_resource *resource, uint64_t offset, size_t length,
	struct pci_mmio_lease *lease)
{
	return pci_mmio_map_with_flags(device, resource, offset, length, lease, 0);
}

static struct lease_record *
lease_lookup(const struct pci_mmio_lease *lease)
{
	struct lease_record *record;

	if (lease == NULL || lease->slot >= PCI_MMIO_LEASE_SLOTS ||
	    lease->generation == 0)
		return NULL;
	record = &leases[lease->slot];
	return record->active && record->generation == lease->generation ?
	    record : NULL;
}

bool
pci_mmio_lease_address(const struct pci_mmio_lease *lease,
	volatile void **address)
{
	uint64_t flags = spinlock_lock_irqsave(&lease_lock);
	if (lease_lookup(lease) == NULL || address == NULL) {
		spinlock_unlock_irqrestore(&lease_lock, flags);
		return false;
	}
	*address = (volatile void *)(uintptr_t)lease->address;
	spinlock_unlock_irqrestore(&lease_lock, flags);
	return true;
}

bool
pci_mmio_release(struct pci_mmio_lease *lease)
{
	uint64_t flags = spinlock_lock_irqsave(&lease_lock);
	struct lease_record *record = lease_lookup(lease);

	if (record == NULL) {
		spinlock_unlock_irqrestore(&lease_lock, flags);
		return false;
	}
	while (record->released_pages < record->mapped_pages) {
		size_t page = record->released_pages;
		uint64_t unmapped;

		if (!vmm_unmap_page(vmm_kernel_address_space(),
		    record->virtual_base + page * PCI_RESOURCE_PAGE_SIZE, &unmapped) ||
		    unmapped != record->physical_page_base +
		    page * PCI_RESOURCE_PAGE_SIZE) {
			spinlock_unlock_irqrestore(&lease_lock, flags);
			return false;
		}
		record->released_pages++;
	}
	record->active = false;
	pci_device_mmio_drop(&record->device);
	record->device.generation = 0;
	record->device.slot = 0;
	lease->address = 0;
	lease->length = 0;
	lease->generation = 0;
	spinlock_unlock_irqrestore(&lease_lock, flags);
	return true;
}
