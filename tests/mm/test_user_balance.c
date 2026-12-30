#include <assert.h>
#include <stdio.h>
#include "../../src/kernel/proc/user_balance.h"

static struct smp_cpu cpus[5];
static unsigned workers[5];
static size_t count;

size_t smp_discovered_count(void) { return count; }
struct smp_cpu *smp_cpu_at(size_t id) { assert(id < count); return &cpus[id]; }
unsigned scheduler_worker_load(const struct smp_cpu *cpu)
{
	return workers[cpu->logical_id];
}

int
main(void)
{
	size_t slot = SIZE_MAX;
	for (count = 0; count <= 1; count++) {
		assert(!user_target(0, 0, &slot));
		assert(!user_donor(0, 0, 1));
	}
	count = 5;
	for (size_t id = 0; id < count; id++) {
		cpus[id].logical_id = id;
		cpus[id].state = SMP_CPU_ONLINE;
	}
	cpus[2].state = SMP_CPU_FAILED;
	assert(user_target(0, 0, &slot) == &cpus[1]);
	assert(user_target(1, 2, &slot) == &cpus[3]);
	assert(user_target(4, 3, &slot) == &cpus[3]);
	workers[3] = 1;
	assert(user_target(4, 3, &slot) == &cpus[1]);

	struct smp_user_slot *a = cpus[1].user_queue;
	struct smp_user_slot *b = cpus[3].user_queue;
	struct smp_user_slot *c = cpus[4].user_queue;
	a[0].state = SMP_USER_SLOT_COMPLETE;
	a[1].state = SMP_USER_SLOT_RESERVED;
	a[2].state = SMP_USER_SLOT_COMPLETE;
	assert(user_target(3, 1, &slot) == &cpus[1] && slot == 3);
	a[3].state = SMP_USER_SLOT_COMPLETE;
	assert(user_target(0, 1, &slot) == &cpus[4]);
	b[0].state = SMP_USER_SLOT_ACTIVE;
	c[0].state = SMP_USER_SLOT_RUNNABLE;
	assert(!user_donor(0, 0, 2));
	assert(user_donor(0, 0, 1) == &cpus[4]);
	b[1].state = SMP_USER_SLOT_RUNNABLE;
	c[1].state = SMP_USER_SLOT_RUNNABLE;
	assert(user_donor(3, 0, 2) == &cpus[3]);
	assert(user_donor(3, 3, 2) == &cpus[4]);
	assert(reserve_user_frame(&cpus[3], NULL, 2) == &b[1]);
	assert(b[0].state == SMP_USER_SLOT_ACTIVE);
	// A second pull based on the same load sample must leave one job.
	a[0].state = SMP_USER_SLOT_RUNNABLE;
	assert(!reserve_user_frame(&cpus[4], &cpus[1], 2));
	assert(c[0].state == SMP_USER_SLOT_RUNNABLE);
	a[0].state = SMP_USER_SLOT_RESERVED;
	assert(reserve_user_frame(&cpus[4], &cpus[1], 2) == &c[0]);
	assert(!reserve_user_frame(&cpus[4], &cpus[1], 2));
	assert(c[1].state == SMP_USER_SLOT_RUNNABLE);
	for (size_t id = 1; id < count; id++)
		for (size_t q = 0; q < SMP_USER_QUEUE_CAPACITY; q++)
			cpus[id].user_queue[q].state = SMP_USER_SLOT_COMPLETE;
	assert(!user_target(0, 1, &slot));
	assert(!user_donor(0, 0, 1));
	puts("user scheduler: affinity, queue pressure and competing pulls passed");
}
