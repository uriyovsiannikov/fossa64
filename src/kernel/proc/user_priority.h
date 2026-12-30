#ifndef PROC_USER_PRIORITY_H
#define PROC_USER_PRIORITY_H

#include "kernel/timer.h"

// Owned by the CPU holding the execution context, including across migration.
struct user_usage {
	uint64_t last_run, epoch;
	unsigned recent;
};

static inline struct user_usage
user_usage_start(uint64_t now)
{
	return (struct user_usage){ .last_run = now, .epoch = now };
}

static inline void
user_charge(struct user_usage *usage, uint64_t now)
{
	uint64_t seconds = (now - usage->epoch) / TIMER_TICK_HZ;
	if (seconds) {
		usage->recent = seconds >= 8 ? 0 : usage->recent >> seconds;
		usage->epoch += seconds * TIMER_TICK_HZ;
	}
	if (usage->recent < 100)
		usage->recent++;
}

// Lower ranks run first. One tick of waiting offsets two nice steps.
// The bounded CPU penalty lets sleepers outrank sustained CPU users.
static inline uint64_t
user_rank(const struct user_usage *usage, int nice)
{
	return usage->last_run * 4 + (unsigned)(nice + 20) * 2 + usage->recent / 4;
}

#endif
