#include "sfs_internal.h"

#define BS SILLICONFS_BLOCK_SIZE

// Use zero-initialized pointer mappings for reservations. Unlike extents,
// they may exist past EOF without exposing bytes or growing the file.
static int
reserve(struct sfs_node *node, struct sfs_inode *inode, uint64_t offset,
    uint64_t end, bool keep_size)
{
	struct silliconfs *fs = node->filesystem;
	uint32_t limit = (end + BS - 1) / BS;
	for (uint32_t i = offset / BS; i < limit; i++) {
		uint32_t block;
		int error = sfs_map_block(fs, node->inode_number, inode, i, true, &block);
		if (error)
			return error;
	}
	if (!keep_size && end > inode->size)
		inode->size = end;
	return 0;
}

static int
punch_map(struct silliconfs *fs, uint32_t *ptr, unsigned depth, uint32_t base,
    uint32_t first, uint32_t end)
{
	if (!*ptr || base >= end)
		return 0;
	uint32_t unit = depth == 2 ? SFS_INDIRECT_COUNT : 1;
	uint32_t span = depth ? unit * SFS_INDIRECT_COUNT : 1;
	if (first >= base + span)
		return 0;
	if (first <= base && end >= base + span) {
		int error = sfs_release_tree(fs, *ptr, depth);
		if (!error)
			*ptr = 0;
		return error;
	}
	uint8_t table[BS];
	int error = sfs_read_block(fs, *ptr, table);
	if (error)
		return error;
	bool dirty = false;
	for (unsigned i = 0; i < SFS_INDIRECT_COUNT; i++) {
		uint32_t block = get_le32(table + i * 4);
		if (!block)
			continue;
		error = punch_map(fs, &block, depth - 1, base + i * unit, first, end);
		if (error)
			return error;
		if (!block) {
			put_le32(table + i * 4, 0);
			dirty = true;
		}
	}
	if (!dirty)
		return 0;
	if (!sfs_zero_bytes(table, BS))
		return sfs_write_block(fs, *ptr, table);
	error = sfs_free_block(fs, *ptr);
	*ptr = 0;
	return error;
}

static int
zero_edge(struct sfs_node *node, struct sfs_inode *inode, uint64_t start, uint64_t end)
{
	struct silliconfs *fs = node->filesystem;
	uint8_t buf[BS];
	uint32_t physical;
	int error = sfs_map_block(fs, node->inode_number, inode, start / BS, false, &physical);
	if (error || !physical)
		return error;
	error = sfs_read_raw(fs, physical, buf);
	if (error)
		return error;
	memset(buf + start % BS, 0, end - start);
	return sfs_log_stage(fs, physical, buf);
}

int
sfs_punch(struct sfs_node *node, struct sfs_inode *inode, uint64_t start, uint64_t end)
{
	struct silliconfs *fs = node->filesystem;
	uint32_t first = (start + BS - 1) / BS, limit = end / BS;
	int error = 0;
	if (start % BS) {
		uint64_t edge = (uint64_t)first * BS;
		error = zero_edge(node, inode, start, end < edge ? end : edge);
		if (error || end <= edge)
			return error;
	}
	if (end % BS)
		error = zero_edge(node, inode, (uint64_t)limit * BS, end);
	if (error || first >= limit)
		return error;
	// Only the inline split can allocate metadata. Do it before freeing
	// any block that is still reachable from the pre-transaction image.
	error = sfs_inline_punch(fs, inode, first, limit);
	if (!error)
		error = sfs_tree_punch(fs, inode, first, limit);
	for (unsigned i = 0; i < SFS_DIRECT && !error; i++)
		error = punch_map(fs, &inode->direct[i], 0, i, first, limit);
	if (!error)
		error = punch_map(fs, &inode->indirect, 1, SFS_DIRECT, first, limit);
	if (!error)
		error = punch_map(fs, &inode->double_indirect, 2, SFS_DOUBLE_START, first, limit);
	return error;
}

int
sfs_fallocate(struct vnode *vnode, uint32_t mode, uint64_t offset, uint64_t length)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *fs = node->filesystem;
	struct sfs_inode inode;
	if (vnode->type != VNODE_REGULAR || !length)
		return -EINVAL;
	if (offset > SILLICONFS_MAX_FILE_SIZE || length > SILLICONFS_MAX_FILE_SIZE - offset)
		return -EOVERFLOW;
	if (mode == OS_FALLOC_FL_PUNCH_HOLE)
		return -EINVAL;
	if (mode & ~(OS_FALLOC_FL_KEEP_SIZE | OS_FALLOC_FL_PUNCH_HOLE))
		return -EOPNOTSUPP;

	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = sfs_batch_drain(fs);
	if (!error)
		error = sfs_read_inode(fs, node->inode_number, &inode);
	if (!error && (mode & OS_FALLOC_FL_PUNCH_HOLE))
		error = sfs_punch(node, &inode, offset, offset + length);
	else if (!error)
		error = reserve(node, &inode, offset, offset + length, mode & OS_FALLOC_FL_KEEP_SIZE);
	if (!error) {
		sfs_touch(fs, &inode, false);
		error = sfs_write_inode(fs, node->inode_number, &inode);
	}
	error = sfs_log_finish(fs, error);
	if (!error)
		sfs_sync_vnode(node, &inode);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}
