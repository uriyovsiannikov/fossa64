#include "sfs_internal.h"

// Only the path containing EOF can need in-place edits: one data block
// and at most two tables. Whole subtrees stay intact until commit.
struct cut {
	uint8_t before[SILLICONFS_BLOCK_SIZE];
	uint32_t block;
	uint32_t offset;
	unsigned int depth;
};

static int
prepare_cut(struct silliconfs *fs, struct cut *cuts, unsigned int *count,
	uint32_t *block, unsigned int depth, uint64_t keep)
{
	if (*block == 0)
		return 0;
	if (keep == 0) {
		*block = 0;
		return 0;
	}
	uint64_t span = SILLICONFS_BLOCK_SIZE;
	for (unsigned int i = 0; i < depth; i++)
		span *= SFS_INDIRECT_COUNT;
	if (keep >= span)
		return 0;

	struct cut *cut = &cuts[(*count)++];
	cut->block = *block;
	cut->depth = depth;
	int error = depth ? sfs_read_block(fs, *block, cut->before) :
	    sfs_read_raw(fs, *block, cut->before);
	if (error != 0)
		return error;
	if (depth == 0) {
		cut->offset = (uint32_t)keep;
		return 0;
	}

	uint64_t unit = span / SFS_INDIRECT_COUNT;
	uint32_t index = (uint32_t)(keep / unit);
	uint32_t child = get_le32(cut->before + index * 4);
	error = prepare_cut(fs, cuts, count, &child, depth - 1, keep % unit);
	if (error != 0)
		return error;
	cut->offset = (index + (child != 0)) * 4;
	if (sfs_zero_bytes(cut->before, cut->offset)) {
		// No retained child. Reclaim this entire tree via its parent.
		*block = 0;
		(*count)--;
	}
	return 0;
}

static int
commit_shrink(struct sfs_node *node, const struct sfs_inode *inode,
	struct cut *cuts, unsigned int count)
{
	struct silliconfs *fs = node->filesystem;
	uint8_t buf[SILLICONFS_BLOCK_SIZE];
	unsigned int written = 0;
	int error = 0;

	while (written < count) {
		struct cut *cut = &cuts[written++];
		memcpy(buf, cut->before, cut->offset);
		memset(buf + cut->offset, 0, sizeof(buf) - cut->offset);
		error = fs->journal && !cut->depth ? sfs_log_stage(fs, cut->block, buf) :
		    sfs_write_block(fs, cut->block, buf);
		if (error != 0)
			break;
	}
	if (error == 0)
		error = sfs_write_inode(fs, node->inode_number, inode);
	if (fs->journal)
		return error;
	if (error != 0) {
		while (written != 0) {
			struct cut *cut = &cuts[--written];
			if (sfs_write_block(fs, cut->block, cut->before) != 0)
				klog("SilliconFS: truncate rollback failed\n");
		}
		return error;
	}
	sfs_sync_vnode(node, inode);
	// A failed barrier may leak detached blocks, but must never make
	// a block reusable while a persistent pointer can still reach it.
	return sfs_barrier(fs);
}

static int
shrink(struct sfs_node *node, struct sfs_inode inode, struct cut *cuts,
	uint64_t size)
{
	struct silliconfs *fs = node->filesystem;
	unsigned int count = 0;
	uint32_t detached[SFS_DIRECT + 2] = { 0 };
	uint64_t remaining = size;
	int error;

	uint32_t extent_start = inode.extent_start, old_count = inode.extent_count;
	uint64_t first = (uint64_t)inode.extent_logical * SILLICONFS_BLOCK_SIZE;
	uint64_t retained = size > first ? size - first : 0;
	if (retained < (uint64_t)old_count * SILLICONFS_BLOCK_SIZE) {
		inode.extent_count = (retained + SILLICONFS_BLOCK_SIZE - 1) / SILLICONFS_BLOCK_SIZE;
		if (!inode.extent_count)
			inode.extent_start = inode.extent_logical = 0;
		else if (retained % SILLICONFS_BLOCK_SIZE) {
			uint32_t tail = extent_start + inode.extent_count - 1;
			error = prepare_cut(fs, cuts, &count, &tail, 0, retained % SILLICONFS_BLOCK_SIZE);
			if (error)
				return error;
		}
	}
	for (unsigned int i = 0; i < SFS_DIRECT + 2; i++) {
		unsigned int depth = i < SFS_DIRECT ? 0 : i - SFS_DIRECT + 1;
		uint32_t *ptr = depth == 0 ? &inode.direct[i] :
		    depth == 1 ? &inode.indirect : &inode.double_indirect;
		uint32_t old = *ptr;
		error = prepare_cut(fs, cuts, &count, ptr, depth, remaining);
		if (error != 0)
			return error;
		if (*ptr == 0)
			detached[i] = old;
		uint64_t span = depth == 0 ? SILLICONFS_BLOCK_SIZE :
		    (uint64_t)SILLICONFS_BLOCK_SIZE * SFS_INDIRECT_COUNT;
		remaining = remaining > span ? remaining - span : 0;
	}
	error = sfs_tree_trim(fs, &inode, size);
	if (error)
		return error;
	inode.size = size;
	error = commit_shrink(node, &inode, cuts, count);
	if (error != 0)
		return error;
	for (uint32_t i = inode.extent_count; i < old_count; i++) {
		error = sfs_free_block(fs, extent_start + i);
		if (error)
			return error;
	}
	for (unsigned int i = 0; i < count; i++) {
		struct cut *cut = &cuts[i];
		if (cut->depth == 0)
			continue;
		for (uint32_t j = cut->offset; j < SILLICONFS_BLOCK_SIZE; j += 4) {
			error = sfs_release_tree(fs, get_le32(cut->before + j),
			    cut->depth - 1);
			if (error != 0)
				return error;
		}
	}
	for (unsigned int i = 0; i < SFS_DIRECT + 2; i++) {
		error = sfs_release_tree(fs, detached[i],
		    i < SFS_DIRECT ? 0 : i - SFS_DIRECT + 1);
		if (error != 0)
			return error;
	}
	if (fs->journal)
		sfs_sync_vnode(node, &inode);
	return 0;
}

int
sfs_truncate(struct vnode *vnode, uint64_t size)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *filesystem = node->filesystem;
	struct sfs_inode inode;
	int error = sfs_read_inode(filesystem, node->inode_number, &inode);

	if (error != 0)
		return error;
	if ((inode.mode & SFS_MODE_TYPE) != SFS_MODE_REGULAR)
		return -EISDIR;
	if (size > SILLICONFS_MAX_FILE_SIZE)
		return -EOVERFLOW;
	sfs_touch(filesystem, &inode, false);
	if (size < inode.size) {
		struct cut *cuts = kheap_alloc(3 * sizeof(*cuts));
		if (cuts == NULL)
			return -ENOMEM;
		error = shrink(node, inode, cuts, size);
		(void)kheap_free(cuts);
		return error;
	}
	inode.size = size;
	error = sfs_write_inode(filesystem, node->inode_number, &inode);
	if (error == 0)
		sfs_sync_vnode(node, &inode);
	return error;
}
