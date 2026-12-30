#ifndef KERNEL_SYNC_H
#define KERNEL_SYNC_H

#include "kernel/scheduler.h"
#include "kernel/witness.h"

// Zero initialization is valid. Initialize only quiescent objects.
// Kernel thread context only. Blocking operations require a worker with
// interrupts enabled. The bootstrap thread can use try operations.
struct sync_waiter;
struct sync_queue {
	struct spinlock guard;
	struct sync_waiter *first, *last;
};

struct mtx {
	struct sync_queue queue;
	struct thread *owner;
	enum thread_priority lent;
	struct witness_lock witness;
};

#define MTX_INITIALIZER { 0 }
#define MTX_NAMED(label) { .witness = { .name = (label) } }

void mtx_init(struct mtx *m);
// Waiters lend priority transitively. A mutex dependency cycle returns
// false without joining the queue. Equal-priority waiters retain FIFO.
bool mtx_lock(struct mtx *m);
bool mtx_trylock(struct mtx *m);
bool mtx_owned(struct mtx *m);
bool mtx_unlock(struct mtx *m);

struct cv {
	struct sync_queue queue;
	struct mtx *mutex;
};

#define CV_INITIALIZER { 0 }

void cv_init(struct cv *cv);
// Always check the predicate in a loop under the same mutex. A successful
// wait has reacquired it. Invalid entry leaves ownership unchanged.
// Avoid holding unrelated locks across waits. A cycle during reacquisition
// returns false without ownership.
bool cv_wait(struct cv *cv, struct mtx *m);
bool cv_signal(struct cv *cv);
size_t cv_broadcast(struct cv *cv);

struct rwlock {
	struct sync_queue queue;
	struct thread *writer;
	size_t readers;
	struct witness_lock witness;
};

#define RW_INITIALIZER { 0 }
#define RW_NAMED(label) { .witness = { .name = (label) } }

void rw_init(struct rwlock *rw);
bool rw_rlock(struct rwlock *rw);
bool rw_try_rlock(struct rwlock *rw);
bool rw_runlock(struct rwlock *rw);
bool rw_wlock(struct rwlock *rw);
bool rw_try_wlock(struct rwlock *rw);
bool rw_wunlock(struct rwlock *rw);
bool rw_rowned(struct rwlock *rw);
bool rw_wowned(struct rwlock *rw);

#endif
