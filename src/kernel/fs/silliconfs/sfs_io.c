#include "sfs_internal.h"

// a file read visits the same allocation map and block tables repeatedly.
// keep the blocks for that read only; writes need no cache invalidation
struct sfs_read_cache {
	uint32_t bitmap_block;
	uint32_t table_block;
	uint32_t level;
	uint32_t level_table;
	bool level_valid;
	uint32_t window;
	uint8_t bitmap[SILLICONFS_BLOCK_SIZE];
	uint8_t table[SILLICONFS_BLOCK_SIZE];
};

static int
check_read_block(struct silliconfs *filesystem, uint32_t block,
    struct sfs_read_cache *cache)
{
	bool allocated;
	if (!cache) {
		int error = sfs_block_allocated(filesystem, block, &allocated);
		return error != 0 ? error : allocated ? 0 : -EIO;
	}
	if (block < filesystem->super.data_start ||
	    block >= filesystem->super.data_end)
		return -EIO;
	uint32_t bitmap_block = filesystem->super.block_bitmap_start +
	    block / 32768U;
	if (cache->bitmap_block != bitmap_block) {
		int error = sfs_read_block(filesystem, bitmap_block, cache->bitmap);
		if (error != 0)
			return error;
		cache->bitmap_block = bitmap_block;
	}
	uint32_t bit = block % 32768U;
	allocated = (cache->bitmap[bit / 8U] & (1U << (bit % 8U))) != 0;
	return allocated ? 0 : -EIO;
}

static int
read_logical_block_cached(struct silliconfs *filesystem,
    const struct sfs_inode *inode, uint32_t logical, uint8_t *block,
    uint32_t *physical, struct sfs_read_cache *cache)
{
	uint32_t number = 0;
	uint32_t end = logical + 1;
	int error;

	if ((uint64_t)logical >= SILLICONFS_MAX_FILE_BLOCKS)
		return -EIO;
	if (sfs_in_extent(inode, logical)) {
		number = inode->extent_start + (logical - inode->extent_logical);
		end = inode->extent_logical + inode->extent_count;
	} else if (logical < SFS_DIRECT) {
		number = inode->direct[logical];
	} else if (logical < SFS_DOUBLE_START) {
		if (inode->indirect != 0) {
			// the output block can hold the table until we read its data block
			uint8_t *table = cache ? cache->table : block;
			if (!cache || cache->table_block != inode->indirect) {
				error = check_read_block(filesystem, inode->indirect,
				    cache);
				if (error != 0)
					return error;
				error = sfs_read_block(filesystem, inode->indirect, table);
				if (error != 0)
					return error;
				if (cache)
					cache->table_block = inode->indirect;
			}
			number = get_le32(table + (logical - SFS_DIRECT) * 4);
		}
	} else if (inode->double_indirect != 0) {
		uint32_t index = logical - SFS_DOUBLE_START;
		uint32_t level = index / SFS_INDIRECT_COUNT;
		uint32_t entry = index % SFS_INDIRECT_COUNT;
		uint32_t table_number;

		if (cache == NULL) {
			// no cache to preserve: walk both table levels through
			// the output block, which the data read overwrites
			error = check_read_block(filesystem, inode->double_indirect,
			    NULL);
			if (error != 0)
				return error;
			error = sfs_read_block(filesystem, inode->double_indirect,
			    block);
			if (error != 0)
				return error;
			table_number = get_le32(block + level * 4);
			if (table_number != 0) {
				error = check_read_block(filesystem,
				    table_number, NULL);
				if (error != 0)
					return error;
				error = sfs_read_block(filesystem, table_number,
				    block);
				if (error != 0)
					return error;
				number = get_le32(block + entry * 4);
			}
		} else {
			// loading a level 2 table evicts the level 1 table, so
			// remember which level it was resolved for
			if (cache->table_block == inode->double_indirect) {
				table_number = get_le32(cache->table + level * 4);
			} else if (cache->level_valid && cache->level == level) {
				table_number = cache->level_table;
			} else {
				error = check_read_block(filesystem,
				    inode->double_indirect, cache);
				if (error != 0)
					return error;
				error = sfs_read_block(filesystem,
				    inode->double_indirect, cache->table);
				if (error != 0)
					return error;
				cache->table_block = inode->double_indirect;
				table_number =
				    get_le32(cache->table + level * 4);
			}
			if (table_number != 0) {
				if (cache->table_block != table_number) {
					error = check_read_block(filesystem,
					    table_number, cache);
					if (error != 0)
						return error;
					error = sfs_read_block(filesystem,
					    table_number, cache->table);
					if (error != 0)
						return error;
					cache->table_block = table_number;
				}
				number = get_le32(cache->table + entry * 4);
				cache->level = level;
				cache->level_table = table_number;
				cache->level_valid = true;
			}
		}
	}
	if (!number && inode->extent_root && logical >= SFS_DIRECT) {
		error = sfs_tree_find(filesystem, inode, logical, &number, &end);
		if (error)
			return error;
	}
	if (physical != NULL)
		*physical = number;
	if (number == 0) {
		memset(block, 0, SILLICONFS_BLOCK_SIZE);
		return 0;
	}
	error = check_read_block(filesystem, number, cache);
	if (error != 0)
		return error;
	if ((inode->mode & SFS_MODE_TYPE) != SFS_MODE_REGULAR)
		return sfs_read_block(filesystem, number, block);
	// Only extend a proven contiguous mapping. Never fetch another bitmap
	// page for speculation, cross a hole or read a reservation beyond EOF.
	uint32_t count = 1;
	if (cache && cache->window > 1 && end > logical + 1) {
		uint32_t bit = number % 32768U;
		while (count < cache->window && logical + count < end &&
		    (uint64_t)(logical + count) * SILLICONFS_BLOCK_SIZE < inode->size &&
		    bit + count < 32768U &&
		    (cache->bitmap[(bit + count) / 8] & (1U << ((bit + count) % 8))))
			count++;
	}
	return sfs_read_run(filesystem, number, block, count);
}

