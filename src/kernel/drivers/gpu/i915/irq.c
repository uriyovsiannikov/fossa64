// SPDX-License-Identifier: BSD-2-Clause
/* Single-tile, pipe A subset of drm-kmod dg1_irq_handler and
 * gen11_display_irq_handler. This driver does not own GT or hotplug. */
#include "kernel/i915.h"
#include "kernel/drm.h"
#include "kernel/timer.h"
#include "arch/x86_64/pci_resource.h"
#include "arch/x86_64/interrupts.h"
#include "arch/x86_64/lapic.h"
#include "i915_reg_defs.h"
#include "upstream/drivers/gpu/drm/i915/i915_reg.h.inc"

#define TILE_BASE 0x190000U
#define DE_BASE 0x44000U
#define ENABLE (1U << 31)
struct irq_state {
	volatile uint32_t *tile, *de;
	uint32_t old_mask, sequence;
	uint64_t count, last_ns;
	bool running, installed;
	const char *status;
};
static struct irq_state irq;

static volatile uint32_t *
reg_ptr(struct irq_state *s, i915_reg_t r)
{
	return r.reg >= TILE_BASE ? s->tile + (r.reg - TILE_BASE) / 4 :
	    s->de + (r.reg - DE_BASE) / 4;
}

static uint32_t
raw_reg_read(void *ctx, i915_reg_t r)
{
	return *reg_ptr(ctx, r);
}

static void
raw_reg_write(void *ctx, i915_reg_t r, uint32_t value)
{
	volatile uint32_t *p = reg_ptr(ctx, r);
#ifdef I915_TEST_MMIO
	/* Emulate W1C indications and the separate master enable bit. */
	if (r.reg == DG1_MSTR_TILE_INTR.reg || r.reg == GEN11_DISPLAY_INT_CTL.reg) {
		*p = (*p & ~ENABLE & ~value) | (value & ENABLE);
		return;
	}
	if (r.reg == GEN11_GFX_MSTR_IRQ.reg || r.reg == GEN8_DE_PIPE_IIR(0).reg) {
		*p &= ~value;
		if (r.reg == GEN8_DE_PIPE_IIR(0).reg && !*p)
			*reg_ptr(ctx, GEN11_DISPLAY_INT_CTL) &= ~GEN11_DE_PIPE_A;
		return;
	}
#endif
	*p = value;
}

#define __iomem
#define unlikely(x) __builtin_expect(!!(x), 0)
#include "upstream/drivers/gpu/drm/i915/i915_irq.c.inc"
#undef unlikely
#undef __iomem

/* The master and display gates were off and pipe IER was zero on entry.
 * Keep the vector registered for late messages even after a failure. */
static void
quiesce(const char *reason)
{
	raw_reg_write(&irq, DG1_MSTR_TILE_INTR, 0);
	raw_reg_write(&irq, GEN11_DISPLAY_INT_CTL, 0);
	raw_reg_write(&irq, GEN8_DE_PIPE_IER(0), 0);
	raw_reg_write(&irq, GEN8_DE_PIPE_IMR(0), irq.old_mask);
	(void)raw_reg_read(&irq, GEN8_DE_PIPE_IMR(0));
	__atomic_store_n(&irq.status, reason, __ATOMIC_RELEASE);
	__atomic_store_n(&irq.running, false, __ATOMIC_RELEASE);
	drm_vblank_signal(false, 0, 0);
}

static struct interrupt_frame *
display_interrupt(struct interrupt_frame *frame)
{
	if (!__atomic_load_n(&irq.running, __ATOMIC_ACQUIRE))
		goto done;
	/* Reject foreign indications before the imported helper acks tile 0. */
	if (raw_reg_read(&irq, DG1_MSTR_TILE_INTR) != (DG1_MSTR_IRQ | DG1_MSTR_TILE(0)) ||
	    dg1_master_intr_disable(&irq) != DG1_MSTR_TILE(0) ||
	    raw_reg_read(&irq, GEN11_GFX_MSTR_IRQ) != GEN11_DISPLAY_IRQ)
		goto stop;
	raw_reg_write(&irq, GEN11_GFX_MSTR_IRQ, GEN11_DISPLAY_IRQ);
	if (raw_reg_read(&irq, GEN11_DISPLAY_INT_CTL) != (ENABLE | GEN11_DE_PIPE_A))
		goto stop;
	raw_reg_write(&irq, GEN11_DISPLAY_INT_CTL, 0);
	if (raw_reg_read(&irq, GEN8_DE_PIPE_IIR(0)) != GEN8_PIPE_VBLANK)
		goto stop;
	raw_reg_write(&irq, GEN8_DE_PIPE_IIR(0), GEN8_PIPE_VBLANK);
	uint32_t seq;
	uint64_t now = timer_monotonic_ns();
	/* A stuck source must not starve the timer or the console. */
	if (!i915_vblank_sequence(&seq)) {
		quiesce("plane changed");
		goto done;
	}
	if (irq.count && (seq == irq.sequence || now - irq.last_ns < 1000000ULL)) {
		quiesce("duplicate or rapid interrupt");
		goto done;
	}
	irq.sequence = seq;
	irq.last_ns = now;
	__atomic_add_fetch(&irq.count, 1, __ATOMIC_RELEASE);
	drm_vblank_signal(true, seq, now);
	raw_reg_write(&irq, GEN11_DISPLAY_INT_CTL, ENABLE);
	dg1_master_intr_enable(&irq);
	(void)raw_reg_read(&irq, DG1_MSTR_TILE_INTR);
	goto done;
stop:
	quiesce("unexpected interrupt source");
done:
	lapic_eoi();
	return frame;
}

