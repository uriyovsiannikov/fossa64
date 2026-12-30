#include "sfs_internal.h"

static void sfs_destroy(struct vnode *);
static int sfs_chmod(struct vnode *, uint32_t);
static int sfs_chown(struct vnode *, uint32_t, uint32_t);
static void sync_vnode(struct sfs_node *, const struct sfs_inode *);

static int
sfs_can_unmount(struct vnode *root)
{
	struct sfs_node *node = root->private_data;
	return root->references == 1 && node->filesystem->references == 1
	    ? 0
	    : -EBUSY;
}
static int
sfs_sync(struct vnode *vnode)
{
	struct sfs_node *node = vnode->private_data;
	return node->filesystem->device.flush
	    ? node->filesystem->device.flush(node->filesystem->device.context)
	    : -EOPNOTSUPP;
}

static const struct vnode_operations sfs_operations = {
    .can_unmount = sfs_can_unmount,
    .sync = sfs_sync,
    .lookup = sfs_lookup,
    .create = sfs_create,
    .remove = sfs_remove,
    .rename_file = sfs_rename_file,
    .read = sfs_read,
    .write = sfs_write,
    .truncate = sfs_truncate,
    .readdir = sfs_readdir,
    .destroy = sfs_destroy,
    .chmod = sfs_chmod,
    .chown = sfs_chown};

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
	uint64_t end;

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
	end = offset + length;
	while (total < length) {
		uint64_t position = offset + total;
		uint32_t logical = (uint32_t)(position / SILLICONFS_BLOCK_SIZE);
		uint32_t physical;
		size_t within = (size_t)(position % SILLICONFS_BLOCK_SIZE);
		size_t amount = SILLICONFS_BLOCK_SIZE - within;
		int error = sfs_map_block(filesystem, inode_number, inode, logical, true,
		    &physical);

		if (error != 0)
			return error;
		if (amount > length - total)
			amount = length - total;
		error = sfs_read_block(filesystem, physical, block);
		if (error != 0)
			return error;
		memcpy(block + within, (const uint8_t *)buffer + total, amount);
		error = sfs_write_block(filesystem, physical, block);
		if (error != 0)
			return error;
		total += amount;
	}
	if (end > inode->size) {
		inode->size = end;
		if (sfs_write_inode(filesystem, inode_number, inode) != 0)
			return -EIO;
	}
	*write_length = total;
	return 0;
}

struct sfs_node *
sfs_node_from_vnode(struct vnode *node)
{
	return (struct sfs_node *)node->private_data;
}

static int
sfs_chmod(struct vnode *vnode, uint32_t mode)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct sfs_inode inode;
	int error = sfs_read_inode(node->filesystem, node->inode_number, &inode);
	if (error != 0)
		return error;
	inode.mode = (uint16_t)((inode.mode & SFS_MODE_TYPE) | (mode & 07777U));
	error = sfs_write_inode(node->filesystem, node->inode_number, &inode);
	if (error == 0)
		sync_vnode(node, &inode);
	return error;
}

static int
sfs_chown(struct vnode *vnode, uint32_t uid, uint32_t gid)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct sfs_inode inode;
	int error = sfs_read_inode(node->filesystem, node->inode_number, &inode);
	if (error != 0)
		return error;
	inode.uid = uid;
	inode.gid = gid;
	inode.mode &= (uint16_t)~06000U;
	error = sfs_write_inode(node->filesystem, node->inode_number, &inode);
	if (error == 0)
		sync_vnode(node, &inode);
	return error;
}

static void
sync_vnode(struct sfs_node *node, const struct sfs_inode *inode)
{
	node->vnode.type = sfs_vnode_type(inode->mode);
	node->vnode.mode = inode->mode & 07777U;
	node->vnode.uid = inode->uid;
	node->vnode.gid = inode->gid;
	node->vnode.size = inode->size;
}

int
sfs_make_node(struct silliconfs *filesystem, uint32_t number,
	struct vnode **result)
{
	struct sfs_inode inode;
	struct sfs_node *node;
	int error = sfs_read_inode(filesystem, number, &inode);

