/* Exercise publication while the receive path is inside the base filter. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdio.h>

#include "kernel/pcc.h"
#include "kernel/pcc_native.h"

enum { READERS = 4, ROUNDS = 512 };
static pthread_barrier_t entered, published;

static void
meet(pthread_barrier_t *barrier)
{
	int rc = pthread_barrier_wait(barrier);
	assert(rc == 0 || rc == PTHREAD_BARRIER_SERIAL_THREAD);
}

static unsigned int
base(const uint8_t *frame, size_t length)
{
	assert(length == 2);
	if (frame[1]) {
		meet(&entered);
		meet(&published);
	}
	return 1;
}

#define DENY(n) static unsigned int deny_##n(const uint8_t *frame, size_t length) \
	{ assert(length == 2); return frame[0] != (n); }
DENY(0)
DENY(1)
DENY(2)
DENY(3)
static const pcc_entry layers[] = {deny_0, deny_1, deny_2, deny_3};
_Static_assert(sizeof(layers) / sizeof(*layers) == PCC_EXTRA_LIMIT, "test each layer");

static void *
receive(void *unused)
{
	for (unsigned int stage = 0; stage < PCC_EXTRA_LIMIT; stage++) {
		uint8_t frame[] = {stage, 1};
		/* This frame began before publication and uses the old snapshot. */
		assert(pcc_accept(frame, sizeof(frame)));
		struct pcc_stats s = pcc_snapshot();
		assert(s.additional == stage + 1 && s.instructions == stage + 2);
		assert(s.max_steps == stage + 2 && s.native);
		frame[1] = 0;
		for (unsigned int i = 0; i < ROUNDS; i++) {
			for (frame[0] = 0; frame[0] < PCC_EXTRA_LIMIT; frame[0]++)
				assert(pcc_accept(frame, sizeof(frame)) == (frame[0] > stage));
		}
	}
	return unused;
}

int
main(void)
{
	struct pcc_program marker = {.count = 1, .code = {{.rank = 1}}};
	assert(!pthread_barrier_init(&entered, NULL, READERS + 1));
	assert(!pthread_barrier_init(&published, NULL, READERS + 1));
	assert(pcc_publish_native(&marker, base, false));
	pthread_t threads[READERS];
	for (size_t i = 0; i < READERS; i++)
		assert(!pthread_create(&threads[i], NULL, receive, NULL));
	uint64_t accepted = 0, dropped = 0;
	for (unsigned int i = 0; i < PCC_EXTRA_LIMIT; i++) {
		meet(&entered);
		assert(pcc_publish_native(&marker, layers[i], true));
		meet(&published);
		accepted += READERS * (1 + ROUNDS * (PCC_EXTRA_LIMIT - i - 1));
		dropped += READERS * ROUNDS * (i + 1);
	}
	for (size_t i = 0; i < READERS; i++)
		assert(!pthread_join(threads[i], NULL));
	struct pcc_stats s = pcc_snapshot();
	assert(s.accepted == accepted && s.dropped == dropped);
	assert(!pthread_barrier_destroy(&entered));
	assert(!pthread_barrier_destroy(&published));
	puts("PCC publication: in-flight snapshots, later restrictions and concurrent counters passed");
}
