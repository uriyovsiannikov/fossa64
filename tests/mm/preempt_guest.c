// Test-only linker wrapper. No probe or boot option in the production kernel.
#include "kernel/log.h"
#include "kernel/scheduler.h"
#include "kernel/smp.h"
#include "kernel/sync.h"
#include "kernel/timer.h"

void __real_vfs_writeback_start(void);

struct exchange {
	unsigned turn, finished;
};

static struct exchange pairs[2];

static void
fail(void)
{
	static const char message[] = "SCHED_FAIL\n";
	serial_write(message, sizeof(message) - 1);
	kernel_halt();
}

static unsigned origin, released, migrated, blocker_done;

static void
wait_flag(unsigned *flag)
{
	uint64_t start = timer_jiffies();
	while (!__atomic_load_n(flag, __ATOMIC_ACQUIRE)) {
		if (timer_jiffies() - start > 4 * TIMER_TICK_HZ)
			fail();
		__asm__ volatile ("pause");
	}
}

static void
block_source(void *arg)
{
	(void)arg;
	thread_preempt_disable();
	if (smp_current_cpu()->logical_id != __atomic_load_n(&origin, __ATOMIC_ACQUIRE))
		fail();
	wait_flag(&migrated);
	thread_preempt_enable();
	__atomic_store_n(&blocker_done, 1, __ATOMIC_RELEASE);
}

static void
migrate_worker(void *arg)
{
	(void)arg;
	thread_preempt_disable();
	unsigned id = smp_current_cpu()->logical_id;
	struct thread *self = thread_current();
	volatile uint64_t cookie = 0x12345678;
	if (!id)
		fail();
	__atomic_store_n(&origin, id, __ATOMIC_RELEASE);
	wait_flag(&released);
	thread_preempt_enable();
	// A deferred tick may already have switched to the pinned blocker.
	if (smp_current_cpu()->logical_id == id)
		thread_yield();
	if (smp_current_cpu()->logical_id == id || self != thread_current() ||
	    cookie != 0x12345678)
		fail();
	__atomic_store_n(&migrated, 1, __ATOMIC_RELEASE);
}

static void
check_migration(void)
{
	if (!thread_create_unbound(migrate_worker, NULL, THREAD_PRIO_NORMAL))
		fail();
	wait_flag(&origin);
	if (!thread_create_prio(__atomic_load_n(&origin, __ATOMIC_ACQUIRE),
	    block_source, NULL, THREAD_PRIO_HIGH))
		fail();
	__atomic_store_n(&released, 1, __ATOMIC_RELEASE);
	uint64_t start = timer_ticks();
	while (!__atomic_load_n(&blocker_done, __ATOMIC_ACQUIRE)) {
		if (timer_ticks() - start > 5 * TIMER_TICK_HZ)
			fail();
		if (scheduler_has_work())
			thread_yield();
	}
}

// Each pair is pinned to one CPU. Neither participant calls a scheduler
// function. Progress past the first exchange requires a timer switch.
static void
worker(void *argument)
{
	uintptr_t id = (uintptr_t)argument;
	struct exchange *pair = &pairs[id / 2];
	struct smp_cpu *cpu = smp_current_cpu();
	if (!cpu || cpu->logical_id != id / 2)
		fail();
	uint64_t start = timer_jiffies();
	for (unsigned n = id % 2; n < 8; n += 2) {
		while (__atomic_load_n(&pair->turn, __ATOMIC_ACQUIRE) != n) {
			if (timer_jiffies() - start > 5 * TIMER_TICK_HZ)
				fail();
			__asm__ volatile ("pause");
		}
		__atomic_store_n(&pair->turn, n + 1, __ATOMIC_RELEASE);
	}
	__atomic_add_fetch(&pair->finished, 1, __ATOMIC_RELEASE);
}

static struct mtx remote = MTX_NAMED("probe.remote");
static unsigned owned, completed;

static void
ap_owner(void *arg)
{
	(void)arg;
	if (!mtx_lock(&remote) || thread_priority_current() != THREAD_PRIO_LOW)
		fail();
	__atomic_store_n(&owned, 1, __ATOMIC_RELEASE);
	uint64_t start = timer_jiffies();
	while (thread_priority_current() != THREAD_PRIO_HIGH) {
		if (timer_jiffies() - start > 5 * TIMER_TICK_HZ)
			fail();
		__asm__ volatile ("pause");
	}
	// Keep the contended interval visible even on the tick-only clock.
	start = timer_jiffies();
	while (timer_jiffies() - start < 2)
		__asm__ volatile ("pause");
	if (!mtx_unlock(&remote) || thread_priority_current() != THREAD_PRIO_LOW)
		fail();
	__atomic_add_fetch(&completed, 1, __ATOMIC_RELEASE);
}

