// SPDX-License-Identifier: BSD-2-Clause
#include "kernel/i915.h"
#include "kernel/boot.h"
#include "kernel/framebuffer_device.h"
#include "kernel/log.h"
#include "arch/x86_64/pci_resource.h"
#include "display.h"
#include "scanout.h"
#include "aux.h"
#include "guc.h"
#include <drm/intel/i915_pciids.h>

static struct i915_snapshot snapshot = {.status = "absent or disabled"};

const struct i915_snapshot *
i915_boot_snapshot(void)
{
	return &snapshot;
}

bool
i915_matches(const struct pci_device_info *d)
{
	/* Keep the board allowlist narrower than the upstream family. */
#define ARL_ID(id) id
	static const uint16_t arl_h[] = { INTEL_ARL_H_IDS(ARL_ID) };
#undef ARL_ID
	if (!d || d->vendor_id != 0x8086 || d->device_id != 0x7d51)
		return false;
	bool supported = false;
	for (size_t i = 0; i < sizeof(arl_h) / sizeof(*arl_h); i++)
		supported |= arl_h[i] == d->device_id;
	return supported && d->segment == 0 && d->bus == 0 && d->device == 2 && d->function == 0 &&
	    !(d->header_type & 0x7fU) && d->class_code == 3 && d->subclass == 0 &&
	    d->programming_interface == 0;
}

static const char *
read_plane(const struct pci_device_lease *claim, const struct pci_bar_resource *mmio,
	struct i915_plane *plane)
{
	struct pci_mmio_lease mapping = {0};
	volatile void *ptr;

	if (!pci_mmio_map_readonly(claim, mmio, I915_PLANE_A_BASE,
	    I915_PLANE_LENGTH, &mapping))
		return "display mapping failed";
	bool valid = pci_mmio_lease_address(&mapping, &ptr) &&
	    i915_read_plane_a(ptr, plane);
	if (!pci_mmio_release(&mapping))
		return "display unmap failed";
	if (!valid)
		return "plane 1A inactive, changing or unsupported";
	return NULL;
}

static void
log_stage(const char *stage, const char *status)
{
	if (!status)
		return;
	klog("i915: ");
	klog(stage);
	klog(" ");
	klog(status);
	klog("\n");
}

static void
log_probe(void)
{
	const struct i915_guc_info *g = &snapshot.guc;
	log_stage("eDP", snapshot.link_status);
	log_stage("pipe A", snapshot.frame_status);
	log_stage("GGTT", snapshot.memory.error);
	if (snapshot.memory.opaque_local_pages) {
		klog("i915: GGTT foreign local entries left occupied=");
		klog_u64(snapshot.memory.opaque_local_pages);
		klog("\n");
	}
	log_stage("GuC", g->status);
	log_stage("WOPCM", g->wopcm_status);
	log_stage("reset", g->reset_status);
	log_stage("pin", g->pin_status);
	log_stage("upload", g->upload_status);
	log_stage("firmware", g->observed_load);
	if (g->observed_load) {
		klog("i915: bootrom=");
		klog_u64(g->bootrom);
		klog(" ukernel=");
		klog_u64(g->ukernel);
		klog(" auth=");
		klog_u64(g->auth);
		klog("\n");
	}
	log_stage("CT", g->ct_status);
	if (g->ct_status) {
		klog("i915: CT acknowledgements=");
		klog_u64(g->ct_acked);
		klog(" reply=");
		klog_u64(g->ct_reply);
		klog("\n");
	}
	log_stage("CT exchange", g->ct_exchange);
	if (g->ct_boot.polls) {
		klog("i915: CT after log H2G head/tail/status=");
		klog_u64(g->ct_boot.tx_head);
		klog("/");
		klog_u64(g->ct_boot.tx_tail);
		klog("/");
		klog_u64(g->ct_boot.tx_status);
		klog(" G2H=");
		klog_u64(g->ct_boot.rx_head);
		klog("/");
		klog_u64(g->ct_boot.rx_tail);
		klog("/");
		klog_u64(g->ct_boot.rx_status);
		klog(" polls=");
		klog_u64(g->ct_boot.polls);
		klog("\n");
		if (g->ct_boot.rx_tail > 2) {
			klog("i915: pending CT header=");
			klog_u64(g->ct_boot.header);
			klog(" HXG=");
			klog_u64(g->ct_boot.hxg);
			klog("\n");
		}
	}
	log_stage("BCS0 boot context", g->bcs_status);
	log_stage("BCS0 copy", g->copy_status);
	if (g->bcs_status) {
		klog("i915: BCS0 verified batches=");
		klog_u64(g->copies_verified);
		klog(g->retained ? " pins retained\n" : " no retained pins\n");
	}
}

