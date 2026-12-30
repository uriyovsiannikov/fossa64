#include "kernel/sync.h"
#include "kernel/log.h"
#include "kernel/heap.h"
#include "thread.h"

// Private channels allow an exact FIFO handoff even if a signal arrives
// between dropping the queue guard and entering the scheduler. Waiters
// live on the sleeping worker's stack and require no heap allocation.
struct sync_waiter {
	struct sync_waiter *next;
	struct thread *thread;
	struct sleep_channel ready;
	bool writer;
};

static void
park(struct sync_queue *q, uint64_t flags, struct sync_waiter *w)
{
	// A fresh private channel is built on each waiting stack. Its
	// internal guard has no persistent instance identity.
	w->ready.lock.witness_id = UINT32_MAX;
	uint64_t seq = thread_sleep_snapshot(&w->ready);
	if (q->last)
		q->last->next = w;
	else
		q->first = w;
	q->last = w;
	spinlock_unlock_irqrestore(&q->guard, flags);
	if (!thread_sleep(&w->ready, seq)) {
		klog("panic: invalid lock sleep context\n");
		kernel_halt();
	}
}

// Caller holds the queue guard. Never touch w after publishing the wake.
static void
resume_first(struct sync_queue *q)
{
	struct sync_waiter *w = q->first;
	q->first = w->next;
	if (!q->first)
		q->last = NULL;
	thread_wakeup_one(&w->ready);
}

// Lock order: mutex queue guard, turnstile, one CPU queue at a time.
// Uncontended operations never take the turnstile lock. An owner link
// followed through blocked_on is stable until handoff under this lock.
static struct spinlock turnstile = SPINLOCK_INITIALIZER;

static enum thread_priority
effective(struct thread *t)
{
	for (int p = THREAD_PRIO_COUNT - 1; p > (int)t->base_priority; p--)
		if (t->donations[p])
			return (enum thread_priority)p;
	return t->base_priority;
}

static bool
lend_priority(struct mtx *m, struct thread *self)
{
	// Reject a dependency cycle before publishing any donation.
	for (struct mtx *p = m; p; p = p->owner->blocked_on)
		if (p->owner == self)
			return false;
	self->blocked_on = m;
	enum thread_priority priority = self->priority;
	while (m) {
		struct thread *owner = m->owner;
		// Never inspect a downstream queue without its guard. The
		// donation is published before its waiter actually parks.
		if (m->lent != THREAD_PRIO_COUNT && m->lent >= priority)
			break;
		if (m->lent != THREAD_PRIO_COUNT)
			owner->donations[m->lent]--;
		m->lent = priority;
		owner->donations[priority]++;
		if (owner->priority >= priority)
			break;
		thread_reprioritize(owner, priority);
		m = owner->blocked_on;
	}
	return true;
}

// The former owner is running and the successor is no longer blocked.
// Neither can have an outgoing donation to adjust after this transfer.
static void
handoff(struct mtx *m)
{
	struct sync_queue *q = &m->queue;
	struct sync_waiter *best = q->first, *before = NULL;
	enum thread_priority remaining = THREAD_PRIO_LOW;
	for (struct sync_waiter *w = q->first; w->next; w = w->next) {
		struct sync_waiter *candidate = w->next;
		if (candidate->thread->priority > best->thread->priority) {
			remaining = best->thread->priority;
			best = candidate;
			before = w;
		} else if (candidate->thread->priority > remaining) {
			remaining = candidate->thread->priority;
		}
	}
	// Move only the selected waiter. Equal priorities retain FIFO order.
	if (before) {
		before->next = best->next;
		if (q->last == best)
			q->last = before;
		best->next = q->first;
		q->first = best;
	}
	struct thread *old = m->owner;
	old->donations[m->lent]--;
	thread_reprioritize(old, effective(old));
	struct thread *next = best->thread;
	m->owner = next;
	next->blocked_on = NULL;
	m->lent = best->next ? remaining : THREAD_PRIO_COUNT;
	if (best->next) {
		next->donations[remaining]++;
		thread_reprioritize(next, effective(next));
	}
}

void
mtx_init(struct mtx *m)
{
	*m = (struct mtx)MTX_INITIALIZER;
}

