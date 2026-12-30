#include <string.h>

#include "kernel/block.h"
#include "abi/sysctl.h"
#include "kernel/errno.h"
#include "kernel/timer.h"

static struct block_device *devices[BLOCK_DEVICE_MAX];
static size_t device_count;
static struct block_io_stats totals;

void
block_io_snapshot(struct block_io_stats *out)
{
	out->reads = __atomic_load_n(&totals.reads, __ATOMIC_RELAXED);
	out->writes = __atomic_load_n(&totals.writes, __ATOMIC_RELAXED);
	out->read_bytes = __atomic_load_n(&totals.read_bytes, __ATOMIC_RELAXED);
	out->written_bytes = __atomic_load_n(&totals.written_bytes, __ATOMIC_RELAXED);
}

// Partitions forward requests through the parent. Count the parent only.
static uint64_t
io_begin(struct block_device *device)
{
	if (device->parent)
		return 0;
	struct block_meter *m = &device->meter;
	uint64_t flags = spinlock_lock_irqsave(&m->lock);
	uint64_t start = timer_uptime_ns();
	if (!m->active++)
		m->busy_start = start;
	spinlock_unlock_irqrestore(&m->lock, flags);
	return start;
}

static void
io_end(struct block_device *device, uint32_t sectors, bool write,
    uint64_t start, int error)
{
	if (device->parent)
		return;
	struct block_meter *m = &device->meter;
	uint64_t bytes = (uint64_t)sectors * device->logical_sector_size;
	uint64_t flags = spinlock_lock_irqsave(&m->lock);
	uint64_t now = timer_uptime_ns();
	uint64_t elapsed = now >= start ? now - start : 0;
	if (!--m->active && now >= m->busy_start)
		m->busy_ns += now - m->busy_start;
	if (error) {
		m->errors++;
	} else if (write) {
		m->io.writes++;
		m->io.written_bytes += bytes;
		m->write_ns += elapsed;
	} else {
		m->io.reads++;
		m->io.read_bytes += bytes;
		m->read_ns += elapsed;
	}
	spinlock_unlock_irqrestore(&m->lock, flags);
	if (error)
		return;
	__atomic_fetch_add(write ? &totals.writes : &totals.reads, 1, __ATOMIC_RELAXED);
	__atomic_fetch_add(write ? &totals.written_bytes : &totals.read_bytes,
	    bytes, __ATOMIC_RELAXED);
}

_Static_assert(BLOCK_DEVICE_NAME_MAX < sizeof(((struct os_diskstats *)0)->name),
    "disk statistics name too small");

bool
block_disk_snapshot(struct block_device *device, struct os_diskstats *out)
{
	if (!device || !device->registered || device->parent)
		return false;
	struct block_meter *m = &device->meter;
	uint64_t flags = spinlock_lock_irqsave(&m->lock);
	uint64_t now = timer_uptime_ns();
	uint64_t busy = m->busy_ns;
	// Include the part of an unfinished busy period visible at this sample.
	if (m->active && now >= m->busy_start)
		busy += now - m->busy_start;
	*out = (struct os_diskstats){
		.version = OS_DISKSTATS_VERSION,
		.sector_size = device->logical_sector_size,
		.uptime_ns = now, .busy_ns = busy, .active = m->active,
		.errors = m->errors, .reads = m->io.reads, .writes = m->io.writes,
		.read_bytes = m->io.read_bytes, .written_bytes = m->io.written_bytes,
		.read_ns = m->read_ns, .write_ns = m->write_ns
	};
	spinlock_unlock_irqrestore(&m->lock, flags);
	memcpy(out->name, device->name, strlen(device->name));
	return true;
}

