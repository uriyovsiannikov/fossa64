#include <assert.h>
#include <stdio.h>
#include "../../src/kernel/proc/user_balance.h"
#include "../../src/kernel/proc/user_priority.h"

static struct smp_cpu cpus[5];
static unsigned workers[5];
static size_t count;

size_t smp_discovered_count(void) { return count; }
struct smp_cpu *smp_cpu_at(size_t id) { assert(id < count); return &cpus[id]; }
unsigned scheduler_worker_load(const struct smp_cpu *cpu)
{
	return workers[cpu->logical_id];
}

static void
priority(void)
{
	struct smp_cpu cpu = {0};
	struct user_usage usage[3] = {0};
	const int nice[] = {-20, 0, 19};
	unsigned runs[3] = {0};
	for (size_t i = 0; i < 3; i++) {
		cpu.user_queue[i].state = SMP_USER_SLOT_RUNNABLE;
		cpu.user_queue[i].rank = user_rank(&usage[i], nice[i]);
	}
	cpu.user_queue[3].state = SMP_USER_SLOT_COMPLETE;
	for (unsigned tick = 1; tick <= 10000; tick++) {
		struct smp_user_slot *slot = user_pick(&cpu);
		assert(slot && slot->state == SMP_USER_SLOT_ACTIVE);
		size_t i = slot - cpu.user_queue;
		assert(i < 3 && tick - usage[i].last_run <= 30);
		runs[i]++;
		usage[i].last_run = tick;
		user_charge(&usage[i], tick);
		slot->rank = user_rank(&usage[i], nice[i]);
		slot->state = SMP_USER_SLOT_RUNNABLE;
	}
	assert(runs[0] > runs[1] && runs[1] > runs[2] && runs[2]);
	struct user_usage sleeper = user_usage_start(10000);
	assert(user_rank(&sleeper, 0) < user_rank(&usage[0], 0));
	user_charge(&usage[0], 11000);
	assert(usage[0].recent == 1);
	printf("user priority: -20/0/19 received %u/%u/%u simulated ticks\n",
	    runs[0], runs[1], runs[2]);
}

int
main(void)
{
	priority();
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