int
sfs_read_logical_block(struct silliconfs *filesystem,
    const struct sfs_inode *inode, uint32_t logical, uint8_t *block,
    uint32_t *physical)
{
	return read_logical_block_cached(filesystem, inode, logical, block,
	    physical, NULL);
}

// Reserve the whole missing path before publishing any pointers. In
// particular, ENOSPC for data must not consume the last block as a table.
static int
allocate_path(struct silliconfs *fs, const uint32_t *indices,
	unsigned int depth, uint32_t *root, uint32_t *physical)
{
	uint32_t blocks[3];
	uint8_t table[SILLICONFS_BLOCK_SIZE];
	unsigned int count = 0;
	int error;

	while (count <= depth) {
		error = sfs_allocate_block(fs, &blocks[count]);
		if (error != 0)
			goto rollback;
		count++;
	}
	for (unsigned int i = 0; i < depth; i++) {
		memset(table, 0, sizeof(table));
		put_le32(table + indices[i] * 4, blocks[i + 1]);
		error = sfs_write_block(fs, blocks[i], table);
		if (error != 0)
			goto rollback;
	}
	*root = blocks[0];
	*physical = blocks[depth];
	return 0;

rollback:
	while (count != 0)
		(void)sfs_free_block(fs, blocks[--count]);
	return error;
}

int
sfs_map_block(struct silliconfs *fs, uint32_t inode_number,
	struct sfs_inode *inode, uint32_t logical, bool create, uint32_t *physical)
{
	uint32_t indices[2] = { 0 };
	uint32_t *root;
	unsigned int depth;
	uint8_t table[SILLICONFS_BLOCK_SIZE];

	if ((uint64_t)logical >= SILLICONFS_MAX_FILE_BLOCKS || physical == NULL)
		return -EOVERFLOW;
	if (sfs_in_extent(inode, logical)) {
		*physical = inode->extent_start + (logical - inode->extent_logical);
		return sfs_validate_allocated_block(fs, *physical);
	}
	if (inode->extent_root && logical >= SFS_DIRECT) {
		uint32_t end;
		int error = sfs_tree_find(fs, inode, logical, physical, &end);
		if (error || *physical)
			return error ? error : sfs_validate_allocated_block(fs, *physical);
	}
	if (logical < SFS_DIRECT) {
		root = &inode->direct[logical];
		depth = 0;
	} else if (logical < SFS_DOUBLE_START) {
		root = &inode->indirect;
		depth = 1;
		indices[0] = logical - SFS_DIRECT;
	} else {
		root = &inode->double_indirect;
		depth = 2;
		indices[0] = (logical - SFS_DOUBLE_START) / SFS_INDIRECT_COUNT;
		indices[1] = (logical - SFS_DOUBLE_START) % SFS_INDIRECT_COUNT;
	}