int
block_device_register(struct block_device *device)
{
	size_t i;

	if (device == NULL || device->name[0] == '\0' ||
	    memchr(device->name, '\0', sizeof(device->name)) == NULL ||
	    (device->logical_sector_size != 512 &&
		device->logical_sector_size != 4096) ||
	    device->sector_count == 0 ||
	    device->sector_count > UINT64_MAX / device->logical_sector_size ||
	    device->operations == NULL || device->operations->read == NULL ||
	    device->operations->write == NULL || device->registered ||
	    device->references != 0)
		return -EINVAL;
	for (i = 0; i < device_count; i++)
		if (devices[i] == device || strcmp(devices[i]->name, device->name) == 0)
			return -EEXIST;
	if (device_count == BLOCK_DEVICE_MAX)
		return -ENOSPC;
	if (device->parent &&
	    (!device->parent->registered || device->parent->parent ||
		!block_device_get(device->parent)))
		return -EINVAL;
	device->meter = (struct block_meter){0};
	device->references = 1;
	devices[device_count++] = device;
	device->registered = true;
	return 0;
}

size_t
block_device_count(void)
{
	return device_count;
}

struct block_device *
block_device_at(size_t index)
{
	return index < device_count ? devices[index] : NULL;
}

static int
validate_io(struct block_device *device, uint64_t first_sector,
	uint32_t sector_count, const void *buffer)
{
	if (device == NULL || !device->registered || buffer == NULL ||
	    sector_count == 0 || ((uintptr_t)buffer % device->logical_sector_size) != 0)
		return -EINVAL;
	if (first_sector >= device->sector_count ||
	    sector_count > device->sector_count - first_sector)
		return -EINVAL;
	if ((uint64_t)sector_count > SIZE_MAX / device->logical_sector_size)
		return -EOVERFLOW;
	return 0;
}

int
block_read(struct block_device *device, uint64_t first_sector,
	uint32_t sector_count, void *buffer)
{
	int error = validate_io(device, first_sector, sector_count, buffer);
	if (error != 0)
		return error;
	uint64_t start = io_begin(device);
	error = device->operations->read(device, first_sector, sector_count, buffer);
	io_end(device, sector_count, false, start, error);
	return error <= 0 ? error : -EIO;
}

int
block_write(struct block_device *device, uint64_t first_sector,
	uint32_t sector_count, const void *buffer)
{
	int error = validate_io(device, first_sector, sector_count, buffer);
	if (error != 0)
		return error;
	uint64_t start = io_begin(device);
	error = device->operations->write(device, first_sector, sector_count, buffer);
	io_end(device, sector_count, true, start, error);
	return error <= 0 ? error : -EIO;
}

int
block_discard(struct block_device *device, uint64_t first, uint32_t count)
{
	if (!device || !device->registered || !count || first >= device->sector_count ||
	    count > device->sector_count - first)
		return -EINVAL;
	if (device->parent) {
		if (first > UINT64_MAX - device->first_sector)
			return -EOVERFLOW;
		return block_discard(device->parent, device->first_sector + first, count);
	}
	if (!device->operations->discard)
		return -EOPNOTSUPP;
	int error = device->operations->discard(device, first, count);
	return error > 0 ? -EIO : error;
}

int
block_flush(struct block_device *device)
{
	int error;

	if (device == NULL || !device->registered)
		return -EINVAL;
	if (device->operations->flush == NULL)
		return -EOPNOTSUPP;
	error = device->operations->flush(device);
	return error <= 0 ? error : -EIO;
}

static int
partition_read(
    struct block_device *device, uint64_t sector, uint32_t count, void *buffer)
{
	return block_read(
	    device->parent, device->first_sector + sector, count, buffer);
}

static int
partition_write(struct block_device *device, uint64_t sector, uint32_t count,
    const void *buffer)
{
	return block_write(
	    device->parent, device->first_sector + sector, count, buffer);
}

static int
partition_flush(struct block_device *device)
{
	return block_flush(device->parent);
}

static const struct block_device_operations partition_operations = {
    .read = partition_read,
    .write = partition_write,
    .flush = partition_flush,
};