/* The notebook-specific GSM filter excludes every system address
 * below 64 GiB. Never apply it to a machine with RAM above that bound. */
static bool
low_ram_profile(const struct boot_info *boot)
{
	const uint64_t limit = 64ULL << 30;
	if (!boot || !boot->memmap || !boot->memmap->entry_count)
		return false;
	for (uint64_t i = 0; i < boot->memmap->entry_count; i++) {
		const struct limine_memmap_entry *e = boot->memmap->entries[i];
		if (!e)
			return false;
		if (e->type == LIMINE_MEMMAP_RESERVED || e->type == LIMINE_MEMMAP_RESERVED_MAPPED)
			continue;
		if (e->base >= limit || e->length > limit - e->base)
			return false;
	}
	return true;
}

static const char *
probe_display(const struct boot_info *boot, const struct pci_device_lease *claim,
	bool direct, uint64_t offset, enum i915_probe_mode mode,
	const struct os_framebuffer_info *fb)
{
	struct pci_bar_resource mmio;
	struct i915_plane plane;

	if (!pci_arl_p_display_bar(claim, &mmio))
		return "unsupported board or display BAR layout";
	i915_gt_probe(claim, &mmio, &snapshot.gt);
	if (mode == I915_BCS_PRESENT) {
		klog("i915: GT IP=");
		klog_u64(snapshot.gt.major);
		klog(".");
		klog_u64(snapshot.gt.release);
		klog(" step=");
		klog_u64(snapshot.gt.step);
		klog(" doorbells/SQIDI=");
		klog_u64(snapshot.gt.doorbells_per_sqidi);
		klog(snapshot.gt.estimated ? " estimated\n" : "\n");
	}
	i915_vbt_boot(boot, &snapshot.vbt);
	if (mode == I915_BCS_PRESENT) {
		klog("i915: VBT BDB=");
		klog_u64(snapshot.vbt.version);
		klog(" panel timings=");
		klog_u64(snapshot.panel.count);
		klog(snapshot.vbt.checksum_bad ? " VBT checksum invalid, AUX disabled\n" : "\n");
	}
	if (snapshot.vbt.checksum_bad && mode != I915_BCS_PRESENT)
		snapshot.link_status = "VBT checksum invalid, AUX disabled";
	else
		snapshot.link_status = i915_link_read(claim, &mmio, &snapshot.vbt,
		    &snapshot.panel, mode == I915_BCS_PRESENT && !snapshot.vbt.version &&
		    snapshot.panel.from_module && snapshot.gt.major == 12 &&
		    snapshot.gt.release == 74 && snapshot.gt.step == 4 && !snapshot.gt.estimated,
		    &snapshot.link);
	if (mode == I915_AUX)
		snapshot.aux_status = i915_aux_probe(claim, &mmio, &snapshot);
	const char *error = read_plane(claim, &mmio, &plane);
	if (error)
		return error;

	snapshot.width = plane.width;
	snapshot.height = plane.height;
	snapshot.pitch = plane.pitch;
	snapshot.surface = plane.surface;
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
	uint64_t dsm_bytes, gsm;
	uint32_t verified;
	const char *status = i915_check_ggtt(claim, &mmio, &plane, direct, &offset,
	    &dsm_bytes, &snapshot.reserved_bytes, &verified, &gsm);
	if (direct && verified && (uint64_t)verified * 4096 >= (uint64_t)plane.pitch * plane.height)
		klog("i915: physical GOP framebuffer verified through DSM and GGTT\n");
	snapshot.stolen_bytes = dsm_bytes;
	snapshot.verified_pages = verified;
	bool complete = verified && (uint64_t)verified * 4096 >= (uint64_t)plane.pitch * plane.height;
	bool pin = mode == I915_GUC_PIN || mode == I915_GUC_LOAD || mode == I915_GUC_CT ||
	    mode == I915_BCS_PIN || mode == I915_BCS_REGISTER || mode == I915_BCS_COPY ||
	    mode == I915_BCS_DAMAGE || mode == I915_BCS_PRESENT;
	bool inspect_guc = mode == I915_WOPCM || mode == I915_GUC_RESET || pin;
	if ((mode == I915_MEMORY || inspect_guc || mode == I915_BIND || mode == I915_FLIP) && complete) {
		if (mode == I915_BCS_PRESENT)
			klog("i915: checking boot surface and scanning GGTT\n");
		i915_memory_scan(claim, &mmio, gsm, offset, &snapshot,
		    mode == I915_BCS_PRESENT && direct && low_ram_profile(boot));
		if (snapshot.memory.error) {
			snapshot.verified_pages = 0;
			return "memory scan incomplete";
		}
	}
	if (snapshot.link.lanes && complete &&
	    plane.width == snapshot.link.h.active && plane.height == snapshot.link.v.active)
		snapshot.frame_status = i915_frame_sample(claim, &mmio, &snapshot);
	/* GGTT traversal and sampling may span several vblanks. */
	if (complete) {
		struct i915_plane current;
		error = read_plane(claim, &mmio, &current);
		if (error || plane.surface != current.surface || !i915_layout_matches(&current, fb) ||
		    (mode == I915_BCS_PRESENT && plane.flip_compatible != current.flip_compatible)) {
			snapshot.memory = (struct i915_memory){0};
			snapshot.verified_pages = 0;
			snapshot.refresh_millihz = snapshot.measured_millihz = 0;
			snapshot.frame_status = NULL;
			return error ? error : "plane 1A changed during verification";
		}
	}
	if (mode == I915_BCS_PRESENT && complete && !plane.flip_compatible)
		return "skipped before reset, unsupported plane order, keying or async flip";
	if ((mode == I915_FLIP || mode == I915_BCS_PRESENT) && complete && snapshot.refresh_millihz)
		snapshot.memory.flip_gsm = gsm;
	if (mode == I915_BIND && complete)
		snapshot.memory.buffer_status = i915_live_trial(claim, &mmio, boot, gsm, &snapshot);
	if (mode == I915_BCS_PRESENT && complete) {
		klog("i915: GGTT malformed entries=");
		klog_u64(snapshot.memory.malformed_pages);
		klog(" nonzero windows=");
		klog_u64(snapshot.memory.uninitialized_windows);
		klog(" DMA ready=");
		klog_u64(pci_arl_p_display_current(claim));
		klog("\n");
		klog("i915: cadence mHz=");
		klog_u64(snapshot.measured_millihz);
		klog(" PSR=");
		klog_u64(snapshot.link.psr);
		klog(" PSR2=");
		klog_u64(snapshot.link.psr2);
		klog(" VRR=");
		klog_u64(snapshot.link.vrr);
		klog(" scanout slots=");
		klog_u64(!!snapshot.memory.candidate[0] + !!snapshot.memory.candidate[1]);
		klog("\n");
		/* Do not reset a controller for a display we cannot drive.
		 * The live path allocates its own pair and runs a real copy
		 * test, so skip the separate 50 MiB offline buffer exercise. */
		const char *skip = NULL;
		if (!snapshot.refresh_millihz)
			skip = "skipped before reset, panel cadence unverified";
		else if (plane.width != 3120 || plane.height != 2080)
			skip = "skipped before reset, unsupported plane dimensions";
		else if (!snapshot.memory.candidate[1])
			skip = "skipped before reset, missing GGTT scanout pair";
		else if (!pci_arl_p_display_current(claim))
			skip = "skipped before reset, PCI ownership or DMA unavailable";
		if (skip) {
			snapshot.memory.flip_gsm = 0;
			snapshot.guc.status = skip;
			return skip;
		}
		klog("i915: staging GuC, ADS, CT and private BCS0 page tables\n");
		i915_guc_pin_trial(claim, &mmio, boot, gsm, &snapshot, mode);
	} else if ((mode == I915_MEMORY || inspect_guc) && complete) {
		snapshot.memory.buffer_status = i915_memory_trial(claim, &mmio, gsm, &snapshot);
		if (pin) {
			i915_guc_pin_trial(claim, &mmio, boot, gsm, &snapshot, mode);
		} else {
			i915_guc_trial(boot, &snapshot);
			if (inspect_guc)
				i915_wopcm_probe(claim, &mmio, &snapshot, mode == I915_GUC_RESET, NULL, NULL, NULL);
		}
	}
	klog("i915: stolen bytes=");
	klog_u64(dsm_bytes);
	klog(" verified GGTT pages=");
	klog_u64(verified);
	klog("\n");
	return status;
}

