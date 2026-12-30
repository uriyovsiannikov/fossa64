#include <stdint.h>
#include <stddef.h>

#include "kernel/malloc.h"
#include "kernel/log.h"
#include "thread.h"
#include "kernel/smp.h"
#include "kernel/spinlock.h"
#include "kernel/vmm.h"

#define THREAD_STACK_SIZE 16384U

struct sched_process {
	uint64_t id;
	struct address_space *address_space;
	size_t thread_count;
};

struct ready_queue {
	struct thread *head, *tail;
};

struct scheduler_cpu {
	uint32_t logical_id;
	struct ready_queue ready[THREAD_PRIO_COUNT];
	uint64_t dispatches;
	uint64_t switches, user_switches, last_tid;
	unsigned runnable;
	struct thread *current;
	struct thread *dead_threads;
	struct spinlock lock;
};

static struct thread boot_threads[SMP_MAX_CPUS];
static struct scheduler_cpu scheduler_cpus[SMP_MAX_CPUS];
static struct sched_process kernel_processes[SMP_MAX_CPUS];
static struct scheduler_cpu *fallback_cpu;
static bool initialized;
static unsigned unbound_workers;
static bool pull_work(struct scheduler_cpu *dst);
static volatile uint32_t secondary_init_failed;
static volatile uint32_t secondary_started;

extern void context_switch(uint64_t **old_stack, uint64_t *new_stack,
    uint8_t *old_running);
static void thread_bootstrap(void);

static struct scheduler_cpu *
scheduler_cpu_current(void)
{
	struct smp_cpu *cpu = smp_current_cpu();

	return cpu == NULL ? fallback_cpu : __atomic_load_n(
	    &cpu->scheduler_context, __ATOMIC_ACQUIRE);
}

static uint64_t
interrupt_state_disable(void)
{
#ifdef KERNEL_SPINLOCK_HOST_TEST
	return SPINLOCK_IRQ_ENABLED;
#else
	uint64_t flags;

	__asm__ volatile ("pushfq; popq %0; cli" : "=r" (flags) : : "memory");
	return flags;
#endif
}

static void
interrupt_state_restore(uint64_t flags)
{
#ifdef KERNEL_SPINLOCK_HOST_TEST
	(void)flags;
#else
	if ((flags & (1ULL << 9)) != 0)
		__asm__ volatile ("sti" : : : "memory");
#endif
}

static void
reap_dead_threads(void)
{
	struct scheduler_cpu *cpu = scheduler_cpu_current();
	struct thread *thread;

	if (cpu == NULL)
		return;
	thread = cpu->dead_threads;

	cpu->dead_threads = NULL;
	while (thread != NULL) {
		struct thread *next = thread->dead_next;

		if (!free(thread->stack, M_THREAD) || !free(thread, M_THREAD)) {
			klog("panic: failed to release thread resources\n");
			kernel_halt();
		}
		thread = next;
	}
}

static bool
scheduler_cpu_init(struct smp_cpu *cpu)
{
	uint32_t logical_id = cpu == NULL ? 0 : cpu->logical_id;
	struct thread *boot;
	struct scheduler_cpu *scheduler;
	struct sched_process *process;

	if (logical_id >= SMP_MAX_CPUS)
		return false;
	boot = &boot_threads[logical_id];
	scheduler = &scheduler_cpus[logical_id];
	process = &kernel_processes[logical_id];
	*boot = (struct thread){0};
	boot->base_priority = boot->priority = THREAD_PRIO_NORMAL;
	boot->running = 1;
	boot->owner = scheduler;
	boot->process = process;
	*process = (struct sched_process){
		.id = logical_id,
		.address_space = vmm_kernel_address_space(),
		.thread_count = 1
	};
	if (process->address_space == NULL)
		return false;
	*scheduler = (struct scheduler_cpu){
		.logical_id = logical_id,
		.current = boot,
		.dead_threads = NULL,
		.lock = SPINLOCK_INITIALIZER
	};
	if (cpu == NULL)
		fallback_cpu = scheduler;
	else
		__atomic_store_n(&cpu->scheduler_context, scheduler, __ATOMIC_RELEASE);
	return true;
}