int
block_partition_prepare(struct block_device *partition,
    struct block_device *parent, uint64_t first_sector, uint64_t sector_count,
    uint32_t number)
{
	char digits[10];
	size_t length = 0, used;
	if (partition == NULL || parent == NULL || !parent->registered ||
	    parent->parent != NULL || number == 0 || sector_count == 0 ||
	    first_sector >= parent->sector_count ||
	    sector_count > parent->sector_count - first_sector ||
	    partition->registered || partition->references)
		return -EINVAL;
	*partition = (struct block_device){
	    .logical_sector_size = parent->logical_sector_size,
	    .sector_count = sector_count,
	    .parent = parent,
	    .first_sector = first_sector,
	    .partition_number = number,
	    .operations = &partition_operations,
	};
	used = strlen(parent->name);
	uint32_t value = number;
	do {
		digits[length++] = (char)('0' + value % 10);
		value /= 10;
	} while (value);
	if (used + length + 1 > BLOCK_DEVICE_NAME_MAX)
		return -ENAMETOOLONG;
	memcpy(partition->name, parent->name, used);
	partition->name[used++] = 'p';
	while (length)
		partition->name[used++] = digits[--length];
	partition->name[used] = 0;
	return 0;
}

static bool
ancestor(const struct block_device *parent, const struct block_device *child)
{
	return parent == child || child->parent == parent;
}

bool
block_raw_write_allowed(const struct block_device *device)
{
	if (device == NULL || !device->registered)
		return false;
	for (size_t i = 0; i < device_count; i++)
		if (devices[i]->mounted &&
		    (ancestor(device, devices[i]) ||
			ancestor(devices[i], device)))
			return false;
	return true;
}

bool
block_device_get(struct block_device *device)
{
	if (!device || !device->references || device->references == UINT32_MAX)
		return false;
	device->references++;
	return true;
}

void
block_device_put(struct block_device *device)
{
	if (!device || !device->references)
		return;
	if (--device->references == 0) {
		struct block_device *parent = device->parent;
		void (*destroy)(struct block_device *) = device->destroy;
		if (parent)
			block_device_put(parent);
		if (destroy)
			destroy(device);
	}
}

// called at BSP filesystem safe points. all checks precede publication
int
block_replace_partitions(
    struct block_device *parent, struct block_device **parts, size_t count)
{
	struct block_device *view[BLOCK_DEVICE_MAX], *retired[BLOCK_DEVICE_MAX];
	size_t keep = 0, old = 0;
	if (!parent || !parent->registered || parent->parent ||
	    (count && !parts))
		return -EINVAL;
	if (!block_raw_write_allowed(parent))
		return -EBUSY;
	for (size_t i = 0; i < device_count; i++) {
		if (devices[i]->parent == parent)
			retired[old++] = devices[i];
		else
			view[keep++] = devices[i];
	}
	if (count > BLOCK_DEVICE_MAX - keep)
		return -ENOSPC;
	if (count > UINT32_MAX - parent->references)
		return -EOVERFLOW;
	for (size_t i = 0; i < count; i++) {
		struct block_device *p = parts[i];
		if (!p || p->registered || p->references ||
		    p->parent != parent || !p->partition_number ||
		    !p->sector_count ||
		    p->first_sector >= parent->sector_count ||
		    p->sector_count > parent->sector_count - p->first_sector ||
		    p->logical_sector_size != parent->logical_sector_size ||
		    !p->operations || !p->operations->read ||
		    !p->operations->write || !p->name[0] ||
		    !memchr(p->name, 0, sizeof(p->name)))
			return -EINVAL;
		for (size_t j = 0; j < keep + i; j++)
			if (strcmp(p->name, view[j]->name) == 0)
				return -EEXIST;
		view[keep + i] = p;
	}
	for (size_t i = 0; i < count; i++) {
		parent->references++;
		parts[i]->references = 1;
		parts[i]->registered = true;
	}
	memcpy(devices, view, (keep + count) * sizeof(*view));
	device_count = keep + count;
	for (size_t i = 0; i < old; i++) {
		retired[i]->registered = false;
		block_device_put(retired[i]);
	}
	return 0;
}

int
block_flush_all(void)
{
	int error = 0;

	for (size_t i = 0; i < device_count; i++) {
		if (devices[i]->parent != NULL)
			continue;
		int result = block_flush(devices[i]);
		if (result != 0 && error == 0)
			error = result;
	}
	return error;
}
