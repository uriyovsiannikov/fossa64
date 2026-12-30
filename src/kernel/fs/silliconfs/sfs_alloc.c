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
	    block >= filesystem->super.data_end)
		return -EIO;
	return sfs_bitmap_get(filesystem, false, block, allocated);
}

// Cursors are zero-based bitmap positions. Visit [cursor, end) and
// [first, cursor) exactly once, including partial first and last pages.
static int
reserve_bit(struct silliconfs *fs, uint32_t map_start, uint32_t first,
	uint32_t end, uint32_t *cursor, uint32_t *result)
{
	const uint32_t bits = SILLICONFS_BLOCK_SIZE * 8U;
	uint8_t map[SILLICONFS_BLOCK_SIZE];
	uint32_t start = *cursor < first || *cursor >= end ? first : *cursor;

	for (unsigned int pass = 0; pass < 2; pass++) {
		uint32_t pos = pass == 0 ? start : first;
		uint32_t limit = pass == 0 ? end : start;
		while (pos < limit) {
			uint32_t page = map_start + pos / bits;
			uint32_t offset = pos % bits;
			uint32_t count = bits - offset;
			if (count > limit - pos)
				count = limit - pos;
			int error = sfs_read_block(fs, page, map);
			if (error != 0)
				return error;
			uint32_t stop = offset + count;
			for (uint32_t base = offset & ~63U; base < stop; base += 64) {
				uint64_t available = ~get_le64(map + base / 8);
				if (base < offset)
					available &= UINT64_MAX << (offset - base);
				if (stop - base < 64)
					available &= UINT64_MAX >> (64 - (stop - base));
				if (!available)
					continue;
				uint32_t bit = base + __builtin_ctzll(available);
				map[bit / 8] |= 1U << (bit % 8);
				error = sfs_write_block(fs, page, map);
				if (error != 0)
					return error;
				*result = pos - offset + bit;
				*cursor = *result + 1 == end ? first : *result + 1;
				return 0;
			}
			pos += count;
		}
	}
	return -ENOSPC;
}

// Reserve without writing to the home location. The caller must stage
// a full metadata block or copy a complete data block before committing.
int
sfs_reserve_block(struct silliconfs *fs, uint32_t *result)
{
	return reserve_bit(fs, fs->super.block_bitmap_start, fs->super.data_start,
	    fs->super.data_end, &fs->next_block, result);
}

int
sfs_allocate_block(struct silliconfs *fs, uint32_t *result)
{
	static const uint8_t zero[SILLICONFS_BLOCK_SIZE];
	uint32_t block;
	int error = sfs_reserve_block(fs, &block);
	if (error != 0)
		return error;
	// A fresh block is unreachable until the allocation transaction commits.
	error = sfs_write_data(fs, block, zero);
	if (error != 0) {
		(void)bitmap_set(fs, false, block, false);
		return error;
	}
	*result = block;
	return 0;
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
sfs_allocate_inode(struct silliconfs *fs, uint32_t *result)
{
	struct sfs_inode empty = { 0 };
	uint32_t bit;
	// Inode numbers start at one. Bit zero belongs to the root.
	int error = reserve_bit(fs, fs->super.inode_bitmap_start, 1,
	    fs->super.inode_count, &fs->next_inode_bit, &bit);
	if (error != 0)
		return error;
	error = sfs_write_inode(fs, bit + 1, &empty);
	if (error != 0) {
		(void)bitmap_set(fs, true, bit, false);
		return error;
	}
	*result = bit + 1;
	return 0;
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
	bool replay, bool reaping)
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
			error = release_tree(fs, child, depth - 1, replay, reaping);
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
	// A fragmented orphan can span more bitmap pages than a transaction.
	// Its persisted REAPING marker makes each prefix safe to repeat.
	if (reaping && !sfs_log_room(fs, 3)) {
		int error = sfs_log_finish(fs, 0);
		if (error)
			return error;
	}
	return sfs_free_block(fs, block);
}

int
sfs_release_tree(struct silliconfs *fs, uint32_t block, unsigned int depth)
{
	return release_tree(fs, block, depth, false, false);
}

static int
reap_range(struct silliconfs *fs, uint32_t first, uint32_t count, void *arg)
{
	bool replay = *(bool *)arg;
	for (uint32_t i = 0; i < count; i++) {
		int error = release_tree(fs, first + i, 0, replay, true);
		if (error)
			return error;
	}
	return 0;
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
		if (!fs->journal) {
			error = sfs_barrier(fs);
			if (error != 0)
				return error;
		}
		inode.flags = SFS_REAPING;
		error = sfs_write_inode(fs, number, &inode);
		if (error == 0 && !fs->journal)
			error = sfs_barrier(fs);
		if (error != 0)
			return error;
	}

	error = sfs_tree_walk(fs, &inode, reap_range, &replay);
	for (uint32_t i = 0; i < inode.extent_count && !error; i++)
		error = release_tree(fs, inode.extent_start + i, 0, replay, true);
	for (unsigned int i = 0; i < SFS_DIRECT && !error; i++)
		error = release_tree(fs, inode.direct[i], 0, replay, true);
	if (!error)
		error = release_tree(fs, inode.indirect, 1, replay, true);
	if (!error)
		error = release_tree(fs, inode.double_indirect, 2, replay, true);
	if (!error && !fs->journal)
		error = sfs_barrier(fs);
	if (!error)
		error = bitmap_set(fs, true, number - 1, false);
	if (!error && !fs->journal)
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
