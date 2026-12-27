// SPDX-License-Identifier: BSD-2-Clause
#include "kernel/i915.h"
#include "kernel/framebuffer_device.h"
#include "kernel/log.h"
#include "arch/x86_64/pci_resource.h"
#include "display.h"

static struct i915_snapshot snapshot = {.status = "absent or disabled"};

const struct i915_snapshot *
i915_boot_snapshot(void)
{
	return &snapshot;
}

bool
i915_matches(const struct pci_device_info *d)
{
	return d && d->vendor_id == 0x8086 && d->device_id == 0x7d51 &&
	    d->segment == 0 && d->bus == 0 && d->device == 2 && d->function == 0 &&
	    !(d->header_type & 0x7fU) && d->class_code == 3 && d->subclass == 0 &&
	    d->programming_interface == 0;
}

static const char *
probe_display(const struct pci_device_lease *claim, uint64_t offset,
	const struct os_framebuffer_info *fb)
{
	struct pci_bar_resource mmio, aperture;
	struct pci_mmio_lease mapping = {0};
	struct i915_plane plane;
	volatile void *ptr;

	/* Sizing temporarily disables PCI decode. Do this only on explicit
	 * request, before mapping either BAR, while still in early boot. */
	if (!pci_bar_probe_size(claim, 2, &aperture) ||
	    aperture.aperture_size != (256ULL << 20) ||
	    offset >= aperture.aperture_size ||
	    fb->size > aperture.aperture_size - offset ||
	    !pci_bar_probe_size(claim, 0, &mmio) ||
	    mmio.aperture_size != (16ULL << 20))
		return "BAR size or framebuffer range unsupported";
	if (!pci_mmio_map_readonly(claim, &mmio, I915_PLANE_A_BASE,
	    I915_PLANE_LENGTH, &mapping))
		return "display mapping failed";
	bool valid = pci_mmio_lease_address(&mapping, &ptr) &&
	    i915_read_plane_a(ptr, &plane);
	if (!pci_mmio_release(&mapping))
		return "display unmap failed";
	if (!valid)
		return "plane 1A unavailable or unsupported";

	snapshot.width = plane.width;
	snapshot.height = plane.height;
	snapshot.pitch = plane.pitch;
	klog("i915: plane 1A ");
	klog_u64(plane.width);
	klog("x");
	klog_u64(plane.height);
	klog(" pitch=");
	klog_u64(plane.pitch);
	klog(" surface=");
	klog_u64(plane.surface);
	klog("\n");
	if (!i915_layout_matches(&plane, fb))
		return "plane 1A layout differs from boot framebuffer";
	uint64_t dsm_bytes;
	uint32_t verified;
	const char *status = i915_check_ggtt(claim, &mmio, &plane, offset,
	    &dsm_bytes, &verified);
	snapshot.stolen_bytes = dsm_bytes;
	snapshot.verified_pages = verified;
	klog("i915: stolen bytes=");
	klog_u64(dsm_bytes);
	klog(" verified GGTT pages=");
	klog_u64(verified);
	klog("\n");
	return status;
}

void
i915_boot_probe(const struct pci_device_info *d, bool read_display,
	const struct boot_info *boot)
{
	struct pci_bar_resource mmio, aperture;
	struct pci_device_lease claim = {0};
	struct os_framebuffer_info fb;
	uint64_t base, size;

	snapshot = (struct i915_snapshot){.status = "absent or disabled"};
	if (!i915_matches(d))
		return;
	i915_panel_boot(boot, &snapshot.panel);
	klog("i915: Intel Arrow Lake-P [8086:7d51] 0000:00:02.0\n");
	if (!(d->command & 2U) || !pci_bar_decode(d, 0, &mmio) ||
	    !pci_bar_decode(d, 2, &aperture) || mmio.type != PCI_BAR_MEMORY64 ||
	    aperture.type != PCI_BAR_MEMORY64 || !mmio.base || !aperture.base ||
	    !framebuffer_device_info(&fb) || !framebuffer_device_boot_physical(&base, &size) ||
	    base < aperture.base || base - aperture.base >= (256ULL << 20) ||
	    !size || size != fb.size || size > (256ULL << 20) - (base - aperture.base)) {
		snapshot.status = "no compatible boot aperture";
		klog("i915: no compatible boot aperture\n");
		return;
	}
	klog("i915: boot framebuffer offset from BAR2=");
	klog_u64(base - aperture.base);
	klog("\n");
	snapshot.status = "8086:7d51 detected, display probe disabled";
	if (!read_display)
		return;
	if (!pci_device_claim(d, &claim)) {
		snapshot.status = "PCI claim failed";
		klog("i915: PCI claim failed\n");
		return;
	}
	const char *status = probe_display(&claim, base - aperture.base, &fb);
	if (!pci_device_release(&claim))
		status = "PCI release failed";
	snapshot.status = status;
	klog("i915: ");
	klog(status);
	klog("\n");
}