	if (error != 0)
		return error;
	// every live reference to an inode must see the same ownership and mode.
	// in particular, chown through a path must revoke fchmod on old FDs
	node = filesystem->inode_vnodes[number];
	if (node != NULL) {
		if (!vnode_get(&node->vnode))
			return -EOVERFLOW;
		sync_vnode(node, &inode);
		*result = &node->vnode;
		return 0;
	}
	node = kheap_alloc(sizeof(*node));
	if (node == NULL)
		return -ENOMEM;
	if (filesystem->references == UINT32_MAX) {
		(void)kheap_free(node);
		return -EOVERFLOW;
	}
	filesystem->references++;
	filesystem->inode_vnodes[number] = node;
	node->filesystem = filesystem;
	node->inode_number = number;
	node->unlinked_parent = NULL;
	node->vnode = (struct vnode){
		.operations = &sfs_operations,
		.inode = number,
		.references = 1,
		.private_data = node
	};
	sync_vnode(node, &inode);
	*result = &node->vnode;
	return 0;
}

static void
sfs_destroy(struct vnode *vnode)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *filesystem = node->filesystem;
	uint32_t number = node->inode_number;
	struct vnode *parent = node->unlinked_parent;

	filesystem->inode_vnodes[number] = NULL;
	(void)kheap_free(node);
	if (filesystem->inode_unlinked[number]) {
		(void)sfs_release_inode_storage(filesystem, number);
		filesystem->inode_unlinked[number] = 0;
	}
	if (--filesystem->references == 0)
	{
		(void)kheap_free(filesystem->inode_vnodes);
		(void)kheap_free(filesystem->inode_unlinked);
		(void)kheap_free(filesystem);
	}
	vnode_put(parent);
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
		sync_vnode(node, &inode);
	return error;
}

int
sfs_write(struct vnode *vnode, uint64_t offset, const void *buffer,
	size_t length, size_t *write_length)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct sfs_inode inode;
	int error = sfs_read_inode(node->filesystem, node->inode_number, &inode);

	if (error != 0)
		return error;
	error = write_inode_data(node->filesystem, node->inode_number, &inode,
	    offset, buffer, length, write_length);
	if (error == 0)
		sync_vnode(node, &inode);
	return error;
}

int
sfs_truncate(struct vnode *vnode, uint64_t size)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *filesystem = node->filesystem;
	struct sfs_inode inode;
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint8_t table[SILLICONFS_BLOCK_SIZE];
	int error = sfs_read_inode(filesystem, node->inode_number, &inode);

	if (error != 0)
		return error;
	if ((inode.mode & SFS_MODE_TYPE) != SFS_MODE_REGULAR)
		return -EISDIR;
	if (size > SILLICONFS_MAX_FILE_SIZE)
		return -EOVERFLOW;
	if (size < inode.size) {
		uint32_t keep_blocks = (uint32_t)(size / SILLICONFS_BLOCK_SIZE +
		    (size % SILLICONFS_BLOCK_SIZE != 0));

		if (size % SILLICONFS_BLOCK_SIZE != 0) {
			uint32_t physical;
			error = sfs_map_block(filesystem, node->inode_number, &inode,
			    (uint32_t)(size / SILLICONFS_BLOCK_SIZE), false, &physical);
			if (error != 0)
				return error;
			if (physical != 0) {
				error = sfs_read_block(filesystem, physical, block);
				if (error != 0)
					return error;
				memset(block + size % SILLICONFS_BLOCK_SIZE, 0,
				    SILLICONFS_BLOCK_SIZE -
				    (size_t)(size % SILLICONFS_BLOCK_SIZE));
				error = sfs_write_block(filesystem, physical, block);
				if (error != 0)
					return error;
			}
		}
		for (uint32_t i = keep_blocks; i < SFS_DIRECT; i++) {
			if (inode.direct[i] != 0) {
				error = sfs_free_block(filesystem, inode.direct[i]);
				if (error != 0)
					return error;
				inode.direct[i] = 0;
			}
		}
		if (inode.indirect != 0) {
			bool any = false;

			error = sfs_read_block(filesystem, inode.indirect, table);
			if (error != 0)
				return error;
			for (uint32_t i = 0; i < SFS_INDIRECT_COUNT; i++) {
				uint32_t logical = SFS_DIRECT + i;
				uint32_t physical = get_le32(table + i * 4);

				if (physical != 0 && logical >= keep_blocks) {
					error = sfs_free_block(filesystem, physical);
					if (error != 0)
						return error;
					put_le32(table + i * 4, 0);
				} else if (physical != 0) {
					any = true;
				}
			}
			if (any) {
				error = sfs_write_block(filesystem, inode.indirect, table);
				if (error != 0)
					return error;
			} else {
				error = sfs_free_block(filesystem, inode.indirect);
				if (error != 0)
					return error;
				inode.indirect = 0;
			}
		}
		if (inode.double_indirect != 0) {
			bool any_level = false;

			error = sfs_read_block(filesystem, inode.double_indirect, block);
			if (error != 0)
				return error;
			for (uint32_t level = 0; level < SFS_INDIRECT_COUNT;
			    level++) {
				uint32_t table_number =
				    get_le32(block + level * 4);
				bool any = false;

				if (table_number == 0)
					continue;
				error = sfs_read_block(filesystem, table_number, table);
				if (error != 0)
					return error;
				for (uint32_t i = 0; i < SFS_INDIRECT_COUNT;
				    i++) {
					uint32_t logical = SFS_DOUBLE_START +
					    level * SFS_INDIRECT_COUNT + i;
					uint32_t physical =
					    get_le32(table + i * 4);

					if (physical != 0 &&
					    logical >= keep_blocks) {
						error = sfs_free_block(filesystem,
						    physical);
						if (error != 0)
							return error;
						put_le32(table + i * 4, 0);
					} else if (physical != 0) {
						any = true;
					}
				}
				if (any) {
					error = sfs_write_block(filesystem,
					    table_number, table);
					if (error != 0)
						return error;
					any_level = true;
				} else {
					error = sfs_free_block(filesystem,
					    table_number);
					if (error != 0)
						return error;
					put_le32(block + level * 4, 0);
				}
			}
			if (any_level) {
				error = sfs_write_block(filesystem,
				    inode.double_indirect, block);
				if (error != 0)
					return error;
			} else {
				error = sfs_free_block(filesystem,
				    inode.double_indirect);
				if (error != 0)
					return error;
				inode.double_indirect = 0;
			}
		}
	}
	inode.size = size;
	error = sfs_write_inode(filesystem, node->inode_number, &inode);
	if (error == 0)
		sync_vnode(node, &inode);
	return error;
}

