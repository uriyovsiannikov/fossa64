#include "sfs_internal.h"

static void sfs_destroy(struct vnode *);
static int sfs_chmod(struct vnode *, uint32_t);
static int sfs_chown(struct vnode *, uint32_t, uint32_t);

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
		sfs_sync_vnode(node, &inode);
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
		sfs_sync_vnode(node, &inode);
	return error;
}

void
sfs_sync_vnode(struct sfs_node *node, const struct sfs_inode *inode)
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
		sfs_sync_vnode(node, &inode);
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
	sfs_sync_vnode(node, &inode);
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
		sfs_sync_vnode(node, &inode);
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
