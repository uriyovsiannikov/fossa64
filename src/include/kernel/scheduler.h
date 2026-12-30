#ifndef KERNEL_SCHEDULER_H
#define KERNEL_SCHEDULER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "kernel/spinlock.h"

// Zero-initialize and keep alive through the last wakeup. Sample the
// generation before checking the condition and recheck it after sleeping.
struct thread;
// Identity of the running kernel thread, valid until it exits. Interrupt
// handlers share the interrupted context and must not act as lock owners.
struct thread *thread_current(void);
struct sleep_channel {
	struct spinlock lock;
	struct thread *head, *tail;
	uint64_t generation;
};

uint64_t thread_sleep_snapshot(struct sleep_channel *channel);
bool thread_can_sleep(void);
// False for invalid contexts. An intervening wakeup returns true immediately.
bool thread_sleep(struct sleep_channel *channel, uint64_t snapshot);
size_t thread_wakeup(struct sleep_channel *channel);
size_t thread_wakeup_one(struct sleep_channel *channel);

typedef void (*thread_entry)(void *argument);

bool scheduler_init(void);
// attach an initialized CPU local kernel thread queue to every online AP
bool scheduler_start_secondary_cpus(void);
// creates a pinned kernel thread. remote queueing targets online APs; BSP
// queueing is local. Larger priorities run first within a CPU.
enum thread_priority {
	THREAD_PRIO_LOW,
	THREAD_PRIO_NORMAL,
	THREAD_PRIO_HIGH,
	THREAD_PRIO_COUNT
};
// Effective scheduling priority, or THREAD_PRIO_COUNT before initialization.
enum thread_priority thread_priority_current(void);
bool thread_create_prio(size_t logical_id, thread_entry entry, void *argument,
	enum thread_priority priority);
bool thread_create_on_cpu(size_t logical_id, thread_entry entry,
	void *argument);
// Kernel-only worker. Guard CPU-local state with thread_preempt_disable().
bool thread_create_unbound(thread_entry entry, void *argument,
	enum thread_priority priority);
// Workers are time sliced. Voluntary yield gives another ready thread a turn.
#define THREAD_QUANTUM_TICKS 2U
// Kernel-mode local timer tail only, with IRQs masked and EOI complete.
void scheduler_tick(void);
// AP entries must not change VMM mappings outside the kernel heap range
void thread_yield(void);
// Nestable worker-only sections keep interrupts enabled. Do not sleep
// or explicitly yield inside one. The final enable honors a deferred tick.
void thread_preempt_disable(void);
void thread_preempt_enable(void);
// Kernel thread context with local interrupts enabled is required to wait.
bool scheduler_can_yield(void);
// called by the AP idle loop to run its next runnable kernel thread
void scheduler_idle(void);
// Idle check includes deferred cleanup and may pull one unbound worker.
bool scheduler_has_work(void);

struct smp_cpu;
// Advisory count of running and ready kernel workers for user placement.
uint64_t scheduler_worker_total(void);
void scheduler_user_dispatch(uint64_t tid);
void scheduler_switch_totals(uint64_t *kernel, uint64_t *user);
unsigned scheduler_worker_load(const struct smp_cpu *cpu);

#endif
