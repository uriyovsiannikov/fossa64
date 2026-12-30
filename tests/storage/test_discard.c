#include <assert.h>
#include <string.h>
#include "abi/sysctl.h"
#include "kernel/block_silliconfs.h"
#include "kernel/errno.h"

static uint64_t now;
uint64_t timer_uptime_ns(void) { return now; }
uint64_t timer_ticks(void) { return 0; }
bool timer_realtime_epoch(uint64_t *sec) { (void)sec; return false; }

static int io_result;
static int nested;
static _Alignas(4096) unsigned char data[8192];

static int
read_sectors(struct block_device *d, uint64_t first, uint32_t count, void *buf)
{
	assert(!d->parent && first > 0 && buf == data);
	assert((uint64_t)count * d->logical_sector_size == sizeof data);
	if (nested == 1) {
		nested = 2;
		now += 3;
		assert(!block_write(d, first, count, buf));
		now += 4;
		nested = 0;
	} else if (nested == 2) {
		struct os_diskstats live;
		now += 5;
		assert(block_disk_snapshot(d, &live));
		assert(live.active == 2 && live.busy_ns == 8);
	} else if (io_result) {
		now += 2;
	}
	return io_result;
}

static int
write_sectors(struct block_device *d, uint64_t first, uint32_t count, const void *buf)
{
	return read_sectors(d, first, count, (void *)buf);
}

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
	struct block_device_operations ops = {
		.read = read_sectors, .write = write_sectors, .discard = discard
	};
	for (unsigned scale = 1; scale <= 8; scale *= 8) {
		struct block_device parent = {
			.name = "disk", .registered = true, .sector_count = 1ULL << 36,
			.logical_sector_size = 4096 / scale, .operations = &ops
		};
		struct block_device part = {0};
		uint64_t base = (1ULL << 33) + 32;
		assert(!block_partition_prepare(&part, &parent, base, 100 * scale, 1));
		part.registered = true;
		struct block_io_stats before, after;
		block_io_snapshot(&before);
		io_result = 0;
		assert(!block_read(&part, 1, 2 * scale, data));
		assert(!block_write(&part, 1, 2 * scale, data));
		assert(!block_read(&parent, 1, 2 * scale, data));
		io_result = -EIO;
		assert(block_read(&part, 1, 2 * scale, data) == -EIO);
		io_result = 1;
		assert(block_write(&part, 1, 2 * scale, data) == -EIO);
		assert(block_write(&part, 1, 0, data) == -EINVAL);
		block_io_snapshot(&after);
		assert(after.reads == before.reads + 2 && after.writes == before.writes + 1);
		assert(after.read_bytes == before.read_bytes + 2 * sizeof data);
		assert(after.written_bytes == before.written_bytes + sizeof data);
		struct os_diskstats disk;
		assert(!block_disk_snapshot(&part, &disk));
		assert(block_disk_snapshot(&parent, &disk));
		assert(!strcmp(disk.name, "disk") && disk.sector_size == 4096 / scale);
		assert(disk.reads == 2 && disk.writes == 1 && disk.errors == 2);
		assert(disk.read_bytes == 16384 && disk.written_bytes == 8192);
		assert(disk.busy_ns == 4 && !disk.read_ns && !disk.write_ns);
		now += 100;
		io_result = 0;
		nested = 1;
		struct block_device other = {
			.name = "other", .registered = true, .sector_count = 100,
			.logical_sector_size = 4096 / scale, .operations = &ops
		};
		assert(!block_read(&other, 1, 2 * scale, data));
		now += 100;
		assert(block_disk_snapshot(&other, &disk));
		assert(!strcmp(disk.name, "other") && !disk.active && !disk.errors);
		assert(disk.read_ns == 12 && disk.write_ns == 5 && disk.busy_ns == 12);
		assert(disk.reads == 1 && disk.writes == 1);
		assert(block_disk_snapshot(&parent, &disk) && disk.busy_ns == 4);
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
