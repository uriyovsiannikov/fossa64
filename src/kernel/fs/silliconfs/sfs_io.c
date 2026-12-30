#include "sfs_internal.h"

// a file read visits the same allocation map and block tables repeatedly.
// keep the blocks for that read only; writes need no cache invalidation
struct sfs_read_cache {
	uint32_t bitmap_block;
	uint32_t table_block;
	uint32_t level;
	uint32_t level_table;
	bool level_valid;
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
	    block >= filesystem->super.total_blocks)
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
	int error;

	if ((uint64_t)logical >= SILLICONFS_MAX_FILE_BLOCKS)
		return -EIO;
	if (logical < SFS_DIRECT) {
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
	if (physical != NULL)
		*physical = number;
	if (number == 0) {
		memset(block, 0, SILLICONFS_BLOCK_SIZE);
		return 0;
	}
	error = check_read_block(filesystem, number, cache);
	if (error != 0)
		return error;
	return sfs_read_block(filesystem, number, block);
}

int
sfs_read_logical_block(struct silliconfs *filesystem,
    const struct sfs_inode *inode, uint32_t logical, uint8_t *block,
    uint32_t *physical)
{
	return read_logical_block_cached(filesystem, inode, logical, block,
	    physical, NULL);
}

// resolve (and optionally allocate) one entry of an on disk block table
static int
map_table_entry(struct silliconfs *filesystem, uint32_t table_block,
	uint32_t entry, bool create, uint32_t *physical)
{
	uint8_t table[SILLICONFS_BLOCK_SIZE];
	uint32_t block;
	int error = sfs_read_block(filesystem, table_block, table);

	if (error != 0)
		return error;
	block = get_le32(table + entry * 4);
	if (block == 0 && create) {
		error = sfs_allocate_block(filesystem, &block);
		if (error != 0)
			return error;
		put_le32(table + entry * 4, block);
		error = sfs_write_block(filesystem, table_block, table);
		if (error != 0)
			return error;
	}
	if (block != 0) {
		error = sfs_validate_allocated_block(filesystem, block);
		if (error != 0)
			return error;
	}
	*physical = block;
	return 0;
}

int
sfs_map_block(struct silliconfs *filesystem, uint32_t inode_number,
	struct sfs_inode *inode, uint32_t logical, bool create, uint32_t *physical)
{
	uint32_t block;
	uint32_t table;
	uint32_t index;
	uint32_t level;
	uint32_t entry;
	int error;

	if ((uint64_t)logical >= SILLICONFS_MAX_FILE_BLOCKS || physical == NULL)
		return -EOVERFLOW;
	if (logical < SFS_DIRECT) {
		block = inode->direct[logical];
		if (block == 0 && create) {
			error = sfs_allocate_block(filesystem, &block);
			if (error != 0)
				return error;
			inode->direct[logical] = block;
			error = sfs_write_inode(filesystem, inode_number, inode);
			if (error != 0)
				return error;
		}
		if (block != 0) {
			error = sfs_validate_allocated_block(filesystem, block);
			if (error != 0)
				return error;
		}
		*physical = block;
		return 0;
	}
	if (logical < SFS_DOUBLE_START) {
		if (inode->indirect == 0) {
			if (!create) {
				*physical = 0;
				return 0;
			}
			error = sfs_allocate_block(filesystem, &inode->indirect);
			if (error != 0)
				return error;
			error = sfs_write_inode(filesystem, inode_number, inode);
			if (error != 0)
				return error;
		} else {
			error = sfs_validate_allocated_block(filesystem,
			    inode->indirect);
			if (error != 0)
				return error;
		}
		return map_table_entry(filesystem, inode->indirect,
		    logical - SFS_DIRECT, create, physical);
	}
	index = logical - SFS_DOUBLE_START;
	level = index / SFS_INDIRECT_COUNT;
	entry = index % SFS_INDIRECT_COUNT;
	if (inode->double_indirect == 0) {
		if (!create) {
			*physical = 0;
			return 0;
		}
		error = sfs_allocate_block(filesystem, &inode->double_indirect);
		if (error != 0)
			return error;
		error = sfs_write_inode(filesystem, inode_number, inode);
		if (error != 0)
			return error;
	} else {
		error = sfs_validate_allocated_block(filesystem,
		    inode->double_indirect);
		if (error != 0)
			return error;
	}
	error = map_table_entry(filesystem, inode->double_indirect, level,
	    create, &table);
	if (error != 0)
		return error;
	if (table == 0) {
		*physical = 0;
		return 0;
	}
	return map_table_entry(filesystem, table, entry, create, physical);
}

static int
read_inode_data(struct silliconfs *filesystem, uint32_t inode_number,
	struct sfs_inode *inode, uint64_t offset, void *buffer, size_t length,
	size_t *read_length)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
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
		error = read_logical_block_cached(filesystem, inode, logical, block,
		    NULL, &cache);
		if (error != 0)
			return error;
		memcpy((uint8_t *)buffer + total, block + within, amount);
		total += amount;
	}
	(void)inode_number;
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
		error = sfs_map_block(filesystem, inode_number, inode, logical, true,
		    &physical);

		if (error != 0)
			break;
		if (amount > length - total)
			amount = length - total;
		error = sfs_read_block(filesystem, physical, block);
		if (error != 0)
			break;
		memcpy(block + within, (const uint8_t *)buffer + total, amount);
		error = sfs_write_block(filesystem, physical, block);
		if (error != 0)
			break;
		total += amount;
	}
	if (total == 0)
		return error;
	// Commit only the prefix that reached the device.
	if (offset + total > inode->size) {
		inode->size = offset + total;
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
	error = read_inode_data(node->filesystem, node->inode_number, &inode,
	    offset, buffer, length, read_length);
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