static void
scheduler_attach_secondary(void *argument)
{
	struct smp_cpu *cpu = smp_current_cpu();

	(void)argument;
	if (cpu == NULL || cpu->bsp)
		return;
	if (!scheduler_cpu_init(cpu))
		__atomic_store_n(&secondary_init_failed, 1, __ATOMIC_RELEASE);
}

bool
scheduler_init(void)
{
	struct smp_cpu *cpu = smp_current_cpu();

	if (__atomic_load_n(&initialized, __ATOMIC_ACQUIRE) ||
	    (cpu != NULL && !cpu->bsp))
		return false;
	if (!scheduler_cpu_init(cpu))
		return false;
	__atomic_store_n(&initialized, true, __ATOMIC_RELEASE);
	return true;
}

bool
scheduler_start_secondary_cpus(void)
{
	uint32_t expected = 0;

	if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE))
		return false;
	if (!__atomic_compare_exchange_n(&secondary_started, &expected, 1, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
		return false;
	if (smp_current_cpu() == NULL || smp_online_count() <= 1)
		return true;
	if (!smp_run_on_all_cpus(scheduler_attach_secondary, NULL))
		return false;
	return __atomic_load_n(&secondary_init_failed, __ATOMIC_ACQUIRE) == 0;
}

void
scheduler_idle(void)
{
	struct smp_cpu *cpu = smp_current_cpu();
	uint64_t flags;

	if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE) || cpu == NULL ||
	    cpu->bsp || scheduler_cpu_current() == NULL)
		return;
	__asm__ volatile ("pushfq; popq %0" : "=r" (flags));
	if ((flags & (1ULL << 9)) != 0)
		thread_yield();
}

bool
scheduler_has_work(void)
{
	struct scheduler_cpu *cpu;
	bool pending;
	uint64_t flags;
	if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE))
		return false;
	flags = interrupt_state_disable();
	cpu = scheduler_cpu_current();
	if (cpu == NULL) {
		interrupt_state_restore(flags);
		return false;
	}
	uint64_t locked = spinlock_lock_irqsave(&cpu->lock);
	pending = cpu->runnable != 0 || cpu->dead_threads != NULL;
	spinlock_unlock_irqrestore(&cpu->lock, locked);
	if (!pending && __atomic_load_n(&unbound_workers, __ATOMIC_RELAXED))
		pending = pull_work(cpu);
	interrupt_state_restore(flags);
	return pending;
}

// Only the owner CPU runs a thread. Other CPUs may enqueue it under
// the run queue lock. Sleeping changes membership, not process ownership.
static void
thread_enqueue(struct scheduler_cpu *cpu, struct thread *thread)
{
	struct ready_queue *q = &cpu->ready[thread->priority];
	thread->queued = true;
	thread->prev = q->tail;
	thread->next = NULL;
	thread->queued_at = cpu->dispatches;
	if (q->tail)
		q->tail->next = thread;
	else
		q->head = thread;
	q->tail = thread;
	__atomic_store_n(&cpu->runnable, cpu->runnable + 1, __ATOMIC_RELAXED);
}

// All ready list mutations are serialized by the target CPU lock.
static void
ready_remove(struct scheduler_cpu *cpu, struct thread *t)
{
	struct ready_queue *q = &cpu->ready[t->priority];
	if (t->prev)
		t->prev->next = t->next;
	else
		q->head = t->next;
	if (t->next)
		t->next->prev = t->prev;
	else
		q->tail = t->prev;
	t->prev = t->next = NULL;
	t->queued = false;
	__atomic_store_n(&cpu->runnable, cpu->runnable - 1, __ATOMIC_RELAXED);
}