static bool
acquire(struct mtx *m, bool wait)
{
	struct thread *self = thread_current();
	if (!self || (wait && !thread_can_sleep()))
		return false;
	struct sync_queue *q = &m->queue;
	uint64_t flags = spinlock_lock_irqsave(&q->guard);
	if (m->owner == self || (!wait && m->owner) ||
	    !witness_enter(self, &m->witness, false, wait)) {
		spinlock_unlock_irqrestore(&q->guard, flags);
		return false;
	}
	if (m->owner == NULL) {
		m->lent = THREAD_PRIO_COUNT;
		m->owner = self;
		witness_acquired(m->witness.id, false, LOCK_NO_WAIT);
		self->locks_held++;
		spinlock_unlock_irqrestore(&q->guard, flags);
		return true;
	}
	uint64_t start = lockprof_wait_start();
	struct sync_waiter waiter = { .thread = self };
	uint64_t locked = spinlock_lock_irqsave(&turnstile);
	bool allowed = lend_priority(m, self);
	spinlock_unlock_irqrestore(&turnstile, locked);
	if (!allowed) {
		witness_cancel(self, &m->witness);
		spinlock_unlock_irqrestore(&q->guard, flags);
		return false;
	}
	// Pin the waiter through ownership handoff and priority donation.
	self->locks_held++;
	park(q, flags, &waiter);
	witness_acquired(m->witness.id, false, start);
	return true;
}

bool
mtx_lock(struct mtx *m)
{
	return acquire(m, true);
}

bool
mtx_trylock(struct mtx *m)
{
	return acquire(m, false);
}

bool
mtx_owned(struct mtx *m)
{
	struct thread *self = thread_current();
	uint64_t flags = spinlock_lock_irqsave(&m->queue.guard);
	bool owned = self && m->owner == self;
	spinlock_unlock_irqrestore(&m->queue.guard, flags);
	return owned;
}

bool
mtx_unlock(struct mtx *m)
{
	struct thread *self = thread_current();
	struct sync_queue *q = &m->queue;
	uint64_t flags = spinlock_lock_irqsave(&q->guard);
	if (!self || m->owner != self) {
		spinlock_unlock_irqrestore(&q->guard, flags);
		return false;
	}
	witness_leave(self, &m->witness, LOCK_NO_WAIT);
	self->locks_held--;
	if (q->first) {
		uint64_t locked = spinlock_lock_irqsave(&turnstile);
		handoff(m);
		spinlock_unlock_irqrestore(&turnstile, locked);
		resume_first(q);
	} else {
		m->owner = NULL;
	}
	spinlock_unlock_irqrestore(&q->guard, flags);
	return true;
}

void
cv_init(struct cv *cv)
{
	*cv = (struct cv)CV_INITIALIZER;
}

bool
cv_wait(struct cv *cv, struct mtx *m)
{
	if (!thread_can_sleep())
		return false;
	struct sync_waiter waiter = { .thread = thread_current() };
	struct sync_queue *q = &cv->queue;
	uint64_t flags = spinlock_lock_irqsave(&q->guard);
	// A signal cannot pass the queue guard between unlock and enqueue.
	if ((cv->mutex && cv->mutex != m) || !mtx_unlock(m)) {
		spinlock_unlock_irqrestore(&q->guard, flags);
		return false;
	}
	cv->mutex = m;
	park(q, flags, &waiter);
	return mtx_lock(m);
}

static size_t
cv_wake(struct cv *cv, bool all)
{
	struct sync_queue *q = &cv->queue;
	uint64_t flags = spinlock_lock_irqsave(&q->guard);
	size_t count = 0;
	while (q->first) {
		resume_first(q);
		count++;
		if (!all)
			break;
	}
	if (!q->first)
		cv->mutex = NULL;
	spinlock_unlock_irqrestore(&q->guard, flags);
	return count;
}

bool
cv_signal(struct cv *cv)
{
	return cv_wake(cv, false) != 0;
}

size_t
cv_broadcast(struct cv *cv)
{
	return cv_wake(cv, true);
}

void
rw_init(struct rwlock *rw)
{
	*rw = (struct rwlock)RW_INITIALIZER;
}

#define READ_SLOTS (sizeof(((struct read_holds *)0)->locks) / sizeof(struct rwlock *))

bool
rw_rowned(struct rwlock *rw)
{
	struct thread *self = thread_current();
	if (!self)
		return false;
	for (struct read_holds *b = &self->reads; b; b = b->next)
		for (size_t n = 0; n < READ_SLOTS; n++)
			if (b->locks[n] == rw)
				return true;
	return false;
}

bool
rw_wowned(struct rwlock *rw)
{
	struct thread *self = thread_current();
	uint64_t flags = spinlock_lock_irqsave(&rw->queue.guard);
	bool owned = self && rw->writer == self;
	spinlock_unlock_irqrestore(&rw->queue.guard, flags);
	return owned;
}

