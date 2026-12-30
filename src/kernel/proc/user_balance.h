#ifndef PROC_USER_BALANCE_H
#define PROC_USER_BALANCE_H

#include "kernel/smp.h"
#include "kernel/scheduler.h"

// Advisory snapshot. Only the slot CAS grants ownership of a frame.
// COMPLETE and RESERVED consume capacity without adding runnable load.
struct user_load {
	size_t total;
	size_t free_slot;
	bool ready;
};

static inline struct user_load
user_load_sample(const struct smp_cpu *cpu)
{
	struct user_load load = {
		.total = scheduler_worker_load(cpu),
		.free_slot = SMP_USER_QUEUE_CAPACITY
	};
	for (size_t q = 0; q < SMP_USER_QUEUE_CAPACITY; q++) {
		uint32_t state = __atomic_load_n(&cpu->user_queue[q].state,
		    __ATOMIC_ACQUIRE);
		if (state == SMP_USER_SLOT_EMPTY)
			load.free_slot = q;
		if (state == SMP_USER_SLOT_RUNNABLE)
			load.ready = true;
		if (state == SMP_USER_SLOT_ACTIVE || state == SMP_USER_SLOT_RUNNABLE)
			load.total++;
	}
	return load;
}

// The BSP owns dispatch. Rotate equal choices unless the last AP ties.
static inline struct smp_cpu *
user_target(size_t cursor, size_t preferred, size_t *slot)
{
	size_t count = smp_discovered_count();
	size_t least = SIZE_MAX;
	struct smp_cpu *best = NULL;
	for (size_t n = 1; n < count; n++) {
		size_t id = 1 + (cursor + n - 1) % (count - 1);
		struct smp_cpu *cpu = smp_cpu_at(id);
		if (__atomic_load_n(&cpu->state, __ATOMIC_ACQUIRE) != SMP_CPU_ONLINE)
			continue;
		struct user_load load = user_load_sample(cpu);
		if (load.free_slot == SMP_USER_QUEUE_CAPACITY || load.total > least ||
		    (load.total == least && id != preferred))
			continue;
		least = load.total;
		best = cpu;
		*slot = load.free_slot;
	}
	return best;
}

// Prefer the busiest donor with an inactive frame. A minimum of two
// keeps a lone user job local unless the BSP needs the fallback.
static inline struct smp_cpu *
user_donor(size_t cursor, size_t exclude, size_t minimum)
{
	size_t count = smp_discovered_count();
	struct smp_cpu *best = NULL;
	for (size_t n = 1; n < count; n++) {
		size_t id = 1 + (cursor + n - 1) % (count - 1);
		struct smp_cpu *cpu = smp_cpu_at(id);
		if (id == exclude ||
		    __atomic_load_n(&cpu->state, __ATOMIC_ACQUIRE) != SMP_CPU_ONLINE)
			continue;
		struct user_load load = user_load_sample(cpu);
		if (load.ready && load.total >= minimum) {
			best = cpu;
			minimum = load.total + 1;
		}
	}
	return best;
}

static inline struct smp_user_slot *
reserve_user_frame(struct smp_cpu *cpu, const struct smp_cpu *target,
    size_t minimum)
{
	for (size_t q = 0; q < SMP_USER_QUEUE_CAPACITY; q++) {
		struct smp_user_slot *slot = &cpu->user_queue[q];
		uint32_t expected = SMP_USER_SLOT_RUNNABLE;
		if (!__atomic_compare_exchange_n(&slot->state, &expected,
		    SMP_USER_SLOT_RESERVED, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
			continue;
		// Another idle CPU may have taken work since the sample.
		// The BSP may also have filled the destination in parallel.
		// RESERVED now excludes our candidate from the donor load.
		if (target)
			minimum = user_load_sample(target).total + 2;
		if (minimum <= 1 || user_load_sample(cpu).total >= minimum - 1)
			return slot;
		__atomic_store_n(&slot->state, SMP_USER_SLOT_RUNNABLE, __ATOMIC_RELEASE);
		return NULL;
	}
	return NULL;
}

#endif
