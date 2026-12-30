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

static struct cv available = CV_INITIALIZER;
static unsigned tokens, done;

static void
consumer(void *arg)
{
	assert(!cv_wait(&available, &mutex));
	assert(mtx_lock(&mutex));
	while (!tokens) {
		assert(cv_wait(&available, &mutex));
		assert(mtx_owned(&mutex));
	}
	tokens--;
	assert(++done == (uintptr_t)arg);
	assert(mtx_unlock(&mutex));
}

static void
wrong_mutex(void *arg)
{
	(void)arg;
	struct mtx other;
	mtx_init(&other);
	assert(mtx_lock(&other));
	assert(!cv_wait(&available, &other));
	assert(mtx_owned(&other) && mtx_unlock(&other));
}

static void
conditions(void)
{
	assert(!cv_signal(&available) && !cv_broadcast(&available));
	for (uintptr_t n = 1; n <= 3; n++)
		assert(thread_create_on_cpu(0, consumer, (void *)n));
	assert(thread_create_on_cpu(0, wrong_mutex, NULL));
	drain();
	assert(!done && mtx_trylock(&mutex));
	assert(!cv_wait(&available, &mutex) && mtx_owned(&mutex));
	tokens = 1;
	assert(cv_signal(&available));
	drain();
	assert(!done && mtx_unlock(&mutex));
	drain();
	assert(done == 1 && !tokens);
	assert(mtx_trylock(&mutex));
	tokens = 2;
	assert(cv_broadcast(&available) == 2 && mtx_unlock(&mutex));
	drain();
	assert(done == 3 && !tokens);
	puts("sync: signal, broadcast and mutex reacquisition passed");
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
	conditions();
}
