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

// Only mutate a fully validated image, with the read-only cache disabled.
// A surviving directory entry means the unlink never committed.
static int
recover_orphans(struct silliconfs *fs)
{
	for (uint64_t i = 2; i <= fs->super.inode_count; i++) {
		uint32_t number = (uint32_t)i;
		int error;
		if (fs->inode_unlinked[number] == 0)
			continue;
		if (fs->inode_unlinked[number] == SFS_CLEAR_RECORD) {
			struct sfs_inode empty = { 0 };
			error = sfs_write_inode(fs, number, &empty);
		} else if (fs->inode_unlinked[number] == SFS_RECLAIM) {
			error = sfs_release_inode_storage(fs, number);
		} else {
			struct sfs_inode inode;
			error = sfs_read_inode(fs, number, &inode);
			if (error == 0) {
				inode.flags = 0;
				error = sfs_write_inode(fs, number, &inode);
			}
		}
		if (error != 0)
			return error;
		fs->inode_unlinked[number] = 0;
	}
	return 0;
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
			if (error == 0)
				error = recover_orphans(filesystem);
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
