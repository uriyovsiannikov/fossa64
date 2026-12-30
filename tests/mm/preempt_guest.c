// Test-only linker wrapper. No probe or boot option in the production kernel.
#include "kernel/log.h"
#include "kernel/scheduler.h"
#include "kernel/smp.h"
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

void
__wrap_vfs_writeback_start(void)
{
	if (smp_online_count() < 2)
		fail();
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
	static const char message[] = "SCHED_PASS BSP AP\n";
	serial_write(message, sizeof(message) - 1);
	__real_vfs_writeback_start();
}
