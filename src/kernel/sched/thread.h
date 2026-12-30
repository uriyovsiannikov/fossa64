#ifndef SCHED_THREAD_H
#define SCHED_THREAD_H

#include "kernel/scheduler.h"

struct sched_process;

struct thread {
	uint64_t *saved_stack;
	void *stack;
	thread_entry entry;
	void *argument;
	struct thread *previous;
	struct thread *next;
	struct thread *dead_next;
	struct thread *sleep_next;
	struct scheduler_cpu *owner;
	struct sched_process *process;
	size_t locks_held;
};

#endif
