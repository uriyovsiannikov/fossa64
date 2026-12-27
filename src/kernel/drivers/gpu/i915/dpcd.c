// SPDX-License-Identifier: BSD-2-Clause
#include "aux.h"
#include "display.h"
#include "arch/x86_64/pci_resource.h"
#include "kernel/timer.h"

#include "display/intel_dp_aux_regs.h"

static uint32_t
read_reg(void *ctx, unsigned reg)
{
	return ((volatile uint32_t *)ctx)[reg];
}

static void
write_reg(void *ctx, unsigned reg, uint32_t value)
{
	((volatile uint32_t *)ctx)[reg] = value;
}

static uint64_t
now(void *ctx)
{
	(void)ctx;
	return timer_monotonic_ns();
}

static const char *
failure(enum i915_aux_result error)
{
	switch (error) {
	case AUX_BUSY: return "channel busy or pending firmware status";
	case AUX_TIMEOUT: return "receiver timeout";
	case AUX_RECEIVE: return "receive error";
	case AUX_DEFER: return "receiver deferred repeatedly";
	case AUX_NACK: return "receiver NACK";
	case AUX_MALFORMED: return "invalid reply";
	case AUX_POWER: return "power unavailable";
	case AUX_CLOCK: return "timer unavailable";
	case AUX_STUCK: return "controller stuck, power left unchanged";
	case AUX_RESTORE: return "power request restore failed";
	default: return "unknown AUX error";
	}
}

const char *
i915_dpcd_read(const struct i915_aux_io *io, unsigned lanes, struct i915_sink *sink)
{
	uint8_t caps[16], config[2];
	*sink = (struct i915_sink){0};
	enum i915_aux_result err = i915_aux_read(io, 0, caps, sizeof(caps));
	if (err != AUX_OK)
		return failure(err);
	if (caps[14] & 0x80) {
		uint8_t revision = caps[0];
		err = i915_aux_read(io, 0x2200, caps, sizeof(caps));
		if (err != AUX_OK)
			return failure(err);
		if (caps[0] < revision)
			return "invalid extended capabilities";
	}
	unsigned max_lanes = caps[2] & 31;
	if (caps[0] < 0x10 || caps[0] > 0x21 ||
	    (max_lanes != 1 && max_lanes != 2 && max_lanes != 4))
		return "invalid receiver capabilities";
	err = i915_aux_read(io, 0x100, config, sizeof(config));
	if (err != AUX_OK)
		return failure(err);
	if ((lanes != 1 && lanes != 2 && lanes != 4) ||
	    (config[1] & 15) != lanes || lanes > max_lanes)
		return "receiver and DDI lane counts disagree";

	uint32_t rate;
	switch (config[0]) {
	case 0x06: case 0x0a: case 0x14: case 0x1e:
		rate = config[0] * 270000U;
		break;
	case 0: {
		/* eDP 1.4 rate table entries are in units of 200 kbit/s. */
		uint8_t index, entry[2];
		err = i915_aux_read(io, 0x115, &index, 1);
		if (err != AUX_OK)
			return failure(err);
		err = i915_aux_read(io, 0x10 + 2 * (index & 7), entry, 2);
		if (err != AUX_OK)
			return failure(err);
		rate = (entry[0] | ((uint32_t)entry[1] << 8)) * 200U;
		if (rate < 1620000 || rate > 8100000)
			return "unsupported eDP link rate";
		break;
	}
	default: return "unsupported link encoding";
	}
	*sink = (struct i915_sink){
		.revision = caps[0], .max_lanes = max_lanes, .lane_kbps = rate,
		/* 8b/10b upper bound before FEC and secondary packets. */
		.payload_kbps = rate * lanes * 8U / 10U,
	};
	/* Optional DSC reads must not discard a valid link configuration. */
	if (caps[0] >= 0x14) {
		uint8_t value;
		err = i915_aux_read(io, 0x060, &value, 1);
		if (err != AUX_OK)
			return failure(err);
		if (!(value & 1)) {
			sink->dsc = I915_DSC_UNSUPPORTED;
		} else {
			err = i915_aux_read(io, 0x160, &value, 1);
			if (err != AUX_OK)
				return failure(err);
			sink->dsc = (value & 1) ? I915_DSC_ON : I915_DSC_OFF;
		}
	}
	return "receiver configuration read";
}

/* For 8b/10b SST, LINK_M/N relates pixel clock to the per-lane
 * symbol clock. These are nominal programmed timings, not vblank samples. */
static void
link_clock(struct i915_snapshot *snapshot)
{
	struct i915_link *link = &snapshot->link;
	if (!link->m || !link->n || !link->h.total || !link->v.total)
		return;
	uint64_t numerator = (uint64_t)link->m * snapshot->sink.lane_kbps;
	uint64_t denominator = 10ULL * link->n;
	uint64_t khz = (numerator + denominator / 2) / denominator;
	if (!khz || khz > UINT32_MAX)
		return;
	uint64_t pixels = (uint64_t)link->h.total * link->v.total;
	uint64_t rate = (khz * 1000000ULL + pixels / 2) / pixels;
	if (rate < 1000 || rate > 1000000)
		return;
	link->clock_khz = khz;
	link->millihz = rate;
}

const char *
i915_aux_probe(const struct pci_device_lease *claim, const struct pci_bar_resource *bar,
	struct i915_snapshot *snapshot)
{
	struct pci_mmio_lease map = {0};
	volatile void *ptr;
	if (!snapshot->link.lanes)
		return "skipped, no verified active DDI A";
	/* Firmware PSR can issue asynchronous transactions on this same
	 * channel. Do not disturb it or attempt AUX ownership in that case. */
	if (snapshot->link.psr || snapshot->link.psr2)
		return "skipped, panel self-refresh owns AUX A";
	if (!timer_tsc_frequency())
		return "skipped, no calibrated TSC";
	if (!pci_mmio_map(claim, bar, _DPA_AUX_CH_CTL, 6 * sizeof(uint32_t), &map))
		return "AUX A mapping failed";
	const char *status = "AUX A address unavailable";
	if (pci_mmio_lease_address(&map, &ptr)) {
		const struct i915_aux_io io = {
			.ctx = (void *)ptr, .read = read_reg, .write = write_reg, .now_ns = now,
		};
		status = i915_dpcd_read(&io, snapshot->link.lanes, &snapshot->sink);
	}
	if (!pci_mmio_release(&map))
		return "AUX A unmap failed";
	if (snapshot->sink.lane_kbps)
		link_clock(snapshot);
	return status;
}