int
silliconfs_mount(const struct silliconfs_device *device, struct vnode **root)
{
	struct silliconfs *filesystem;
	struct vnode *root_node;
	int error;

	if (device == NULL || root == NULL || device->block_count == 0 ||
	    device->read_block == NULL || device->write_block == NULL)
		return -EINVAL;
	*root = NULL;
	filesystem = kheap_alloc(sizeof(*filesystem));
	if (filesystem == NULL)
		return -ENOMEM;
	memset(filesystem, 0, sizeof(*filesystem));
	filesystem->device = *device;
	filesystem->super.total_blocks = device->block_count;
	error = sfs_load_superblock(filesystem);
	if (error == 0) {
		size_t refs_size = ((size_t)filesystem->super.inode_count + 1U) *
		    sizeof(*filesystem->inode_vnodes);
		size_t unlinked_size = (size_t)filesystem->super.inode_count + 1U;
		filesystem->inode_vnodes = kheap_alloc(refs_size);
		filesystem->inode_unlinked = kheap_alloc(unlinked_size);
		if (filesystem->inode_vnodes == NULL ||
		    filesystem->inode_unlinked == NULL)
			error = -ENOMEM;
		else {
			memset(filesystem->inode_vnodes, 0, refs_size);
			memset(filesystem->inode_unlinked, 0, unlinked_size);
		}
	}
	if (error == 0) {
		struct sfs_validation_cache *cache = kheap_alloc(sizeof(*cache));
		if (cache == NULL) {
			error = -ENOMEM;
		} else {
			for (unsigned int i = 0; i < 3; i++)
				cache->slots[i].block = 0;
			filesystem->validation_cache = cache;
			error = sfs_validate_filesystem(filesystem);
			filesystem->validation_cache = NULL;
			(void)kheap_free(cache);
		}
	}
	if (error != 0) {
		(void)kheap_free(filesystem->inode_vnodes);
		(void)kheap_free(filesystem->inode_unlinked);
		(void)kheap_free(filesystem);
		return error;
	}
	error = sfs_make_node(filesystem, SFS_ROOT_INODE, &root_node);
	if (error != 0) {
		(void)kheap_free(filesystem->inode_vnodes);
		(void)kheap_free(filesystem->inode_unlinked);
		(void)kheap_free(filesystem);
		return error;
	}
	*root = root_node;
	return 0;
}