void
thread_reprioritize(struct thread *t, enum thread_priority priority)
{
	struct scheduler_cpu *cpu = t->owner;
	uint64_t flags = spinlock_lock_irqsave(&cpu->lock);
	if (t->priority != priority) {
		bool queued = t->queued;
		if (queued)
			ready_remove(cpu, t);
		t->priority = priority;
		if (queued)
			thread_enqueue(cpu, t);
	}
	spinlock_unlock_irqrestore(&cpu->lock, flags);
}

enum thread_priority
thread_priority_current(void)
{
	struct thread *self = thread_current();
	if (!self)
		return THREAD_PRIO_COUNT;
	uint64_t flags = interrupt_state_disable();
	struct scheduler_cpu *cpu = self->owner;
	uint64_t locked = spinlock_lock_irqsave(&cpu->lock);
	enum thread_priority priority = self->priority;
	spinlock_unlock_irqrestore(&cpu->lock, locked);
	interrupt_state_restore(flags);
	return priority;
}

// The running thread is off the queues. Inspect only the three FIFO heads.
// After eight dispatches prefer oldest heads, breaking ties for lower classes.
static struct thread *
pick_next(struct scheduler_cpu *cpu)
{
	struct ready_queue *best = NULL;
	uint64_t oldest = 0;
	for (int p = THREAD_PRIO_COUNT - 1; p >= 0; p--) {
		struct ready_queue *q = &cpu->ready[p];
		if (!q->head)
			continue;
		uint64_t age = cpu->dispatches - q->head->queued_at;
		if (!best || (age >= 8 && age >= oldest)) {
			best = q;
			oldest = age;
		}
	}
	if (!best)
		return NULL;
	struct thread *next = best->head;
	ready_remove(cpu, next);
	__atomic_store_n(&next->running, 1, __ATOMIC_RELAXED);
	cpu->dispatches++;
	if (next != cpu->current)
		__atomic_fetch_add(&cpu->switches, 1, __ATOMIC_RELAXED);
	next->remaining = THREAD_QUANTUM_TICKS;
	next->reschedule = false;
	return next;
}

bool
thread_create_on_cpu(size_t logical_id, thread_entry entry, void *argument)
{
	return thread_create_prio(logical_id, entry, argument, THREAD_PRIO_NORMAL);
}

unsigned
scheduler_worker_load(const struct smp_cpu *cpu)
{
	struct scheduler_cpu *queue = __atomic_load_n(&cpu->scheduler_context,
	    __ATOMIC_ACQUIRE);
	return queue ? __atomic_load_n(&queue->runnable, __ATOMIC_RELAXED) : 0;
}

static struct scheduler_cpu *
online_queue(size_t id)
{
	if (!smp_discovered_count())
		return id == 0 ? fallback_cpu : NULL;
	const struct smp_cpu *cpu = smp_cpu_at(id);
	if (!cpu || __atomic_load_n(&cpu->state, __ATOMIC_ACQUIRE) != SMP_CPU_ONLINE)
		return NULL;
	return __atomic_load_n(&cpu->scheduler_context, __ATOMIC_ACQUIRE);
}

// Each CPU is the sole writer of its last dispatched user TID. A renewed
// timer slice for the same thread is not a switch, even on an AP.
void
scheduler_user_dispatch(uint64_t tid)
{
	struct scheduler_cpu *cpu = scheduler_cpu_current();
	if (!cpu || tid == cpu->last_tid)
		return;
	if (cpu->last_tid)
		__atomic_fetch_add(&cpu->user_switches, 1, __ATOMIC_RELAXED);
	cpu->last_tid = tid;
}

void
scheduler_switch_totals(uint64_t *kernel, uint64_t *user)
{
	size_t count = smp_discovered_count();
	*kernel = *user = 0;
	for (size_t i = 0; i < (count ? count : 1); i++) {
		struct scheduler_cpu *cpu = online_queue(i);
		if (!cpu)
			continue;
		*kernel += __atomic_load_n(&cpu->switches, __ATOMIC_RELAXED);
		*user += __atomic_load_n(&cpu->user_switches, __ATOMIC_RELAXED);
	}
}

