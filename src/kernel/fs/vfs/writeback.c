#include "kernel/log.h"
#include "kernel/sync.h"
#include "kernel/smp.h"
#include "kernel/timer.h"
#include "kernel/vfs.h"

static bool worker_ready;
static bool pending;
static struct mtx writeback_lock = MTX_NAMED("vfs.writeback");
static struct cv writeback_due = CV_INITIALIZER;
static uint64_t last_run;

// Keep the shared mount traversal atomic with respect to BSP syscalls.
// Device interrupts must still run during writeback.
static void
writeback_worker(void *argument)
{
	(void)argument;
	for (;;) {
		if (!mtx_lock(&writeback_lock))
			kernel_halt();
		while (!pending) {
			if (!cv_wait(&writeback_due, &writeback_lock))
				kernel_halt();
		}
		pending = false;
		if (!mtx_unlock(&writeback_lock))
			kernel_halt();
		thread_preempt_disable();
		vfs_writeback_all();
		thread_preempt_enable();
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
	if (!worker_ready) {
		last_run = now;
		vfs_writeback_all();
		return;
	}
	// The BSP dispatcher cannot sleep. A busy lock leaves the tick due.
	if (!mtx_trylock(&writeback_lock))
		return;
	last_run = now;
	pending = true;
	cv_signal(&writeback_due);
	if (!mtx_unlock(&writeback_lock))
		kernel_halt();
}