void
i915_boot_probe(const struct pci_device_info *d, enum i915_probe_mode mode,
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
	if (mode == I915_BCS_PRESENT && !snapshot.panel.count && boot && boot->i915_edid) {
		const struct limine_file *file = boot->i915_edid;
		snapshot.panel.from_module = file->size == 256 &&
		    i915_panel_parse(file->address, file->size, &snapshot.panel);
		klog(snapshot.panel.from_module ? "i915: using panel EDID module\n" :
		    "i915: rejected panel EDID module\n");
	}
	klog("i915: Intel Arrow Lake-P [8086:7d51] 0000:00:02.0\n");
	const uint64_t span = 256ULL << 20;
	const char *error = NULL;
	if (!(d->command & 2U))
		error = "PCI memory decoding disabled";
	else if (!pci_bar_decode(d, 0, &mmio) || mmio.type != PCI_BAR_MEMORY64 || !mmio.base)
		error = "invalid display BAR0";
	else if (!pci_bar_decode(d, 2, &aperture) || aperture.type != PCI_BAR_MEMORY64 ||
	    !aperture.base || aperture.base > UINT64_MAX - span)
		error = "invalid graphics BAR2";
	else if (!framebuffer_device_info(&fb) || !framebuffer_device_boot_physical(&base, &size))
		error = "boot framebuffer address unavailable";
	else if (!size || size != fb.size || size > span || base > UINT64_MAX - size)
		error = "invalid boot framebuffer span";
	else if (base < aperture.base + span && base + size > aperture.base &&
	    (base < aperture.base || base + size > aperture.base + span))
		error = "boot framebuffer crosses BAR2 boundary";
	if (error) {
		snapshot.status = error;
		log_stage("probe", error);
		return;
	}
	bool direct = base < aperture.base || base >= aperture.base + span;
	uint64_t offset = direct ? base : base - aperture.base;
	klog(direct ? "i915: checking physical GOP framebuffer against DSM, bytes=" :
	    "i915: checking BAR2 framebuffer, bytes=");
	klog_u64(size);
	klog("\n");
	snapshot.status = "8086:7d51 detected, display probe disabled";
	if (mode == I915_IDENTIFY)
		return;
	if (!pci_device_claim(d, &claim)) {
		snapshot.status = "PCI claim failed";
		klog("i915: PCI claim failed\n");
		return;
	}
	const char *status = probe_display(boot, &claim, direct, offset, mode, &fb);
	if (!snapshot.guc.retained && !pci_device_release(&claim)) {
		status = "PCI release failed";
		snapshot.refresh_millihz = 0;
	} else if (snapshot.refresh_millihz) {
		framebuffer_device_set_refresh(snapshot.refresh_millihz);
	}
	snapshot.status = status;
	if (mode == I915_BCS_PRESENT)
		log_probe();
	klog("i915: ");
	klog(status);
	klog("\n");
}