static void
bsp_waiter(void *arg)
{
	(void)arg;
	if (!mtx_lock(&remote) || !mtx_owned(&remote) || !mtx_unlock(&remote))
		fail();
	__atomic_add_fetch(&completed, 1, __ATOMIC_RELEASE);
}

static void
check_inheritance(void)
{
	uint64_t start = timer_ticks();
	if (!thread_create_prio(1, ap_owner, NULL, THREAD_PRIO_LOW))
		fail();
	while (!__atomic_load_n(&owned, __ATOMIC_ACQUIRE)) {
		if (timer_ticks() - start > 5 * TIMER_TICK_HZ)
			fail();
		thread_yield();
	}
	if (!thread_create_prio(0, bsp_waiter, NULL, THREAD_PRIO_HIGH))
		fail();
	while (__atomic_load_n(&completed, __ATOMIC_ACQUIRE) != 2) {
		if (timer_ticks() - start > 10 * TIMER_TICK_HZ)
			fail();
		thread_yield();
	}
}

static struct mtx pair_locks[] = { MTX_NAMED("probe.left"), MTX_NAMED("probe.right") };
static unsigned arrived, acquired, returned;

static void
opposite_order(void *arg)
{
	uintptr_t id = (uintptr_t)arg;
	struct mtx *own = &pair_locks[id], *other = &pair_locks[id ^ 1];
	if (!mtx_lock(own))
		fail();
	__atomic_add_fetch(&arrived, 1, __ATOMIC_ACQ_REL);
	while (__atomic_load_n(&arrived, __ATOMIC_ACQUIRE) != 2)
		__asm__ volatile ("pause");
	if (mtx_lock(other)) {
		__atomic_add_fetch(&acquired, 1, __ATOMIC_RELAXED);
		if (!mtx_unlock(other))
			fail();
	}
	if (!mtx_unlock(own))
		fail();
	__atomic_add_fetch(&returned, 1, __ATOMIC_ACQ_REL);
}

static void
check_witness(void)
{
	if (witness_reversals() ||
	    !thread_create_on_cpu(0, opposite_order, NULL) ||
	    !thread_create_on_cpu(1, opposite_order, (void *)1))
		fail();
	uint64_t start = timer_ticks();
	while (__atomic_load_n(&returned, __ATOMIC_ACQUIRE) != 2) {
		if (timer_ticks() - start > 5 * TIMER_TICK_HZ)
			fail();
		thread_yield();
	}
	if (witness_reversals() != 1 || __atomic_load_n(&acquired, __ATOMIC_RELAXED) != 1)
		fail();
}

void
__wrap_vfs_writeback_start(void)
{
	if (smp_online_count() < 2)
		fail();
	check_migration();
	for (uintptr_t id = 0; id < 4; id++)
		if (!thread_create_on_cpu(id / 2, worker, (void *)id))
			fail();
	uint64_t start = timer_ticks();
	while (__atomic_load_n(&pairs[0].finished, __ATOMIC_ACQUIRE) != 2 ||
	    __atomic_load_n(&pairs[1].finished, __ATOMIC_ACQUIRE) != 2) {
		if (timer_ticks() - start > 6 * TIMER_TICK_HZ)
			fail();
		thread_yield();
	}
	check_inheritance();
	check_witness();
	static struct spinlock left, right;
	uint64_t f, g;
	if (!spinlock_checked_irqsave(&left, &f, "probe.spin.left") ||
	    !spinlock_checked_irqsave(&right, &g, "probe.spin.right"))
		fail();
	spinlock_unlock_irqrestore(&right, g);
	spinlock_unlock_irqrestore(&left, f);
	g = spinlock_lock_irqsave(&right);
	if (spinlock_checked_irqsave(&left, &f, "probe.spin.left"))
		fail();
	uint64_t flags;
	__asm__ volatile ("pushfq; popq %0" : "=r" (flags));
	if (flags & SPINLOCK_IRQ_ENABLED)
		fail();
	spinlock_unlock_irqrestore(&right, g);
	__asm__ volatile ("pushfq; popq %0" : "=r" (flags));
	if (!(flags & SPINLOCK_IRQ_ENABLED))
		fail();
	static const char message[] = "SCHED_PASS BSP AP\n";
	serial_write(message, sizeof(message) - 1);
	__real_vfs_writeback_start();
}
