// SPDX-License-Identifier: BSD-2-Clause
/* Single-owner firmware staging. Only the pin and load modes keep GGTT mappings. */
#include <string.h>
#include "kernel/boot.h"
#include "arch/x86_64/pci_resource.h"
#include "kernel/vmm.h"
#include "guc.h"
#include "blt.h"
#include "scanout.h"

/* Separate guarded DMA and RSA windows. Both must pass preflight before
 * reset, even when firmware chose a different plane placement. */
/* Search only the saved 7d51 profile. Skip past each protected entry,
 * including either guard. A later change still aborts the whole trial. */
static unsigned
find_guard(unsigned first, unsigned end, unsigned count)
{
	for (unsigned at = first; at < end && count <= end - at;) {
		const uint64_t *saved = i915_window_snapshot(at, count);
		if (!saved)
			break;
		unsigned j = 0;
		while (j < count && saved[j] != UINT64_MAX)
			j++;
		if (j == count)
			return at;
		at += (j / ARL_GUC_STRIDE + 1) * ARL_GUC_STRIDE;
	}
	return 0;
}

static struct i915_guc_upload plan;

static bool
stage_image(const struct i915_buffer *pool, const struct i915_guc_info *g,
    const uint8_t *src, const struct i915_gt_info *gt, const uint8_t *ads, size_t length)
{
	struct i915_guc_prepare *prep = &plan.prep;
	if (!i915_guc_prepare(prep, gt, g->ads_base - I915_GUC_LOG_PAGES * SHM_PAGE_SIZE, g->ads_base, plan.register_bcs) ||
	    prep->writes[5].value != (g->ads_base >> 11))
		return false;
	struct i915_guc_dma *dma = &plan.dma;
	if (!i915_guc_dma_build(dma, g, g->fw_base, g->ads_base - (I915_GUC_LOG_PAGES + 1) * SHM_PAGE_SIZE))
		return false;
	size_t bytes = g->dma_bytes + g->signature_bytes;
	unsigned pages = (bytes + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE;
	unsigned first_ads = pages + 1 + I915_GUC_LOG_PAGES;
	unsigned end = first_ads + i915_guc_ads_pages(g->private_bytes);
	if (pool->pinned != end + (plan.bcs_lrc ? I915_BCS_PAGES : 0) +
	    (plan.ct_base ? I915_GUC_CT_PAGES : 0) ||
	    dma->writes[0].value != g->ads_base - (I915_GUC_LOG_PAGES + 1) * SHM_PAGE_SIZE ||
	    dma->writes[1].value != g->fw_base || dma->writes[2].value ||
	    dma->writes[5].value != g->dma_bytes)
		return false;

	for (unsigned i = 0; i < pool->pinned; i++) {
		uint64_t pte;
		if (!i915_buffer_pte(pool, i, &pte) ||
		    pte != (pool->object->pages[i] | (2ULL << 52) | 1))
			return false;
		uint8_t *dst = (void *)(uintptr_t)(vmm_hhdm_offset() + pool->object->pages[i]);
		if (i > pages) {
			/* Clear log, golden context, null capture and GuC private pages.
			 * The fixed ADS crosses multiple non-contiguous system pages. */
			memset(dst, 0, SHM_PAGE_SIZE);
			if (i >= first_ads && i < end && length) {
				size_t n = length < SHM_PAGE_SIZE ? length : SHM_PAGE_SIZE;
				memcpy(dst, ads, n);
				if (memcmp(dst, ads, n))
					return false;
				length -= n;
				ads += n;
			}
			continue;
		}
		size_t offset = i == pages ? g->dma_bytes : i * SHM_PAGE_SIZE;
		size_t n = bytes - offset;
		if (n > SHM_PAGE_SIZE)
			n = SHM_PAGE_SIZE;
		memcpy(dst, src + offset, n);
		if (n < SHM_PAGE_SIZE)
			memset(dst + n, 0, SHM_PAGE_SIZE - n);
		if (memcmp(dst, src + offset, n))
			return false;
	}
	return !length && (!plan.bcs_lrc || i915_bcs_stage(pool, end, plan.bcs_lrc, gt));
}

static struct i915_buffer pool;

static void
stage(const struct boot_info *boot, struct i915_snapshot *s, enum i915_probe_mode mode)
{
	bool keep = mode != I915_MEMORY;
	bool copy = mode == I915_BCS_COPY || mode == I915_BCS_DAMAGE || mode == I915_BCS_PRESENT;
	bool registration = mode == I915_BCS_REGISTER || copy;
	bool bcs = mode == I915_BCS_PIN || registration;
	bool ct = bcs || mode == I915_GUC_CT;
	struct i915_guc_info *g = &s->guc;
	*g = (struct i915_guc_info){.status = "no module"};
	if (!boot || !boot->i915_guc)
		return;
	if (s->gt.estimated || s->gt.major != 12 || s->gt.release < 70 ||
	    s->gt.release > 74 || s->gt.uc_index != 9) {
		g->status = "unverified GT";
		return;
	}
	const struct limine_file *file = boot->i915_guc;
	const uint8_t *src = file->address;
	if (!i915_guc_parse(src, file->size, g))
		return;

	size_t bytes = g->dma_bytes + g->signature_bytes;
	unsigned count = (bytes + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE;
	unsigned ads_pages = i915_guc_ads_pages(g->private_bytes);
	unsigned extra = bcs ? I915_BCS_PAGES : 0;
	unsigned data = 1 + I915_GUC_LOG_PAGES + ads_pages + extra + (ct ? I915_GUC_CT_PAGES : 0);
	unsigned fw_guard = ARL_GUC_FW_GUARD, rsa_guard = ARL_GUC_RSA_GUARD;
	if (keep && s->memory.uninitialized_windows && ads_pages) {
		fw_guard = find_guard(fw_guard, fw_guard + ARL_GUC_FW_COUNT, count + 2);
		rsa_guard = find_guard(rsa_guard, ARL_GUC_END_PAGE, data + 2);
		if (!fw_guard)
			fw_guard = find_guard(ARL_GUC_ALT_FW, ARL_GUC_ALT_END, count + 2);
		if (!rsa_guard)
			rsa_guard = find_guard(ARL_GUC_ALT_RSA, ARL_GUC_ALT_SPLIT, data + 2);
		if (!fw_guard || !rsa_guard) {
			g->status = !fw_guard ? "no guarded GuC firmware range" : "no guarded GuC data range";
			return;
		}
	}
	g->fw_base = (fw_guard + 1) * SHM_PAGE_SIZE;
	g->ads_base = (rsa_guard + 2 + I915_GUC_LOG_PAGES) * SHM_PAGE_SIZE;
	size_t length;
	const uint8_t *ads = i915_guc_ads_build(&s->gt, g->ads_base, g->private_bytes, &length);
	if (!ads) {
		g->status = "ADS size or GT capabilities unavailable";
		return;
	}
	plan.register_bcs = registration;
	plan.copy_bcs = copy;
	plan.present = mode == I915_BCS_PRESENT;
	plan.damage_bcs = mode == I915_BCS_DAMAGE || mode == I915_BCS_PRESENT;
	plan.bcs_lrc = bcs ? g->ads_base +
	    (ads_pages + I915_BCS_DATA_PAGES) * SHM_PAGE_SIZE : 0;
	plan.ct_base = ct ? g->ads_base + (ads_pages + extra) * SHM_PAGE_SIZE : 0;
	if (!i915_buffer_create(&pool, SHM_PAGE_SIZE, count + data)) {
		g->status = "firmware pin failed";
		return;
	}
	bool copied = stage_image(&pool, g, src, &s->gt, ads, length);
	if (copied && keep && i915_buffer_flush(&pool)) {
		g->staged = true;
		g->status = "firmware staged, upload off";
		return;
	}
	if (!i915_buffer_release(&pool))
		g->status = "firmware release failed";
	else if (!copied || keep)
		g->status = "firmware DMA staging failed";
	else {
		g->staged = true;
		g->status = "DMA setup verified in RAM, upload off";
	}
}

void
i915_guc_trial(const struct boot_info *boot, struct i915_snapshot *s)
{
	stage(boot, s, I915_MEMORY);
}

/* Retain the PCI claim with the two live leases for the lifetime of the
 * boot. Do not expose a hot-unbind path without a GuC shutdown protocol. */
static struct {
	struct pci_device_lease owner;
	struct pci_mmio_lease maps[2];
	struct i915_binding windows[2];
} resident;

void
i915_guc_pin_trial(const struct pci_device_lease *owner, const struct pci_bar_resource *bar,
    const struct boot_info *boot, uint64_t gsm, struct i915_snapshot *s, enum i915_probe_mode mode)
{
	bool bcs = mode == I915_BCS_PIN || mode == I915_BCS_REGISTER ||
	    mode == I915_BCS_COPY || mode == I915_BCS_DAMAGE || mode == I915_BCS_PRESENT;
	bool ct = bcs || mode == I915_GUC_CT, load = ct || mode == I915_GUC_LOAD;
	struct i915_guc_info *g = &s->guc;
	stage(boot, s, mode);
	if (bcs)
		g->bcs_status = "skipped, binding unavailable";
	if (ct)
		g->ct_status = "skipped, authenticated boot required";
	if (load)
		g->upload_status = "skipped, prerequisites unavailable";
	g->pin_status = "skipped, staging failed";
	if (!g->staged)
		return;
	const uint32_t first[] = {g->fw_base / SHM_PAGE_SIZE - 1, g->ads_base / SHM_PAGE_SIZE - I915_GUC_LOG_PAGES - 2};
	unsigned fw = (g->dma_bytes + g->signature_bytes + SHM_PAGE_SIZE - 1) / SHM_PAGE_SIZE;
	g->pin_status = "GGTT mapping unavailable";
	for (unsigned i = 0; i < 2; i++) {
		struct i915_binding *w = &resident.windows[i];
		volatile void *ptr;
		w->count = (i ? pool.pinned - fw : fw) + 2;
		if (!pci_arl_p_guc_window(owner, bar, boot, gsm, first[i], w->count, &resident.maps[i]) ||
		    !pci_mmio_lease_address(&resident.maps[i], &ptr))
			goto out;
		w->entries = ptr;
		/* Avoid even resetting the GuC on a pre-existing mapping. */
		w->original = s->memory.uninitialized_windows ?
		    i915_window_snapshot(first[i], w->count) : NULL;
		if ((s->memory.uninitialized_windows && !w->original) ||
		    !i915_window_unchanged(w)) {
			g->pin_status = i ? "GGTT data changed or occupied" : "GGTT firmware changed or occupied";
			goto out;
		}
	}
	g->pin_status = "skipped, reset unconfirmed";
	i915_wopcm_probe(owner, bar, s, true, &pool, resident.windows, load ? &plan : NULL);
out:
	if (pool.bound) {
		if (resident.windows[0].installed != fw ||
		    resident.windows[1].installed != pool.pinned - fw)
			g->pin_status = "rollback conflict, pins retained";
		resident.owner = *owner;
		g->retained = true;
		return;
	}
	for (unsigned i = 2; i-- > 0;)
		if (resident.maps[i].generation && !pci_mmio_release(&resident.maps[i])) {
			g->pin_status = "GGTT lease release failed";
			resident.owner = *owner;
			g->retained = true;
		}
	if (!i915_buffer_release(&pool))
		g->pin_status = "firmware release failed";
}
