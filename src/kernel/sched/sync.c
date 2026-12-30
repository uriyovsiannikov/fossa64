#include "kernel/sync.h"
#include "kernel/log.h"
#include "thread.h"

// Private channels allow an exact FIFO handoff even if a signal arrives
// between dropping the queue guard and entering the scheduler. Waiters
// live on the sleeping worker's stack and require no heap allocation.
struct sync_waiter {
	struct sync_waiter *next;
	struct thread *thread;
	struct sleep_channel ready;
};

static void
park(struct sync_queue *q, uint64_t flags, struct sync_waiter *w)
{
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
	if (m->owner == NULL) {
		m->owner = self;
		self->locks_held++;
		spinlock_unlock_irqrestore(&q->guard, flags);
		return true;
	}
	if (!wait || m->owner == self) {
		spinlock_unlock_irqrestore(&q->guard, flags);
		return false;
	}
	struct sync_waiter waiter = { .thread = self };
	park(q, flags, &waiter);
	self->locks_held++;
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
	// Reserve the mutex before waking the oldest waiter. A newcomer
	// cannot steal it while the selected thread is still runnable.
	self->locks_held--;
	m->owner = q->first ? q->first->thread : NULL;
	if (q->first)
		resume_first(q);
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