uint64_t
scheduler_worker_total(void)
{
	if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE))
		return 0;
	size_t count = smp_discovered_count();
	uint64_t total = 0;
	for (size_t i = 0; i < (count ? count : 1); i++) {
		struct scheduler_cpu *cpu = online_queue(i);
		if (cpu)
			total += __atomic_load_n(&cpu->runnable, __ATOMIC_RELAXED);
	}
	return total;
}

// Both queues locked. A wakeup can enqueue a worker before its old
// stack has been saved. Acquire running before inspecting worker state.
static bool
move_ready(struct scheduler_cpu *dst, struct scheduler_cpu *src)
{
	if (dst->runnable || src->runnable < 2)
		return false;
	for (int p = THREAD_PRIO_COUNT - 1; p >= 0; p--) {
		for (struct thread *t = src->ready[p].head; t; t = t->next) {
			if (!t->unbound || __atomic_load_n(&t->running, __ATOMIC_ACQUIRE)
			    || t->locks_held || t->preempt_depth)
				continue;
			uint64_t age = src->dispatches - t->queued_at;
			ready_remove(src, t);
			t->process->thread_count--;
			t->owner = dst;
			t->process = &kernel_processes[dst->logical_id];
			t->process->thread_count++;
			thread_enqueue(dst, t);
			t->queued_at = dst->dispatches - age;
			return true;
		}
	}
	return false;
}

// IRQs masked. Load hints may be stale. Recheck under both queue locks,
// always acquired in logical CPU order, even for simultaneous pulls.
static bool
pull_work(struct scheduler_cpu *dst)
{
	for (size_t id = 0; id < smp_discovered_count(); id++) {
		struct scheduler_cpu *src = online_queue(id);
		if (!src || src == dst ||
		    __atomic_load_n(&src->runnable, __ATOMIC_RELAXED) < 2)
			continue;
		struct scheduler_cpu *first = id < dst->logical_id ? src : dst;
		struct scheduler_cpu *last = first == src ? dst : src;
		uint64_t f = spinlock_lock_irqsave(&first->lock);
		uint64_t g = spinlock_lock_irqsave(&last->lock);
		bool moved = move_ready(dst, src);
		spinlock_unlock_irqrestore(&last->lock, g);
		spinlock_unlock_irqrestore(&first->lock, f);
		if (moved)
			return true;
	}
	return false;
}

static bool
create_worker(size_t logical_id, thread_entry entry, void *argument,
    enum thread_priority priority, bool unbound)
{
	struct smp_cpu *current_cpu = smp_current_cpu();
	struct scheduler_cpu *scheduler;
	struct sched_process *process;
	struct thread *thread;
	uintptr_t stack_top;
	uint64_t *initial_stack;
	uint64_t flags;
	bool remote;