	uint32_t block = *root, parent = 0;
	for (unsigned int i = 0; ; i++) {
		if (block == 0) {
			if (!create) {
				*physical = 0;
				return 0;
			}
			int error = allocate_path(fs, indices + i, depth - i,
			    &block, physical);
			if (error != 0)
				return error;
			if (i == 0) {
				*root = block;
				error = sfs_write_inode(fs, inode_number, inode);
				if (error != 0)
					*root = 0;
				return error;
			}
			put_le32(table + indices[i - 1] * 4, block);
			return sfs_write_block(fs, parent, table);
		}
		int error = sfs_validate_allocated_block(fs, block);
		if (error != 0)
			return error;
		if (i == depth) {
			*physical = block;
			return 0;
		}
		error = sfs_read_block(fs, block, table);
		if (error != 0)
			return error;
		parent = block;
		block = get_le32(table + indices[i] * 4);
	}
}

static int
read_inode_data(struct sfs_node *node,
	struct sfs_inode *inode, uint64_t offset, void *buffer, size_t length,
	size_t *read_length)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	struct silliconfs *filesystem = node->filesystem;
	struct sfs_read_cache cache;
	size_t total = 0;

	cache.bitmap_block = 0;
	cache.table_block = 0;
	cache.level = 0;
	cache.level_table = 0;
	cache.level_valid = false;

	if ((inode->mode & SFS_MODE_TYPE) != SFS_MODE_REGULAR)
		return -EISDIR;
	if (read_length == NULL || (buffer == NULL && length != 0))
		return -EINVAL;
	if (offset >= inode->size || length == 0) {
		*read_length = 0;
		return 0;
	}
	if ((uint64_t)length > inode->size - offset)
		length = (size_t)(inode->size - offset);
	while (total < length) {
		uint64_t position = offset + total;
		uint32_t logical = (uint32_t)(position / SILLICONFS_BLOCK_SIZE);
		size_t within = (size_t)(position % SILLICONFS_BLOCK_SIZE);
		size_t amount = SILLICONFS_BLOCK_SIZE - within;
		int error;

		if (amount > length - total)
			amount = length - total;
		cache.window = 1;
		if (filesystem->io_storage && filesystem->device.read_blocks &&
		    filesystem->cache_sets >= SFS_IO_BLOCKS) {
			// A first large request batches only the requested blocks.
			// A following read at the previous end can look beyond it.
			if (node->next_read == offset)
				cache.window = SFS_IO_BLOCKS;
			else if (length >= 2 * SILLICONFS_BLOCK_SIZE) {
				uint64_t blocks = (within + length - total - 1) /
				    SILLICONFS_BLOCK_SIZE + 1;
				cache.window = blocks < SFS_IO_BLOCKS ?
				    (uint32_t)blocks : SFS_IO_BLOCKS;
			}
		}
		error = read_logical_block_cached(filesystem, inode, logical, block,
		    NULL, &cache);
		if (error != 0)
			return error;
		memcpy((uint8_t *)buffer + total, block + within, amount);
		total += amount;
	}
	if (filesystem->io_storage)
		node->next_read = offset + total;
	*read_length = total;
	return 0;
}

