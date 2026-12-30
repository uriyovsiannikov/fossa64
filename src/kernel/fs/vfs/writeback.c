#include "kernel/log.h"
#include "kernel/scheduler.h"
#include "kernel/smp.h"
#include "kernel/timer.h"
#include "kernel/vfs.h"

static bool worker_ready;
static bool pending;
static struct sleep_channel writeback_due;
static uint64_t last_run;

// A cooperative BSP thread shares the mount list with the syscall path.
// Never retain a mount pointer across a yield.
static void
writeback_worker(void *argument)
{
	(void)argument;
	for (;;) {
		// Producer and consumer are pinned to the BSP. Preserve a tick
		// that arrived before the worker first entered the sleep queue.
		uint64_t seq = thread_sleep_snapshot(&writeback_due);
		if (!pending) {
			if (!thread_sleep(&writeback_due, seq))
				kernel_halt();
			continue;
		}
		pending = false;
		vfs_writeback_all();
	}
}

void
vfs_writeback_start(void)
{
	last_run = timer_ticks();
	worker_ready = thread_create_on_cpu(0, writeback_worker, NULL);
	if (!worker_ready)
		klog("VFS: running periodic writeback inline\n");
}

// Called after interrupt dispatch on return to userspace and from the
// blocked syscall idle loop. Neither path holds a filesystem lock.
void
vfs_writeback_poll(void)
{
	const struct smp_cpu *cpu = smp_current_cpu();
	if (cpu && !cpu->bsp)
		return;
	uint64_t now = timer_ticks();
	if (now - last_run < TIMER_TICK_HZ)
		return;
	last_run = now;
	if (!worker_ready) {
		vfs_writeback_all();
		return;
	}
	pending = true;
	thread_wakeup_one(&writeback_due);
}