	if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE) || entry == NULL ||
	    logical_id >= SMP_MAX_CPUS || (unsigned)priority >= THREAD_PRIO_COUNT)
		return false;
	if (!unbound && logical_id == 0 && current_cpu != NULL && !current_cpu->bsp)
		return false;
	scheduler = online_queue(logical_id);
	if (scheduler == NULL)
		return false;
	process = &kernel_processes[logical_id];
	thread = malloc(sizeof(*thread), M_THREAD, M_NOWAIT | M_ZERO);
	if (thread == NULL)
		return false;
	thread->stack = malloc(THREAD_STACK_SIZE, M_THREAD, M_NOWAIT);
	if (thread->stack == NULL) {
		if (!free(thread, M_THREAD)) {
			klog("panic: failed to release thread control block\n");
			kernel_halt();
		}
		return false;
	}
	thread->base_priority = thread->priority = priority;
	thread->owner = scheduler;
	thread->unbound = unbound;
	thread->entry = entry;
	thread->argument = argument;
	thread->dead_next = NULL;
	thread->process = process;
	stack_top = ((uintptr_t)thread->stack + THREAD_STACK_SIZE) & ~(uintptr_t)15;
	stack_top -= sizeof(uint64_t);
	initial_stack = (uint64_t *)(stack_top - 7 * sizeof(uint64_t));
	initial_stack[0] = 0;
	initial_stack[1] = 0;
	initial_stack[2] = 0;
	initial_stack[3] = 0;
	initial_stack[4] = 0;
	initial_stack[5] = 0;
	initial_stack[6] = (uintptr_t)thread_bootstrap;
	thread->saved_stack = initial_stack;
	flags = spinlock_lock_irqsave(&scheduler->lock);
	if (unbound)
		__atomic_add_fetch(&unbound_workers, 1, __ATOMIC_RELAXED);
	thread_enqueue(scheduler, thread);
	process->thread_count++;
	remote = scheduler_cpu_current() != scheduler;
	spinlock_unlock_irqrestore(&scheduler->lock, flags);
	if (remote && !(logical_id ? smp_kick_cpu(logical_id) : smp_kick_bsp())) {
		klog("panic: failed to wake scheduled CPU\n");
		kernel_halt();
	}
	return true;
}

bool
thread_create_prio(size_t logical_id, thread_entry entry, void *argument,
    enum thread_priority priority)
{
	return create_worker(logical_id, entry, argument, priority, false);
}

bool
thread_create_unbound(thread_entry entry, void *argument,
    enum thread_priority priority)
{
	if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE))
		return false;
	// Count the running worker via the bootstrap thread queued in its
	// place. Prefer an AP on ties to leave the BSP free for system work.
	size_t count = smp_discovered_count();
	size_t best = 0;
	unsigned minimum = ~0U;
	for (size_t n = count; n > 0; n--) {
		struct scheduler_cpu *cpu = online_queue(n - 1);
		if (!cpu)
			continue;
		unsigned load = __atomic_load_n(&cpu->runnable, __ATOMIC_RELAXED);
		if (load < minimum) {
			best = n - 1;
			minimum = load;
			if (!load)
				break;
		}
	}
	return create_worker(best, entry, argument, priority, true);
}

static void
thread_remove(struct thread *thread)
{
	if (thread->process == NULL || thread->process->thread_count <= 1) {
		klog("panic: invalid process thread count\n");
		kernel_halt();
	}
	if (thread->unbound)
		__atomic_sub_fetch(&unbound_workers, 1, __ATOMIC_RELAXED);
	thread->process->thread_count--;
}

bool
scheduler_can_yield(void)
{
	uint64_t flags;
	__asm__ volatile ("pushfq; popq %0" : "=r" (flags) : : "memory");
	struct thread *self = thread_current();
	return (flags & SPINLOCK_IRQ_ENABLED) && self && !self->preempt_depth;
}

struct thread *
thread_current(void)
{
	if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE))
		return NULL;
	uint64_t flags = interrupt_state_disable();
	struct scheduler_cpu *cpu = scheduler_cpu_current();
	struct thread *self = cpu ? cpu->current : NULL;
	interrupt_state_restore(flags);
	return self;
}

void
thread_preempt_disable(void)
{
	uint64_t flags = interrupt_state_disable();
	struct thread *self = thread_current();
	if (!self || self == &boot_threads[self->owner->logical_id] ||
	    !(flags & SPINLOCK_IRQ_ENABLED) ||
	    self->preempt_depth == UINT32_MAX) {
		klog("panic: invalid kernel preemption guard\n");
		kernel_halt();
	}
	self->preempt_depth++;
	interrupt_state_restore(flags);
}