static int
write_inode_data(struct silliconfs *filesystem, uint32_t inode_number,
	struct sfs_inode *inode, uint64_t offset, const void *buffer, size_t length,
	size_t *write_length)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	size_t total = 0;
	int error = 0;

	if ((inode->mode & SFS_MODE_TYPE) != SFS_MODE_REGULAR)
		return -EISDIR;
	if (write_length == NULL || (buffer == NULL && length != 0))
		return -EINVAL;
	if (length == 0) {
		*write_length = 0;
		return 0;
	}
	if (offset > SILLICONFS_MAX_FILE_SIZE ||
	    length > SILLICONFS_MAX_FILE_SIZE - offset)
		return -EOVERFLOW;
	while (total < length) {
		uint64_t position = offset + total;
		uint32_t logical = (uint32_t)(position / SILLICONFS_BLOCK_SIZE);
		uint32_t physical;
		size_t within = (size_t)(position % SILLICONFS_BLOCK_SIZE);
		size_t amount = SILLICONFS_BLOCK_SIZE - within;
		// In the worst case the next block needs three bitmap pages,
		// two indirect tables, the inode and possibly one data image. Return a short write before
		// starting a path that might not fit in the transaction.
		if (!sfs_log_room(filesystem, filesystem->buffering ? 7 : 6)) {
			error = -ENOSPC;
			break;
		}
		if (amount > length - total)
			amount = length - total;
		// A zero write into a hole only advances EOF. Existing data
		// still needs the ordinary read/modify/write path.
		if (filesystem->journal && sfs_zero_bytes((const uint8_t *)buffer + total, amount)) {
			error = sfs_map_block(filesystem, inode_number, inode, logical, false, &physical);
			if (error)
				break;
			if (!physical) {
				total += amount;
				continue;
			}
		}
		// Prefer a contiguous run, even for a sparse file starting far
		// beyond the direct pointers. Never hide an existing tree entry.
		if (filesystem->journal && (!inode->extent_count ||
		    logical == inode->extent_logical + inode->extent_count)) {
			error = sfs_map_block(filesystem, inode_number, inode, logical, false, &physical);
			if (error)
				break;
			uint32_t next = inode->extent_start + inode->extent_count;
			bool busy = next >= filesystem->super.data_end;
			if (!physical && inode->extent_count && !busy) {
				error = sfs_block_allocated(filesystem, next, &busy);
				if (error)
					break;
			}
			if (!physical && !busy) {
				if (inode->extent_count)
					filesystem->next_block = next;
				error = sfs_reserve_block(filesystem, &physical);
				if (error)
					break;
				memset(block, 0, sizeof(block));
				memcpy(block + within, (const uint8_t *)buffer + total, amount);
				error = sfs_write_data(filesystem, physical, block);
				if (error) {
					if (sfs_free_block(filesystem, physical))
						return -EIO;
					break;
				}
				if (!inode->extent_count) {
					inode->extent_logical = logical;
					inode->extent_start = physical;
				}
				inode->extent_count++;
				total += amount;
				continue;
			}
		}
		// Additional runs beyond the cheap direct slots go into sorted
		// leaves. A full leaf or volume can still use the old block map.
		if (filesystem->journal && logical >= SFS_DIRECT) {
			error = sfs_map_block(filesystem, inode_number, inode, logical, false, &physical);
			if (error)
				break;
			if (!physical) {
				memset(block, 0, sizeof(block));
				memcpy(block + within, (const uint8_t *)buffer + total, amount);
				error = sfs_tree_write(filesystem, inode, logical, block);
				if (!error) {
					total += amount;
					continue;
				}
				if (error != -ENOSPC)
					break;
				if (!sfs_log_room(filesystem, filesystem->buffering ? 7 : 6))
					break;
			}
		}
		error = sfs_map_block(filesystem, inode_number, inode, logical, true,
		    &physical);
		if (error != 0)
			break;
		error = sfs_read_raw(filesystem, physical, block);
		if (error != 0)
			break;
		memcpy(block + within, (const uint8_t *)buffer + total, amount);
		// Buffered data shares the metadata transaction.
		error = sfs_write_data(filesystem, physical, block);
		if (error != 0)
			break;
		total += amount;
	}
	if (total == 0)
		return error;
	// Commit only the successfully written or staged prefix.
	if (offset + total > inode->size || filesystem->journal) {
		if (offset + total > inode->size)
			inode->size = offset + total;
		sfs_touch(filesystem, inode, false);
		if (sfs_write_inode(filesystem, inode_number, inode) != 0)
			return -EIO;
	}
	*write_length = total;
	return 0;
}

int
sfs_read(struct vnode *vnode, uint64_t offset, void *buffer, size_t length,
	size_t *read_length)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct sfs_inode inode;
	int error = sfs_read_inode(node->filesystem, node->inode_number, &inode);

	if (error != 0)
		return error;
	error = read_inode_data(node, &inode,
	    offset, buffer, length, read_length);
	uint64_t now = sfs_now(node->filesystem);
	// relatime keeps repeated reads from forcing a journal commit.
	if (!error && *read_length && now > inode.atime &&
	    (inode.atime <= inode.mtime || inode.atime <= inode.ctime ||
	    now - inode.atime >= 86400000000000ULL)) {
		inode.atime = now;
		error = sfs_write_inode(node->filesystem, node->inode_number, &inode);
	}
	if (error == 0)
		sfs_sync_vnode(node, &inode);
	return error;
}

int
sfs_write(struct vnode *vnode, uint64_t offset, const void *buffer,
	size_t length, size_t *write_length)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct sfs_inode inode;
	int error;

	if (write_length == NULL)
		return -EINVAL;
	*write_length = 0;
	error = sfs_read_inode(node->filesystem, node->inode_number, &inode);

	if (error != 0)
		return error;
	error = write_inode_data(node->filesystem, node->inode_number, &inode,
	    offset, buffer, length, write_length);
	if (error == 0)
		sfs_sync_vnode(node, &inode);
	return error;
}
