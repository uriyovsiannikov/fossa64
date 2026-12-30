#include <assert.h>
#include <stdio.h>
#include "kernel/sync.h"

static struct mtx mutex = MTX_INITIALIZER;
static unsigned order;

static void
contender(void *arg)
{
	assert(!mtx_owned(&mutex) && !mtx_unlock(&mutex));
	assert(!mtx_trylock(&mutex));
	assert(mtx_lock(&mutex) && mtx_owned(&mutex));
	assert(!mtx_lock(&mutex) && !mtx_trylock(&mutex));
	assert(++order == (uintptr_t)arg);
	assert(mtx_unlock(&mutex) && !mtx_owned(&mutex));
}

// The bootstrap thread drives cooperative workers until all stacks are reaped.
static void
drain(void)
{
	for (unsigned n = 0; scheduler_has_work(); n++) {
		assert(n < 100);
		thread_yield();
	}
}

void
test_sync(void)
{
	assert(!mtx_lock(&mutex) && mtx_trylock(&mutex));
	for (uintptr_t n = 1; n <= 3; n++)
		assert(thread_create_on_cpu(0, contender, (void *)n));
	drain();
	assert(!order && mtx_owned(&mutex));
	assert(mtx_unlock(&mutex) && !mtx_trylock(&mutex));
	drain();
	assert(order == 3 && mtx_trylock(&mutex) && mtx_unlock(&mutex));
	puts("sync: mutex ownership and FIFO handoff passed");
}
