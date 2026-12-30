#include "kernel/log.h"
#include "kernel/scheduler.h"
#include "kernel/smp.h"
#include "kernel/timer.h"
#include "kernel/vfs.h"

static bool worker_ready;
static uint64_t last_run;

// A cooperative BSP thread shares the mount list with the syscall path.
// Never retain a mount pointer across a yield.
static void
writeback_worker(void *argument)
{
	(void)argument;
	for (;;) {
		vfs_writeback_all();
		thread_yield();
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
	// Both safe points enter with IRQs masked. Cooperative kernel
	// context switches require interrupts enabled.
	__asm__ volatile ("sti" : : : "memory");
	thread_yield();
	__asm__ volatile ("cli" : : : "memory");
}
