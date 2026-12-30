#ifndef SCHED_LOADAVG_H
#define SCHED_LOADAVG_H

#include "abi/sysctl.h"
#include "kernel/timer.h"

// BSP-owned. Average all ticks in each second to include short bursts.
struct load_meter {
	uint64_t sum, average[3];
	unsigned ticks;
};

static inline void
load_sample(struct load_meter *meter, uint64_t runnable)
{
	// round((1 - exp(-1 / seconds)) * 2^24) for 60, 300 and 900 s.
	static const uint32_t weight[3] = {277303, 55831, 18631};
	const uint64_t unit = UINT64_C(1) << 24;

	// Limit input to the whole part of the public 16.16 representation.
	meter->sum += runnable > UINT16_MAX ? UINT16_MAX : runnable;
	if (++meter->ticks < TIMER_TICK_HZ)
		return;
	uint64_t target = meter->sum * unit / TIMER_TICK_HZ;
	meter->sum = 0;
	meter->ticks = 0;
	for (unsigned i = 0; i < 3; i++) {
		uint64_t old = meter->average[i];
		uint64_t gap = target > old ? target - old : old - target;
		uint64_t step = (gap * weight[i] + unit / 2) / unit;
		// Avoid a permanent rounding residue at very low load.
		if (!step && gap)
			step = 1;
		meter->average[i] = target > old ? old + step : old - step;
	}
}

static inline void
load_read(const struct load_meter *meter, struct os_loadavg *out)
{
	out->fscale = 65536;
	for (unsigned i = 0; i < 3; i++)
		out->ldavg[i] = (uint32_t)((meter->average[i] + 128) >> 8);
}

#endif