/* The BSP timer also catches a silent loss of MSI delivery after boot. */
void
i915_vblank_watchdog(void)
{
	if (__atomic_load_n(&irq.running, __ATOMIC_ACQUIRE) && irq.count >= 2 &&
	    timer_monotonic_ns() - irq.last_ns > 100000000ULL)
		quiesce("delivery lost");
}

const char *
i915_vblank_status(void)
{
	const char *status = __atomic_load_n(&irq.status, __ATOMIC_ACQUIRE);
	return status ? status : "not requested";
}

uint64_t
i915_vblank_count(bool *enabled)
{
	*enabled = __atomic_load_n(&irq.running, __ATOMIC_ACQUIRE);
	return __atomic_load_n(&irq.count, __ATOMIC_ACQUIRE);
}

/* Called once on the BSP after STI. The display owner holds the PCI
 * claim for the rest of the boot. Require a quiescent interrupt tree. */
bool
i915_irq_start(const struct pci_device_lease *owner, const struct pci_bar_resource *bar)
{
	static struct pci_mmio_lease tile_map, de_map;
	volatile void *tile, *de;
	uint32_t sequence;
	if (irq.installed)
		return false;
	irq.status = "preflight or mapping failed";
	if (!timer_tsc_frequency() || lapic_id() >= 255 ||
	    !i915_frame_counter(&sequence) || !pci_arl_p_display_current(owner) ||
	    !pci_mmio_map(owner, bar, TILE_BASE, 0x14, &tile_map))
		return false;
	if (!pci_mmio_map(owner, bar, DE_BASE, 0x410, &de_map))
		goto drop_tile;
	if (!pci_mmio_lease_address(&tile_map, &tile) || !pci_mmio_lease_address(&de_map, &de))
		goto drop;
	irq.tile = tile;
	irq.de = de;
	irq.status = "interrupt tree busy";
	if (raw_reg_read(&irq, DG1_MSTR_TILE_INTR) ||
	    raw_reg_read(&irq, GEN11_GFX_MSTR_IRQ) ||
	    raw_reg_read(&irq, GEN11_DISPLAY_INT_CTL) ||
	    raw_reg_read(&irq, GEN8_DE_PIPE_IER(0)) ||
	    raw_reg_read(&irq, GEN8_DE_PIPE_IIR(0)))
		goto drop;
	irq.status = "vector unavailable";
	if (!interrupt_register_handler(PCI_ARL_DISPLAY_VECTOR, display_interrupt))
		goto drop;
	irq.installed = true;
	irq.old_mask = raw_reg_read(&irq, GEN8_DE_PIPE_IMR(0));
	irq.status = "PCI MSI unavailable";
	if (!pci_arl_p_msi_enable(owner, lapic_id()))
		goto drop;
	raw_reg_write(&irq, GEN8_DE_PIPE_IMR(0), irq.old_mask & ~GEN8_PIPE_VBLANK);
	raw_reg_write(&irq, GEN8_DE_PIPE_IER(0), GEN8_PIPE_VBLANK);
	raw_reg_write(&irq, GEN11_DISPLAY_INT_CTL, ENABLE);
	irq.status = "pipe A";
	__atomic_store_n(&irq.running, true, __ATOMIC_RELEASE);
	dg1_master_intr_enable(&irq);
	uint64_t start = timer_monotonic_ns();
	for (unsigned i = 0; i < 5000000; i++) {
		bool enabled;
		uint64_t count = i915_vblank_count(&enabled);
		if (!enabled || timer_monotonic_ns() - start > 100000000ULL)
			break;
		if (count >= 2)
			return true;
		__asm__ volatile ("pause");
	}
	if (__atomic_load_n(&irq.running, __ATOMIC_ACQUIRE))
		quiesce("startup timeout");
	(void)pci_arl_p_msi_disable(owner);
drop:
	(void)pci_mmio_release(&de_map);
drop_tile:
	(void)pci_mmio_release(&tile_map);
	return false;
}