// Caller holds the local run queue lock with interrupts already masked.
// An expired worker may win another slice if it still has highest priority.
static void
reschedule_locked(struct scheduler_cpu *cpu, uint64_t locked)
{
	struct thread *self = cpu->current;
	thread_enqueue(cpu, self);
	struct thread *next = pick_next(cpu);
	cpu->current = next;
	spinlock_unlock_irqrestore(&cpu->lock, locked);
	if (next != self)
		context_switch(&self->saved_stack, next->saved_stack, &self->running);
}

void
thread_preempt_enable(void)
{
	uint64_t flags = interrupt_state_disable();
	struct thread *self = thread_current();
	if (!self || !self->preempt_depth || !(flags & SPINLOCK_IRQ_ENABLED)) {
		klog("panic: unbalanced kernel preemption guard\n");
		kernel_halt();
	}
	// Finish the pending tick before unmasking IRQs. A second tick must
	// not switch away and leave a stale voluntary yield on this stack.
	if (!--self->preempt_depth && self->reschedule) {
		struct scheduler_cpu *cpu = self->owner;
		uint64_t locked = spinlock_lock_irqsave(&cpu->lock);
		reschedule_locked(cpu, locked);
	}
	interrupt_state_restore(flags);
}

bool
thread_can_sleep(void)
{
	if (!scheduler_can_yield())
		return false;
	struct thread *self = thread_current();
	// Boot threads never migrate and must remain available for dispatch.
	return self != &boot_threads[self->owner->logical_id];
}

uint64_t
thread_sleep_snapshot(struct sleep_channel *channel)
{
	return __atomic_load_n(&channel->generation, __ATOMIC_ACQUIRE);
}

bool
thread_sleep(struct sleep_channel *channel, uint64_t snapshot)
{
	if (!thread_can_sleep())
		return false;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);
	struct scheduler_cpu *cpu = scheduler_cpu_current();
	if (snapshot != thread_sleep_snapshot(channel)) {
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return true;
	}
	// Always lock channel before run queue. A remote wakeup can publish
	// this thread immediately, but running pins its stack through the switch.
	uint64_t locked = spinlock_lock_irqsave(&cpu->lock);
	struct thread *self = cpu->current;
	struct thread *next = pick_next(cpu);
	cpu->current = next;
	self->sleep_next = NULL;
	if (channel->tail)
		channel->tail->sleep_next = self;
	else
		channel->head = self;
	channel->tail = self;
	spinlock_unlock_irqrestore(&cpu->lock, locked);
	spinlock_unlock_irqrestore(&channel->lock, 0);
	context_switch(&self->saved_stack, next->saved_stack, &self->running);
	interrupt_state_restore(flags);
	return true;
}

static size_t
wake_channel(struct sleep_channel *channel, bool one)
{
	size_t count = 0;
	uint32_t targets = 0;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);
	__atomic_add_fetch(&channel->generation, 1, __ATOMIC_RELEASE);
	while (channel->head) {
		struct thread *t = channel->head;
		channel->head = t->sleep_next;
		if (!channel->head)
			channel->tail = NULL;
		struct scheduler_cpu *cpu = t->owner;
		targets |= 1U << cpu->logical_id;
		uint64_t locked = spinlock_lock_irqsave(&cpu->lock);
		thread_enqueue(cpu, t);
		spinlock_unlock_irqrestore(&cpu->lock, locked);
		count++;
		if (one)
			break;
	}
	spinlock_unlock_irqrestore(&channel->lock, flags);
	if (targets) {
		struct scheduler_cpu *local = scheduler_cpu_current();
		if (local)
			targets &= ~(1U << local->logical_id);
		while (targets) {
			unsigned id = __builtin_ctz(targets);
			targets &= targets - 1;
			if (!(id ? smp_kick_cpu(id) : smp_kick_bsp())) {
				klog("panic: failed to wake sleeping CPU\n");
				kernel_halt();
			}
		}
	}
	return count;
}

size_t
thread_wakeup(struct sleep_channel *channel)
{
	return wake_channel(channel, false);
}