// Reserve before taking the queue guard so handoff never needs memory.
static uint64_t *
reserve_read(struct thread *self, struct rwlock *rw)
{
	for (struct read_holds *b = &self->reads; b; b = b->next) {
		for (size_t n = 0; n < READ_SLOTS; n++) {
			if (!b->locks[n]) {
				b->locks[n] = rw;
				return &b->acquired_ns[n];
			}
		}
	}
	struct read_holds *b = kmalloc(sizeof(*b), M_THREAD, M_NOWAIT | M_ZERO);
	if (!b)
		return NULL;
	b->locks[0] = rw;
	b->next = self->reads.next;
	self->reads.next = b;
	return &b->acquired_ns[0];
}

static bool
drop_read(struct thread *self, struct rwlock *rw, uint64_t *start)
{
	struct read_holds *prev = NULL;
	for (struct read_holds *b = &self->reads; b; prev = b, b = b->next) {
		for (size_t n = 0; n < READ_SLOTS; n++) {
			if (b->locks[n] != rw)
				continue;
			if (start)
				*start = b->acquired_ns[n];
			b->locks[n] = NULL;
			if (prev) {
				for (size_t j = 0; j < READ_SLOTS; j++)
					if (b->locks[j])
						return true;
				prev->next = b->next;
				if (!kfree(b, M_THREAD))
					kernel_halt();
			}
			return true;
		}
	}
	return false;
}

static bool
rw_acquire(struct rwlock *rw, bool writer, bool wait)
{
	struct thread *self = thread_current();
	if (!self || (wait && !thread_can_sleep()) || rw_rowned(rw))
		return false;
	uint64_t *read_start = writer ? NULL : reserve_read(self, rw);
	if (!writer && !read_start)
		return false;
	struct sync_queue *q = &rw->queue;
	uint64_t flags = spinlock_lock_irqsave(&q->guard);
	bool available = !q->first && !rw->writer && (!writer || !rw->readers);
	// A FIFO reader can block behind a queued writer. Both modes
	// therefore participate in the same lock order graph.
	if ((!wait && !available) || rw->writer == self ||
	    !witness_enter(self, &rw->witness, true, wait)) {
		spinlock_unlock_irqrestore(&q->guard, flags);
		if (!writer)
			drop_read(self, rw, NULL);
		return false;
	}
	uint64_t start = LOCK_NO_WAIT;
	self->locks_held++;
	if (available) {
		if (writer)
			rw->writer = self;
		else
			rw->readers++;
		spinlock_unlock_irqrestore(&q->guard, flags);
	} else {
		start = lockprof_wait_start();
		struct sync_waiter waiter = { .thread = self, .writer = writer };
		park(q, flags, &waiter);
	}
	uint64_t acquired = witness_acquired(rw->witness.id, false, start);
	if (read_start)
		*read_start = acquired;
	return true;
}

bool rw_rlock(struct rwlock *rw) { return rw_acquire(rw, false, true); }
bool rw_try_rlock(struct rwlock *rw) { return rw_acquire(rw, false, false); }
bool rw_wlock(struct rwlock *rw) { return rw_acquire(rw, true, true); }
bool rw_try_wlock(struct rwlock *rw) { return rw_acquire(rw, true, false); }

static bool
rw_release(struct rwlock *rw, bool writer)
{
	struct thread *self = thread_current();
	uint64_t start = LOCK_NO_WAIT;
	if (!self || (!writer && !drop_read(self, rw, &start)))
		return false;
	struct sync_queue *q = &rw->queue;
	uint64_t flags = spinlock_lock_irqsave(&q->guard);
	if (writer) {
		if (rw->writer != self) {
			spinlock_unlock_irqrestore(&q->guard, flags);
			return false;
		}
		rw->writer = NULL;
	} else {
		rw->readers--;
	}
	witness_leave(self, &rw->witness, start);
	self->locks_held--;
	// Give the lock to one writer or the entire leading group of readers.
	if (!rw->readers && q->first) {
		if (q->first->writer) {
			rw->writer = q->first->thread;
			resume_first(q);
		} else {
			do {
				rw->readers++;
				resume_first(q);
			} while (q->first && !q->first->writer);
		}
	}
	spinlock_unlock_irqrestore(&q->guard, flags);
	return true;
}

bool rw_runlock(struct rwlock *rw) { return rw_release(rw, false); }
bool rw_wunlock(struct rwlock *rw) { return rw_release(rw, true); }
