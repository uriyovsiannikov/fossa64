// SPDX-License-Identifier: BSD-2-Clause
/* Arrow Lake-P. Register and PTE layout references in README.md. */
#include "display.h"
#include "guc.h"
#include "scanout.h"
#include "kernel/i915.h"
#include "kernel/vmm.h"
#include "arch/x86_64/pci_resource.h"

#define GGC 0x108040U
#define STOLEN_RESERVED 0x1082c0U
#define PCODE_STOLEN_ACCESS 0x138914U
#define GSMBASE 0x108100U
#define DSMBASE 0x1080c0U
#define BASE_MASK 0xfffffffffff00000ULL
#define DSM_BASE (8ULL << 20)
#define PAGE_BYTES 4096ULL
#define PTE_PRESENT 1ULL
#define PTE_LOCAL 2ULL
#define PTE_PAT (3ULL << 52)
#define PTE_ADDR ((1ULL << 46) - PAGE_BYTES)

/* Wa_22018444074. Never fall back to the BAR0 GGTT aperture. */
static bool
direct_allowed(const struct pci_device_lease *claim, const struct pci_bar_resource *bar)
{
#ifndef I915_TEST_MMIO
	uint32_t a = 1, b, c, d;
	__asm__ volatile ("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
	if (c & (1U << 31))
		return false;
#endif
	struct pci_mmio_lease map = {0};
	volatile void *ptr;
	if (!pci_mmio_map_readonly(claim, bar, PCODE_STOLEN_ACCESS, 4, &map))
		return false;
	bool ok = pci_mmio_lease_address(&map, &ptr) && *(const volatile uint32_t *)ptr == 1;
	return pci_mmio_release(&map) && ok;
}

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
 * local PTEs pointing at consecutive GSM-relative offsets.
 * Never follow addresses from individual PTEs. */
const char *
i915_check_ggtt(const struct pci_device_lease *claim,
	const struct pci_bar_resource *mmio, const struct i915_plane *plane,
	bool direct, uint64_t *local, uint64_t *dsm_bytes, uint64_t *reserved, uint32_t *verified, uint64_t *gsm)
{
	struct pci_mmio_lease mapping = {0};
	volatile void *ptr;
	uint64_t bytes = (uint64_t)plane->pitch * plane->height;
	uint64_t pages = (bytes + PAGE_BYTES - 1) / PAGE_BYTES;
	uint64_t first = plane->surface / PAGE_BYTES;
	uint64_t dsm = 0, offset = *local;
	*gsm = 0;
	*dsm_bytes = 0;
	*reserved = 0;
	*verified = 0;
	if (!bytes || (plane->surface | offset) & (PAGE_BYTES - 1) ||
	    offset < DSM_BASE || pages > (1ULL << 20) - first)
		return "invalid GGTT range";
	if (!direct_allowed(claim, mmio))
		return "firmware direct GGTT access unavailable";
	if (!pci_mmio_map_readonly(claim, mmio, GGC, STOLEN_RESERVED - GGC + 4, &mapping))
		return "GGC map failed";
	if (pci_mmio_lease_address(&mapping, &ptr)) {
		const volatile uint32_t *regs = ptr;
		const volatile uint64_t *bases = ptr;
		*gsm = bases[(GSMBASE - GGC) / 8] & BASE_MASK;
		dsm = bases[(DSMBASE - GGC) / 8] & BASE_MASK;
		*dsm_bytes = stolen_bytes(*(volatile const uint16_t *)ptr);
		/* Size encoding in bits 8:7. This is a minimum exclusion
		 * at the top of DSM, not an inventory of firmware users. */
		uint32_t value = regs[(STOLEN_RESERVED - GGC) / 4];
		if (value != UINT32_MAX)
			*reserved = 1ULL << (20 + ((value >> 7) & 3U));
	}
	if (!pci_mmio_release(&mapping))
		return "GGC unmap failed";
	if (*gsm < 0x100000 || *gsm >= (1ULL << 46) - DSM_BASE ||
	    dsm != *gsm + DSM_BASE ||
	    (*gsm < mmio->base + mmio->aperture_size && dsm > mmio->base) ||
	    !vmm_physical_range_mmio_safe(*gsm, DSM_BASE))
		return "invalid direct GGTT region";
	/* The GOP may expose DSM directly instead of its BAR2 alias.
	 * Derive the local PTE address only from the verified GSM/DSM
	 * pair. Never use a CPU physical address as a GGTT offset. */
	if (direct) {
		if (offset < dsm)
			return "physical framebuffer below DSM";
		offset -= *gsm;
	}
	if (!*dsm_bytes || offset - DSM_BASE >= *dsm_bytes ||
	    pages * PAGE_BYTES > *dsm_bytes - (offset - DSM_BASE))
		return "unsupported GGC or framebuffer outside stolen memory";

	if (!*reserved || *reserved >= *dsm_bytes)
		return "invalid stolen memory reservation";
	if (offset - DSM_BASE + pages * PAGE_BYTES > *dsm_bytes - *reserved)
		return "boot framebuffer overlaps reserved stolen memory";

	*local = offset;
	if (!pci_firmware_map_readonly(claim, mmio, *gsm + first * 8,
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

#define GGTT_ENTRIES (1U << 20)
#define CHUNK_ENTRIES 8192U
#define MAX_DSM_PAGES (128U << 8)

static void
count_run(bool empty, uint32_t *run, uint32_t *largest)
{
	*run = empty ? *run + 1 : 0;
	if (*run > *largest)
		*largest = *run;
}

/* The boot firmware may populate only the active plane in GSM. Do not
 * classify a nonzero PTE by its present bit alone. Require reserved bits,
 * and exclude even malformed present entries pointing into the notebook's
 * DSM or low 64 GiB system address space. Never dereference these values. */
static bool
malformed(uint64_t pte)
{
	/* Low attribute bits alone are insufficient evidence. */
	if (pte == UINT64_MAX || !(pte & ~(PTE_ADDR | PTE_PAT | 0xfffULL)))
		return false;
	if (!(pte & PTE_PRESENT))
		return true;
	return (pte & PTE_ADDR) >= ((pte & PTE_LOCAL) ? DSM_BASE + (128ULL << 20) : 64ULL << 30);
}

#define FW_GUARD ARL_GUC_FW_GUARD
#define RSA_GUARD ARL_GUC_RSA_GUARD
_Static_assert(RSA_GUARD == I915_GUC_ADS_BASE / 4096U - I915_GUC_LOG_PAGES - 2,
    "PCI and GuC data reservations must agree");
static uint64_t fw_saved[ARL_GUC_FW_COUNT], rsa_saved[ARL_GUC_END_PAGE - RSA_GUARD];
static uint64_t alt_saved[ARL_GUC_ALT_END - ARL_GUC_ALT_FIRST];
static uint64_t plane_saved[2][8194];
static uint32_t plane_guard[2];
static uint64_t cursor_saved[I915_CURSOR_ENTRIES];
static uint32_t cursor_guard;

const uint64_t *
i915_window_snapshot(unsigned first, size_t count)
{
	if (first && first == cursor_guard && count == I915_CURSOR_ENTRIES)
		return cursor_saved;
	if (first >= ARL_GUC_ALT_FIRST && first < ARL_GUC_ALT_END &&
	    count <= ARL_GUC_ALT_END - first)
		return &alt_saved[first - ARL_GUC_ALT_FIRST];
	if (first >= FW_GUARD && first < FW_GUARD + ARL_GUC_FW_COUNT &&
	    count <= FW_GUARD + ARL_GUC_FW_COUNT - first)
		return &fw_saved[first - FW_GUARD];
	if (first >= RSA_GUARD && first < ARL_GUC_END_PAGE && count <= ARL_GUC_END_PAGE - first)
		return &rsa_saved[first - RSA_GUARD];
	for (unsigned i = 0; i < 2; i++)
		if (first && first == plane_guard[i] && count <= 8194)
			return plane_saved[i];
	return NULL;
}

/* Single-threaded boot only. A missing GGTT reference is not proof of
 * ownership. Never use these counts to allocate or access firmware data. */
static const char *
scan_entries(const struct pci_device_lease *claim, const struct pci_bar_resource *bar,
	uint64_t gsm, uint64_t offset, const struct i915_snapshot *s, struct i915_memory *result, bool presentation)
{
	static uint64_t used[MAX_DSM_PAGES / 64];
	uint32_t run = 0, candidate_run = 0;
	unsigned found = 0, saved = 0, streak = 0;
	bool profile = presentation && s->gt.major == 12 && s->gt.release == 74 &&
	    s->gt.step == 4 && !s->gt.estimated && s->surface == 0xfe600000 &&
	    s->pitch == 12480 && s->height == 2080 && s->verified_pages == 6338 &&
	    s->stolen_bytes == (128ULL << 20) && s->reserved_bytes == (4ULL << 20);
	unsigned next_plane = 65536, tail_run = 0;
	cursor_guard = 0;
	result->scanout_profile = profile;
	plane_guard[0] = plane_guard[1] = 0;
	uint32_t first = s->surface / PAGE_BYTES;
	uint32_t pages = s->stolen_bytes / PAGE_BYTES;
	if (!pages || pages > MAX_DSM_PAGES || s->reserved_bytes >= s->stolen_bytes)
		return "invalid DSM bounds";
	for (unsigned i = 0; i < MAX_DSM_PAGES / 64; i++)
		used[i] = 0;

	for (unsigned base = 0; base < GGTT_ENTRIES; base += CHUNK_ENTRIES) {
		struct pci_mmio_lease map = {0};
		volatile void *ptr;
		if (!pci_firmware_map_readonly(claim, bar, gsm + base * 8,
		    CHUNK_ENTRIES * 8, &map))
			return "GGTT scan mapping failed";
		const char *error = NULL;
		if (!pci_mmio_lease_address(&map, &ptr))
			error = "GGTT scan address unavailable";
		for (unsigned i = 0; !error && i < CHUNK_ENTRIES; i++) {
			uint64_t pte = ((const volatile uint64_t *)ptr)[i];
			unsigned index = base + i;
			bool invalid = malformed(pte);
			result->malformed_pages += invalid;
			if (profile) {
				/* Keep the original values for compare-before-write and
				 * rollback. Zero is already an empty slot. Preserve it
				 * exactly, rejecting all other non-malformed entries. */
				bool eligible = !pte || invalid;
				uint64_t original = eligible ? pte : UINT64_MAX;
				if (index >= ARL_GUC_ALT_FIRST && index < ARL_GUC_ALT_END)
					alt_saved[index - ARL_GUC_ALT_FIRST] = original;
				if (index >= FW_GUARD && index - FW_GUARD < sizeof(fw_saved) / 8)
					fw_saved[index - FW_GUARD] = original;
				if (index >= RSA_GUARD && index < ARL_GUC_END_PAGE)
					rsa_saved[index - RSA_GUARD] = original;
				/* Use only spare PTEs in the last GSM page already leased
				 * for a primary surface. Never displace a scanout candidate. */
				if (saved && !cursor_guard && index < next_plane) {
					if (!eligible)
						tail_run = 0;
					else {
						cursor_saved[tail_run++] = pte;
						if (tail_run == I915_CURSOR_ENTRIES)
							cursor_guard = index + 1 - tail_run;
					}
				} else
					tail_run = 0;
				if (saved < 2 && eligible && index >= next_plane && index < 524288 &&
				    (index < ARL_GUC_FIRST_PAGE || index >= ARL_GUC_END_PAGE)) {
					plane_saved[saved][streak++] = pte;
					if (streak > result->longest_eligible)
						result->longest_eligible = streak;
					if (streak == s->verified_pages + 2) {
						/* Guards may start mid-page. Never share a GSM
						 * page between independent writable leases. */
						next_plane = (index + 512U) & ~511U;
						result->guarded_runs = saved + 1;
						plane_guard[saved++] = index + 1 - streak;
						streak = 0;
					}
				} else {
					streak = 0;
				}
			}
			/* Exclude the null page and nonzero invalid entries. */
			count_run(index && !pte, &run, &result->largest_zero_run);
			/* Restrict candidates to 256 MiB..2 GiB and leave a
			 * zero guard entry on each side. Never claim these here. */
			/* The GuC binds later. Its apparently empty PTEs are
			 * already reserved, including both GSM guard pages. */
			if (found < 2 && index >= 65536 && index < 524288 && !pte &&
			    (index < ARL_GUC_FIRST_PAGE || index >= ARL_GUC_END_PAGE)) {
				/* Start the guard at a GSM page boundary, so two
				 * independently leased windows never alias a page. */
				if ((candidate_run || !(index % 512)) &&
				    ++candidate_run == s->verified_pages + 2) {
					result->candidate[found++] = index - s->verified_pages;
					candidate_run = 0;
				}
			} else {
				candidate_run = 0;
			}
			if (index >= first && index - first < s->verified_pages &&
			    (pte & ~PTE_PAT) != (offset + (index - first) * PAGE_BYTES + 3)) {
				error = "boot GGTT mapping changed";
				break;
			}
			if (!(pte & PTE_PRESENT))
				continue;
			result->mapped_pages++;
			if (!(pte & PTE_LOCAL))
				continue;
			uint64_t addr = pte & PTE_ADDR;
			if ((pte & ~(PTE_ADDR | PTE_PAT | 3ULL)) || addr < DSM_BASE ||
			    addr - DSM_BASE >= s->stolen_bytes) {
				/* The boot surface was checked above. A foreign PTE
				 * occupies its slot regardless of its backing. Never
				 * follow it or infer free DSM from a partial inventory. */
				if (pte == UINT64_MAX) {
					error = "unknown local GGTT mapping (all ones)";
					break;
				}
				result->opaque_local_pages++;
				continue;
			}
			unsigned page = (addr - DSM_BASE) / PAGE_BYTES;
			uint64_t bit = 1ULL << (page % 64);
			if (!(used[page / 64] & bit)) {
				used[page / 64] |= bit;
				result->unique_dsm_pages++;
			}
		}
		if (!pci_mmio_release(&map))
			return "GGTT scan unmap failed";
		if (error)
			return error;
	}
	/* Isolated zeros occur even in otherwise uninitialized GSM on
	 * 7d51. A contiguous cleared range still requires zero-only binding. */
	if (profile && result->largest_zero_run <= 1 && saved == 2 &&
	    result->malformed_pages > GGTT_ENTRIES * 95 / 100 &&
	    result->mapped_pages > 480000 && result->mapped_pages < 570000 &&
	    result->opaque_local_pages > 220000 && result->opaque_local_pages < 290000) {
		result->uninitialized_windows = true;
		result->cursor_guard = cursor_guard;
		for (unsigned i = 0; i < 2; i++)
			result->candidate[i] = plane_guard[i] + 1;
	}
	if (result->opaque_local_pages)
		return NULL;
	run = 0;
	pages -= s->reserved_bytes / PAGE_BYTES;
	for (unsigned page = 0; page < pages; page++)
		count_run(!(used[page / 64] & (1ULL << (page % 64))),
		    &run, &result->largest_unmapped_dsm_run);
	return NULL;
}

void
i915_memory_scan(const struct pci_device_lease *claim, const struct pci_bar_resource *bar,
	uint64_t gsm, uint64_t offset, struct i915_snapshot *s, bool presentation)
{
	struct i915_memory result = {0};
	const char *error = scan_entries(claim, bar, gsm, offset, s, &result, presentation);
	s->memory = error ? (struct i915_memory){.error = error} : result;
}

/* Only the two private copies are writable. No physical mapping survives
 * the call to the buffer trial. The boot probe is single-threaded. */
const char *
i915_memory_trial(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, uint64_t gsm, struct i915_snapshot *s)
{
	static uint64_t copy[2][8192 + 2];
	struct i915_binding windows[2] = {0};
	const uint32_t *start = s->memory.candidate;
	if (!s->verified_pages || s->verified_pages > 8192 || !start[1])
		return "insufficient zero GGTT ranges";
	size_t count = s->verified_pages + 2;
	if (start[0] <= 65536 || start[0] + count > start[1] ||
	    start[1] + count - 1 > 524288 || !direct_allowed(claim, bar))
		return "invalid GGTT trial ranges";
	for (unsigned i = 0; i < 2; i++) {
		uint64_t address = gsm + (start[i] - 1ULL) * 8;
		for (size_t j = 0; j < count;) {
			size_t n = count - j;
			if (n > 4096)
				n = 4096;
			struct pci_mmio_lease map = {0};
			volatile void *ptr;
			if (!pci_firmware_map_readonly(claim, bar, address + j * 8, n * 8, &map))
				return "GGTT trial mapping failed";
			bool ok = pci_mmio_lease_address(&map, &ptr);
			for (size_t k = 0; ok && k < n; k++) {
				copy[i][j + k] = ((const volatile uint64_t *)ptr)[k];
				ok = copy[i][j + k] == 0;
			}
			if (!pci_mmio_release(&map))
				return "GGTT trial unmap failed";
			if (!ok)
				return "GGTT candidate changed or unavailable";
			j += n;
		}
		windows[i].entries = copy[i];
		windows[i].count = count;
	}
	return i915_buffer_test(s->pitch, s->height, windows, false, s);
}

/* Explicit boot-only exercise. Never arm a plane or submit GPU work.
 * The PCI claim stays exclusive until both leases have been dropped. */
const char *
i915_live_trial(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, const struct boot_info *boot,
	uint64_t gsm, const struct i915_snapshot *s)
{
	struct pci_mmio_lease maps[2] = {0};
	struct i915_binding windows[2] = {0};
	const uint32_t *start = s->memory.candidate;
	size_t count = (size_t)s->verified_pages + 2;
	unsigned mapped = 0;
	const char *result = "direct GGTT window unavailable";
	if (!s->refresh_millihz || s->width != 3120 || s->height != 2080 ||
	    !s->verified_pages || count > 8194 || !direct_allowed(claim, bar))
		return "binding requires verified native panel timing and direct GSM";
	if (!start[0] || start[0] + count > start[1])
		return "insufficient guarded GGTT space";
	for (unsigned i = 0; i < 2; i++) {
		volatile void *ptr;
		if (!pci_arl_p_gsm_window(claim, bar, boot, gsm, start[i] - 1, count, &maps[i]))
			goto out;
		mapped++;
		if (!pci_mmio_lease_address(&maps[i], &ptr))
			goto out;
		windows[i].entries = ptr;
		windows[i].count = count;
	}
	result = i915_buffer_test(s->pitch, s->height, windows, true, NULL);
out:
	while (mapped)
		if (!pci_mmio_release(&maps[--mapped]))
			result = "direct GGTT window release failed";
	return result;
}
