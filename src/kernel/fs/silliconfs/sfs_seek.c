#include "sfs_internal.h"

#define BS SILLICONFS_BLOCK_SIZE

// Return the next boundary of a run of mapped or unmapped pointers.
// Missing subtrees are holes and need no per-block lookups.
static int
pointer_run(struct silliconfs *fs, const struct sfs_inode *inode,
    uint32_t logical, bool *mapped, uint32_t *end)
{
	uint8_t table[BS];
	uint32_t root = inode->indirect, base = SFS_DIRECT;
	*mapped = false;
	if (logical < SFS_DIRECT) {
		*mapped = inode->direct[logical] != 0;
		*end = logical + 1;
		return 0;
	}
	if (logical >= SFS_DOUBLE_START) {
		if (!inode->double_indirect) {
			*end = SILLICONFS_MAX_FILE_BLOCKS;
			return 0;
		}
		int error = sfs_read_block(fs, inode->double_indirect, table);
		if (error)
			return error;
		uint32_t slot = (logical - SFS_DOUBLE_START) / SFS_INDIRECT_COUNT;
		root = get_le32(table + slot * 4);
		base = SFS_DOUBLE_START + slot * SFS_INDIRECT_COUNT;
		if (!root) {
			while (++slot < SFS_INDIRECT_COUNT && !get_le32(table + slot * 4))
				;
			*end = SFS_DOUBLE_START + slot * SFS_INDIRECT_COUNT;
			return 0;
		}
	}
	*end = base + SFS_INDIRECT_COUNT;
	if (!root)
		return 0;
	int error = sfs_read_block(fs, root, table);
	if (error)
		return error;
	*mapped = get_le32(table + (logical - base) * 4) != 0;
	for (uint32_t i = logical + 1; i < *end; i++)
		if ((get_le32(table + (i - base) * 4) != 0) != *mapped)
			*end = i;
	return 0;
}

int
sfs_seek_inode(struct silliconfs *fs, const struct sfs_inode *inode,
    uint64_t offset, bool data, uint64_t *result)
{
	if (offset >= inode->size)
		return -ENXIO;
	while (offset < inode->size) {
		uint32_t logical = offset / BS, end;
		bool mapped = sfs_in_extent(inode, logical);
		if (mapped) {
			end = inode->extent_logical + inode->extent_count;
		} else {
			int error = pointer_run(fs, inode, logical, &mapped, &end);
			if (error)
				return error;
			if (!mapped && inode->extent_root) {
				uint32_t number, boundary;
				error = sfs_tree_find(fs, inode, logical, &number, &boundary);
				if (error)
					return error;
				mapped = number != 0;
				if (boundary < end)
					end = boundary;
			}
			if (logical < inode->extent_logical && end > inode->extent_logical)
				end = inode->extent_logical;
		}
		if (mapped == data) {
			*result = offset;
			return 0;
		}
		offset = (uint64_t)end * BS;
	}
	if (data)
		return -ENXIO;
	*result = inode->size;
	return 0;
}

int
sfs_seek_region(struct vnode *vnode, uint64_t offset, bool data, uint64_t *result)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *fs = node->filesystem;
	struct sfs_inode inode;
	uint64_t flags = 0;
	if (fs->journal)
		flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = fs->journal && !fs->device.write_block ? -EIO :
	    sfs_read_inode(fs, node->inode_number, &inode);
	if (!error)
		error = sfs_seek_inode(fs, &inode, offset, data, result);
	if (fs->journal)
		spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}
