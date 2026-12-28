// SPDX-License-Identifier: BSD-2-Clause
/* Firmware-owned PPS0, transcoder A and DDI A on Arrow Lake-P. */
#include "kernel/i915.h"
#include "arch/x86_64/pci_resource.h"
#include "display.h"

#define PP_STATUS 0xc7200U
#define TRANS_CONF 0x70008U
#define TRANS_BASE 0x60000U
#define PIPE_A_SRC 0x6001cU
#define SCALER_1A_CTL 0x68180U
#define SCALER_2A_CTL 0x68280U
#define DDI_FUNC 0x400U
#define VRR_CTL 0x420U
#define PSR_CTL 0x800U
#define PSR2_CTL 0x900U
#define ENABLED (1U << 31)
#define ACTIVE (1U << 30)
#define INTERLACE (3U << 21)
#define PORT_MASK (15U << 27)
#define PORT_A (1U << 27)
#define MODE_MASK (7U << 24)
#define DP_SST (2U << 24)

static bool
sample(const struct pci_device_lease *claim, const struct pci_bar_resource *bar,
	uint32_t offset, uint32_t *value)
{
	struct pci_mmio_lease map = {0};
	volatile void *ptr;
	if (!pci_mmio_map_readonly(claim, bar, offset, 4, &map))
		return false;
	bool ok = pci_mmio_lease_address(&map, &ptr);
	if (ok)
		*value = *(const volatile uint32_t *)ptr;
	return pci_mmio_release(&map) && ok && *value != UINT32_MAX;
}

/* Only publish fixed scanout timing for a 1:1 firmware configuration.
 * Leave link discovery and AUX diagnostics available on scaled outputs. */
const char *
i915_check_pipe_a(const struct pci_device_lease *claim,
	const struct pci_bar_resource *bar, const struct i915_link *link)
{
	uint32_t src, first, second;
	if (!sample(claim, bar, PIPE_A_SRC, &src))
		return "pipe source unavailable";
	if ((src >> 16) + 1 != link->h.active ||
	    (src & 0xffffU) + 1 != link->v.active)
		return "pipe source differs from active timing";
	if (!sample(claim, bar, SCALER_1A_CTL, &first) ||
	    !sample(claim, bar, SCALER_2A_CTL, &second))
		return "pipe scaler state unavailable";
	if ((first | second) & ENABLED)
		return "pipe scaler enabled";
	return NULL;
}

static bool
axis(struct i915_axis *a, uint32_t total, uint32_t sync, bool positive)
{
	a->active = (total & 0xffffU) + 1;
	a->total = (total >> 16) + 1;
	a->sync_start = (sync & 0xffffU) + 1;
	a->sync_end = (sync >> 16) + 1;
	a->positive = positive;
	return a->active < a->sync_start && a->sync_start < a->sync_end &&
	    a->sync_end <= a->total && a->total <= UINT16_MAX;
}

static bool
same(const struct i915_axis *a, const struct i915_axis *b)
{
	return a->active == b->active && a->total == b->total &&
	    a->sync_start == b->sync_start && a->sync_end == b->sync_end &&
	    a->positive == b->positive;
}

static bool
timings(const volatile uint32_t *regs, struct i915_link *link)
{
	uint32_t ddi = regs[DDI_FUNC / 4];
	unsigned lanes = ((ddi >> 1) & 7U) + 1;
	if ((ddi & (ENABLED | PORT_MASK | MODE_MASK)) != (ENABLED | PORT_A | DP_SST) ||
	    (lanes != 1 && lanes != 2 && lanes != 4))
		return false;
	if (!axis(&link->h, regs[0], regs[2], ddi & (1U << 16)) ||
	    !axis(&link->v, regs[3], regs[5], ddi & (1U << 17)) ||
	    regs[DDI_FUNC / 4] != ddi)
		return false;
	uint32_t psr = regs[PSR_CTL / 4], psr2 = regs[PSR2_CTL / 4];
	uint32_t vrr = regs[VRR_CTL / 4];
	if (psr == UINT32_MAX || psr2 == UINT32_MAX || vrr == UINT32_MAX)
		return false;
	link->psr = (psr & ENABLED) != 0;
	link->psr2 = (psr2 & ENABLED) != 0;
	link->vrr = (vrr & ENABLED) != 0;
	link->m = regs[0x40 / 4] & 0xffffffU;
	link->n = regs[0x44 / 4] & 0xffffffU;
	static const uint8_t bpc[8] = {8, 10, 6, 12};
	link->bpc = bpc[(ddi >> 20) & 7U];
	link->lanes = lanes;
	return true;
}

const char *
i915_link_read(const struct pci_device_lease *claim, const struct pci_bar_resource *bar,
	const struct i915_vbt *vbt, const struct i915_panel *panel, bool live_only, struct i915_link *link)
{
	struct pci_mmio_lease map = {0};
	volatile void *ptr;
	uint32_t power, conf, check;
	struct i915_link result = {0};
	*link = result;
	/* With no OpRegion the fixed panel profile permits readback only.
	 * Do not fabricate a VBT route or grant AUX access. */
	if (!live_only && (vbt->edp_count != 1 || vbt->port != 10 || vbt->aux != 0x40))
		return "no unique eDP route on DDI A / AUX A";
	if (!sample(claim, bar, PP_STATUS, &power))
		return "PPS0 unavailable";
	/* PP_ON, no sequencing, ON_IDLE. */
	if ((power & 0xb000000fU) != 0x80000008U)
		return "PPS0 off or transitioning";
	if (!sample(claim, bar, TRANS_CONF, &conf) ||
	    (conf & (ENABLED | ACTIVE | INTERLACE)) != (ENABLED | ACTIVE))
		return "transcoder A inactive or interlaced";
	if (!pci_mmio_map_readonly(claim, bar, TRANS_BASE, PSR2_CTL + 4, &map))
		return "transcoder mapping failed";
	bool valid = pci_mmio_lease_address(&map, &ptr) && timings(ptr, &result);
	if (!pci_mmio_release(&map))
		return "transcoder unmap failed";
	if (!valid)
		return "unsupported DDI A route or timings";
	if (!sample(claim, bar, TRANS_CONF, &check) || check != conf ||
	    !sample(claim, bar, PP_STATUS, &check) || check != power)
		return "display state changed";
	for (unsigned i = 0; i < panel->count; i++) {
		const struct i915_mode *m = &panel->modes[i];
		if (same(&m->h, &result.h) && same(&m->v, &result.v)) {
			result.edid_index = i + 1;
			break;
		}
	}
	if ((live_only || vbt->checksum_bad) && (!result.edid_index || result.lanes != 4 ||
	    result.h.active != 3120 || result.v.active != 2080))
		return live_only ? "no VBT and live panel timing unconfirmed" :
		    "VBT checksum invalid and live panel timing unconfirmed";
	*link = result;
	if (live_only)
		return "no VBT, live DDI A matches panel timing, AUX disabled";
	return vbt->checksum_bad ? "VBT checksum invalid, live DDI A matches panel timing" :
	    "PPS0 on, transcoder A to DDI A (DP SST)";
}
