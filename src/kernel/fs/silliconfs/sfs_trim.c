#include "sfs_internal.h"

#define MAP_BITS (SILLICONFS_BLOCK_SIZE * 8U)

// Keep the allocator excluded from the bitmap snapshot through completion
// of each synchronous discard. Release the mount lock between bitmap pages.
int
sfs_trim(struct vnode *vnode)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *fs = node->filesystem;
	uint8_t map[SILLICONFS_BLOCK_SIZE];
	if (node->inode_number != SFS_ROOT_INODE)
		return -EINVAL;
	if (!fs->journal || !fs->device.discard)
		return -EOPNOTSUPP;
	uint32_t pos = fs->super.data_start;
	while (pos < fs->super.data_end) {
		uint32_t page = pos / MAP_BITS;
		uint32_t left = MAP_BITS - pos % MAP_BITS;
		uint32_t end = fs->super.data_end - pos < left ? fs->super.data_end : pos + left;
		uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
		int error = sfs_log_pending(fs) ? -EIO : sfs_batch_drain(fs);
		if (!error)
			error = sfs_barrier(fs);
		if (!error)
			error = sfs_read_block(fs, fs->super.block_bitmap_start + page, map);
		while (!error && pos < end) {
			uint32_t start = pos;
			while (pos < end && !(map[(pos % MAP_BITS) / 8] & (1U << (pos % 8))))
				pos++;
			if (start != pos)
				error = fs->device.discard(fs->device.context, start, pos - start);
			if (pos < end)
				pos++;
		}
		spinlock_unlock_irqrestore(&fs->journal_lock, flags);
		if (error)
			return error < 0 ? error : -EIO;
	}
	return 0;
}
