#include <assert.h>
#include "kernel/block_silliconfs.h"
#include "kernel/errno.h"

uint64_t timer_ticks(void) { return 0; }
bool timer_realtime_epoch(uint64_t *sec) { (void)sec; return false; }

static unsigned calls;
static uint64_t expected;
static uint32_t length;

static int
discard(struct block_device *d, uint64_t start, uint32_t count)
{
	assert(!d->parent && start == expected && count == length);
	calls++;
	return 0;
}

int
main(void)
{
	struct block_device_operations ops = { .discard = discard };
	for (unsigned scale = 1; scale <= 8; scale *= 8) {
		struct block_device parent = {
			.name = "disk", .registered = true, .sector_count = 1ULL << 36,
			.logical_sector_size = 4096 / scale, .operations = &ops
		};
		struct block_device part = {0};
		uint64_t base = (1ULL << 33) + 32;
		assert(!block_partition_prepare(&part, &parent, base, 100 * scale, 1));
		part.registered = true;
		struct block_silliconfs_adapter adapter;
		assert(block_silliconfs_init(&adapter, &part));
		struct silliconfs_device *fs = &adapter.filesystem;
		expected = base + 98 * scale;
		length = 2 * scale;
		assert(!fs->discard(fs->context, 98, 2));
		assert(fs->discard(fs->context, 99, 2) == -EINVAL);
		assert(fs->discard(fs->context, 0, 0) == -EINVAL);
		assert(fs->discard(fs->context, UINT32_MAX, 1) == -EINVAL);
		ops.discard = NULL;
		assert(fs->discard(fs->context, 98, 2) == -EOPNOTSUPP);
		ops.discard = discard;
	}
	assert(calls == 2);
}
