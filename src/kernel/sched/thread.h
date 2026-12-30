#ifndef SCHED_THREAD_H
#define SCHED_THREAD_H

#include "kernel/scheduler.h"
#include "kernel/witness.h"

struct sched_process;

// Touched only by the owning thread. Deeper read nesting adds blocks.
struct read_holds {
	struct rwlock *locks[4];
	uint64_t acquired_ns[4];
	struct read_holds *next;
};

struct thread {
	uint64_t *saved_stack;
	void *stack;
	thread_entry entry;
	void *argument;
	enum thread_priority base_priority, priority;
	// Protected by the mutex turnstile lock. One contribution per
	// contended mutex, indexed by its highest waiting priority.
	struct mtx *blocked_on;
	size_t donations[THREAD_PRIO_COUNT];
	unsigned preempt_depth;
	unsigned remaining;
	bool reschedule;
	uint64_t queued_at;
	bool queued, unbound;
	uint8_t running; // Released by context_switch after leaving this stack.
	struct thread *prev, *next;
	struct thread *dead_next;
	struct thread *sleep_next;
	struct scheduler_cpu *owner;
	struct sched_process *process;
	size_t locks_held;
	uint64_t witness_held[WITNESS_WORDS];
	struct read_holds reads;
};

// Caller serializes changes to inherited priorities and pins t's lifetime.
void thread_reprioritize(struct thread *t, enum thread_priority priority);

#endif