size_t
thread_wakeup_one(struct sleep_channel *channel)
{
	return wake_channel(channel, true);
}

void
scheduler_tick(void)
{
	if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE))
		return;
	struct scheduler_cpu *cpu = scheduler_cpu_current();
	// The boot stack may be inside a syscall, a driver or AP dispatch.
	// It enters the worker scheduler only at its existing safe points.
	if (!cpu || cpu->current == &boot_threads[cpu->logical_id])
		return;
	struct thread *self = cpu->current;
	uint64_t flags = spinlock_lock_irqsave(&cpu->lock);
	if (self->remaining)
		self->remaining--;
	bool due = self->remaining == 0;
	for (unsigned p = self->priority + 1; p < THREAD_PRIO_COUNT; p++)
		if (cpu->ready[p].head)
			due = true;
	if (!due || self->preempt_depth) {
		self->reschedule |= due;
		spinlock_unlock_irqrestore(&cpu->lock, flags);
		return;
	}
	// The ISR saved all interrupted registers on this worker's stack.
	// Its continuation returns through iretq when selected again.
	reschedule_locked(cpu, flags);
}

void
thread_yield(void)
{
	struct scheduler_cpu *cpu;
	struct thread *previous;
	struct thread *next;
	uint64_t flags;
	uint64_t lock_flags;

	flags = interrupt_state_disable();
	cpu = scheduler_cpu_current();
	if (!initialized || cpu == NULL) {
		interrupt_state_restore(flags);
		return;
	}
	if (!(flags & SPINLOCK_IRQ_ENABLED) || cpu->current->preempt_depth) {
		klog("panic: thread_yield with scheduling disabled\n");
		kernel_halt();
	}
	reap_dead_threads();
	lock_flags = spinlock_lock_irqsave(&cpu->lock);
	previous = cpu->current;
	next = pick_next(cpu);
	if (!next) {
		spinlock_unlock_irqrestore(&cpu->lock, lock_flags);
		interrupt_state_restore(flags);
		return;
	}
	thread_enqueue(cpu, previous);
	cpu->current = next;
	spinlock_unlock_irqrestore(&cpu->lock, lock_flags);
	// Keep IRQs masked until the new stack matches cpu->current.
	context_switch(&previous->saved_stack, next->saved_stack, &previous->running);
	interrupt_state_restore(flags);
}

static void
thread_exit(void)
{
	(void)interrupt_state_disable();
	struct scheduler_cpu *cpu = scheduler_cpu_current();
	struct thread *finished;
	struct thread *next;

	if (cpu == NULL) {
		for (;;)
			__asm__ volatile ("cli; hlt" : : : "memory");
	}
	uint64_t lock_flags = spinlock_lock_irqsave(&cpu->lock);
	finished = cpu->current;
	next = pick_next(cpu);
	if (finished == &boot_threads[cpu->logical_id]) {
		klog("panic: bootstrap thread exited\n");
		kernel_halt();
	}
	if (finished->locks_held || finished->preempt_depth) {
		klog("panic: kernel thread exited holding locks or preemption guards\n");
		kernel_halt();
	}
	thread_remove(finished);
	finished->dead_next = cpu->dead_threads;
	cpu->dead_threads = finished;
	cpu->current = next;
	spinlock_unlock_irqrestore(&cpu->lock, lock_flags);
	context_switch(&finished->saved_stack, next->saved_stack, &finished->running);
	for (;;)
		__asm__ volatile ("cli; hlt");
}

static void
thread_bootstrap(void)
{
	struct scheduler_cpu *cpu = scheduler_cpu_current();
	thread_entry entry;
	void *argument;

	if (cpu == NULL || cpu->current == NULL) {
		for (;;)
			__asm__ volatile ("cli; hlt" : : : "memory");
	}
	entry = cpu->current->entry;
	argument = cpu->current->argument;

	interrupt_state_restore(SPINLOCK_IRQ_ENABLED);
	entry(argument);
	thread_exit();
}
