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
	if (mode & ~OS_FALLOC_FL_KEEP_SIZE)
		return -EOPNOTSUPP;

	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = fs->device.write_block ?
	    sfs_read_inode(fs, node->inode_number, &inode) : -EIO;
	if (!error)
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
