#include "kernel/timer.h"
#include "kernel/block_silliconfs.h"
#include "kernel/errno.h"

static int
read_blocks(void *context, uint32_t first, uint32_t count, void *buffer)
{
	struct block_silliconfs_adapter *adapter = context;
	uint32_t scale = SILLICONFS_BLOCK_SIZE / adapter->block->logical_sector_size;
	if (count > UINT32_MAX / scale)
		return -EOVERFLOW;
	return block_read(adapter->block, (uint64_t)first * scale, count * scale, buffer);
}

static int
read_block(void *context, uint32_t block_number, void *buffer)
{
	struct block_silliconfs_adapter *adapter = context;
	int error = read_blocks(context, block_number, 1, adapter->bounce);

	if (error == 0)
		for (size_t i = 0; i < sizeof(adapter->bounce); i++)
			((uint8_t *)buffer)[i] = adapter->bounce[i];
	return error;
}

static int
write_blocks(void *context, uint32_t first, uint32_t count, const void *buffer)
{
	struct block_silliconfs_adapter *adapter = context;
	uint32_t scale = SILLICONFS_BLOCK_SIZE / adapter->block->logical_sector_size;
	if (count > UINT32_MAX / scale)
		return -EOVERFLOW;
	return block_write(adapter->block, (uint64_t)first * scale, count * scale, buffer);
}

static int
write_block(void *context, uint32_t block_number, const void *buffer)
{
	struct block_silliconfs_adapter *adapter = context;
	for (size_t i = 0; i < sizeof(adapter->bounce); i++)
		adapter->bounce[i] = ((const uint8_t *)buffer)[i];
	return write_blocks(context, block_number, 1, adapter->bounce);
}

static int
discard_blocks(void *context, uint32_t first, uint32_t count)
{
	struct block_silliconfs_adapter *adapter = context;
	uint32_t scale = SILLICONFS_BLOCK_SIZE / adapter->block->logical_sector_size;
	if (count > UINT32_MAX / scale)
		return -EOVERFLOW;
	return block_discard(adapter->block, (uint64_t)first * scale, count * scale);
}

static int
flush_blocks(void *context)
{
	struct block_silliconfs_adapter *adapter = context;
	return block_flush(adapter->block);
}

static uint64_t
now_ns(void)
{
	uint64_t epoch, ticks = timer_ticks();
	if (!timer_realtime_epoch(&epoch) ||
	    epoch > (UINT64_MAX - ticks * TIMER_TICK_NS) / 1000000000ULL)
		return 0;
	return epoch * 1000000000ULL + ticks * TIMER_TICK_NS;
}

bool
block_silliconfs_init(struct block_silliconfs_adapter *adapter,
	struct block_device *device)
{
	uint64_t total_bytes;
	uint64_t block_count;

	if (adapter == NULL || device == NULL || !device->registered ||
	    (device->logical_sector_size != 512 &&
	    device->logical_sector_size != 4096) ||
	    device->sector_count > UINT64_MAX / device->logical_sector_size)
		return false;
	total_bytes = device->sector_count * device->logical_sector_size;
	block_count = total_bytes / 4096;
	if (block_count == 0 || block_count > UINT32_MAX)
		return false;
	adapter->block = device;
	adapter->filesystem = (struct silliconfs_device){.context = adapter,
	    .flush = flush_blocks, .now_ns = now_ns, .discard = discard_blocks,
	    .block_count = (uint32_t)block_count,
	    .read_block = read_block, .read_blocks = read_blocks,
	    .write_block = write_block, .write_blocks = write_blocks, .writeback = true};
	return true;
}
