#ifndef PROC_USER_PRIORITY_H
#define PROC_USER_PRIORITY_H

#include "kernel/timer.h"
#include "kernel/smp.h"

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

// Never dereference a runnable slot's process during selection. The BSP
// or a competing idle AP may already have reclaimed the frame.
static inline struct smp_user_slot *
user_pick(struct smp_cpu *cpu)
{
	for (size_t attempt = 0; attempt < SMP_USER_QUEUE_CAPACITY; attempt++) {
		size_t best = SMP_USER_QUEUE_CAPACITY;
		uint64_t rank = UINT64_MAX;
		for (size_t n = 0; n < SMP_USER_QUEUE_CAPACITY; n++) {
			size_t i = (cpu->user_queue_cursor + n) % SMP_USER_QUEUE_CAPACITY;
			struct smp_user_slot *slot = &cpu->user_queue[i];
			if (__atomic_load_n(&slot->state, __ATOMIC_ACQUIRE) != SMP_USER_SLOT_RUNNABLE)
				continue;
			uint64_t candidate = __atomic_load_n(&slot->rank, __ATOMIC_RELAXED);
			if (best == SMP_USER_QUEUE_CAPACITY || candidate < rank) {
				best = i;
				rank = candidate;
			}
		}
		if (best == SMP_USER_QUEUE_CAPACITY)
			break;
		struct smp_user_slot *slot = &cpu->user_queue[best];
		uint32_t expected = SMP_USER_SLOT_RUNNABLE;
		if (__atomic_compare_exchange_n(&slot->state, &expected,
		    SMP_USER_SLOT_ACTIVE, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
			cpu->user_queue_cursor = (best + 1) % SMP_USER_QUEUE_CAPACITY;
			return slot;
		}
	}
	return NULL;
}

#endif
