#include "sfs_internal.h"

#define BS SILLICONFS_BLOCK_SIZE
#define MAP_BITS (BS * 8U)

// Find a contiguous destination in the committed free space. Nothing from
// the old mapping may be reused until every replacement byte is durable.
static int
find_run(struct silliconfs *fs, uint32_t length, uint32_t *first)
{
	uint8_t map[BS];
	uint32_t n = 0;
	for (uint32_t i = fs->super.data_start; i < fs->super.data_end; i++) {
		if (i == fs->super.data_start || !(i % MAP_BITS)) {
			int error = sfs_read_block(fs, fs->super.block_bitmap_start + i / MAP_BITS, map);
			if (error)
				return error;
		}
		if (map[(i % MAP_BITS) / 8] & (1U << (i % 8)))
			n = 0;
		else if (++n == length) {
			*first = i + 1 - n;
			return 0;
		}
	}
	return -ENOSPC;
}

static int
compact_run(struct sfs_node *node, struct sfs_inode *inode, uint32_t first, uint32_t end)
{
	struct silliconfs *fs = node->filesystem;
	uint32_t previous = 0, dest;
	uint8_t data[BS];
	int error;
	if (end - first < 2 || (sfs_in_extent(inode, first) && sfs_in_extent(inode, end - 1)))
		return 0;
	for (uint32_t i = first; i < end; i++) {
		uint32_t block;
		error = sfs_map_block(fs, node->inode_number, inode, i, false, &block);
		if (error || !block)
			return error ? error : -EIO;
		if (previous && block != previous + 1)
			break;
		if (i + 1 == end)
			return 0;
		previous = block;
	}
	error = find_run(fs, end - first, &dest);
	if (error)
		return error;
	fs->next_block = dest;
	for (uint32_t i = first; i < end; i++) {
		uint32_t source, target;
		error = sfs_map_block(fs, node->inode_number, inode, i, false, &source);
		if (error || !source)
			return error ? error : -EIO;
		error = sfs_reserve_block(fs, &target);
		if (error || target != dest + (i - first))
			return error ? error : -EIO;
		error = sfs_read_raw(fs, source, data);
		if (!error)
			error = sfs_write_home(fs, target, data);
		if (error)
			return error;
	}
	error = sfs_punch(node, inode, (uint64_t)first * BS, (uint64_t)end * BS);
	if (error)
		return error;
	if (!inode->extent_count) {
		inode->extent_logical = first;
		inode->extent_start = dest;
		inode->extent_count = end - first;
	} else {
		error = sfs_relocate_run(fs, inode, first, dest, end - first);
		if (error)
			return error;
	}
	return sfs_write_inode(fs, node->inode_number, inode);
}

int
sfs_defrag(struct vnode *vnode)
{
	if (vnode->type != VNODE_REGULAR)
		return -EINVAL;
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *fs = node->filesystem;
	uint64_t offset = 0;
	// Commit each run independently. Holes, reservations beyond EOF,
	// timestamps, open handles and hard links stay attached to the inode.
	for (;;) {
		uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
		struct sfs_inode inode;
		uint64_t start, end = 0;
		int error = sfs_batch_drain(fs);
		if (!error)
			error = sfs_read_inode(fs, node->inode_number, &inode);
		if (!error) {
			error = sfs_seek_inode(fs, &inode, offset, true, &start);
			if (error == -ENXIO) {
				spinlock_unlock_irqrestore(&fs->journal_lock, flags);
				return 0;
			}
		}
		if (!error)
			error = sfs_seek_inode(fs, &inode, start, false, &end);
		if (!error)
			error = compact_run(node, &inode, start / BS, (end + BS - 1) / BS);
		error = sfs_log_finish(fs, error);
		spinlock_unlock_irqrestore(&fs->journal_lock, flags);
		if (error || end >= inode.size)
			return error;
		offset = end;
	}
}
