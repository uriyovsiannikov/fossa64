#ifndef KERNEL_SYNC_H
#define KERNEL_SYNC_H

#include "kernel/scheduler.h"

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
};

#define MTX_INITIALIZER { 0 }

void mtx_init(struct mtx *m);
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
// wait has reacquired it. A rejected call leaves ownership unchanged.
bool cv_wait(struct cv *cv, struct mtx *m);
bool cv_signal(struct cv *cv);
size_t cv_broadcast(struct cv *cv);

#endif
