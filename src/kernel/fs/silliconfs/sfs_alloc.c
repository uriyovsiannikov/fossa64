#include "sfs_internal.h"

int
sfs_bitmap_get(struct silliconfs *filesystem, bool inode_map, uint32_t bit,
	bool *allocated)
{
	uint32_t start = inode_map ? filesystem->super.inode_bitmap_start :
	    filesystem->super.block_bitmap_start;
	uint32_t block_number = start + bit / 32768U;
	uint32_t within = bit % 32768U;
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	int error;

	if (allocated == NULL || block_number >= filesystem->super.total_blocks)
		return -EIO;
	error = sfs_read_block(filesystem, block_number, block);
	if (error != 0)
		return error;
	*allocated = (block[within / 8] & (1U << (within % 8))) != 0;
	return 0;
}

static int
bitmap_set(struct silliconfs *filesystem, bool inode_map, uint32_t bit,
	bool allocated)
{
	uint32_t start = inode_map ? filesystem->super.inode_bitmap_start :
	    filesystem->super.block_bitmap_start;
	uint32_t block_number = start + bit / 32768U;
	uint32_t within = bit % 32768U;
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint8_t mask = (uint8_t)(1U << (within % 8));
	int error = sfs_read_block(filesystem, block_number, block);

	if (error != 0)
		return error;
	if (allocated)
		block[within / 8] |= mask;
	else
		block[within / 8] &= (uint8_t)~mask;
	return sfs_write_block(filesystem, block_number, block);
}

int
sfs_block_allocated(struct silliconfs *filesystem, uint32_t block, bool *allocated)
{
	if (block < filesystem->super.data_start ||
	    block >= filesystem->super.total_blocks)
		return -EIO;
	return sfs_bitmap_get(filesystem, false, block, allocated);
}

int
sfs_allocate_block(struct silliconfs *filesystem, uint32_t *result)
{
	uint8_t map[SILLICONFS_BLOCK_SIZE], zero[SILLICONFS_BLOCK_SIZE];
	uint32_t first = filesystem->super.data_start;
	uint32_t total = filesystem->super.total_blocks;

	memset(zero, 0, sizeof(zero));
	while (first < total) {
		uint32_t map_number =
		    filesystem->super.block_bitmap_start + first / 32768U;
		uint32_t within = first % 32768U;
		uint32_t count = 32768U - within;
		if (count > total - first)
			count = total - first;
		int error = sfs_read_block(filesystem, map_number, map);
		if (error != 0)
			return error;
		for (uint32_t i = 0; i < count; i++) {
			uint32_t bit = within + i;
			uint8_t mask = (uint8_t)(1U << (bit % 8));
			if (map[bit / 8] & mask)
				continue;
			map[bit / 8] |= mask;
			error = sfs_write_block(filesystem, map_number, map);
			if (error != 0)
				return error;
			error = sfs_write_block(filesystem, first + i, zero);
			if (error != 0) {
				map[bit / 8] &= (uint8_t)~mask;
				(void)sfs_write_block(filesystem, map_number, map);
				return error;
			}
			*result = first + i;
			return 0;
		}
		first += count;
	}
	return -ENOSPC;
}

int
sfs_free_block(struct silliconfs *filesystem, uint32_t block)
{
	bool allocated;
	int error = sfs_block_allocated(filesystem, block, &allocated);

	if (error != 0 || !allocated)
		return error != 0 ? error : -EIO;
	return bitmap_set(filesystem, false, block, false);
}

int
sfs_allocate_inode(struct silliconfs *filesystem, uint32_t *result)
{
	uint64_t candidate;
	bool allocated;
	struct sfs_inode empty = { 0 };
	int error;

	for (candidate = 2; candidate <= filesystem->super.inode_count;
	    candidate++) {
		uint32_t number = (uint32_t)candidate;
		error = sfs_bitmap_get(filesystem, true, number - 1, &allocated);
		if (error != 0)
			return error;
		if (allocated)
			continue;
		error = bitmap_set(filesystem, true, number - 1, true);
		if (error != 0)
			return error;
		error = sfs_write_inode(filesystem, number, &empty);
		if (error != 0) {
			(void)bitmap_set(filesystem, true, number - 1, false);
			return error;
		}
		*result = number;
		return 0;
	}
	return -ENOSPC;
}

int
sfs_free_inode(struct silliconfs *filesystem, uint32_t number)
{
	struct sfs_inode empty = { 0 };
	int error = sfs_write_inode(filesystem, number, &empty);

	if (error != 0)
		return error;
	return bitmap_set(filesystem, true, number - 1, false);
}

int
sfs_validate_allocated_block(struct silliconfs *filesystem, uint32_t block)
{
	bool allocated;
	int error = sfs_block_allocated(filesystem, block, &allocated);

	if (error != 0 || !allocated)
		return error != 0 ? error : -EIO;
	return 0;
}

// Depth 0 is a data block, 1 and 2 are indirect tables.
static int
release_tree(struct silliconfs *fs, uint32_t block, unsigned int depth,
	bool replay)
{
	if (block == 0)
		return 0;
	if (depth != 0) {
		uint8_t table[SILLICONFS_BLOCK_SIZE];
		int error = sfs_read_block(fs, block, table);

		if (error != 0)
			return error;
		for (unsigned int i = 0; i < SFS_INDIRECT_COUNT; i++) {
			uint32_t child = get_le32(table + i * 4);
			if (child == 0)
				continue;
			error = release_tree(fs, child, depth - 1, replay);
			if (error != 0)
				return error;
		}
	}
	if (replay) {
		bool allocated;
		int error = sfs_block_allocated(fs, block, &allocated);
		if (error != 0 || !allocated)
			return error;
	}
	return sfs_free_block(fs, block);
}

int
sfs_release_tree(struct silliconfs *fs, uint32_t block, unsigned int depth)
{
	return release_tree(fs, block, depth, false);
}

int
sfs_release_inode_storage(struct silliconfs *fs, uint32_t number)
{
	struct sfs_inode inode, empty = { 0 };
	int error = sfs_read_inode(fs, number, &inode);
	if (error != 0)
		return error;
	bool replay = inode.flags == SFS_REAPING;
	if (!replay) {
		// Commit removal before allowing recovery to ignore cleared bits.
		error = sfs_barrier(fs);
		if (error != 0)
			return error;
		inode.flags = SFS_REAPING;
		error = sfs_write_inode(fs, number, &inode);
		if (error == 0)
			error = sfs_barrier(fs);
		if (error != 0)
			return error;
	}

	for (unsigned int i = 0; i < SFS_DIRECT && !error; i++)
		error = release_tree(fs, inode.direct[i], 0, replay);
	if (!error)
		error = release_tree(fs, inode.indirect, 1, replay);
	if (!error)
		error = release_tree(fs, inode.double_indirect, 2, replay);
	if (!error)
		error = sfs_barrier(fs);
	if (!error)
		error = bitmap_set(fs, true, number - 1, false);
	if (!error)
		error = sfs_barrier(fs);
	if (!error)
		error = sfs_write_inode(fs, number, &empty);
	if (error != 0) {
		// Replaying needs the old table contents. Prevent reuse until remount.
		fs->device.write_block = NULL;
		klog("SilliconFS: reclamation interrupted, writes disabled until remount\n");
	}
	return error;
}
