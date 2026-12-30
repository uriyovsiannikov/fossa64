#include "sfs_internal.h"
#include "abi/ioctl.h"

static void sfs_destroy(struct vnode *);
static int sfs_chmod(struct vnode *, uint32_t);
static int sfs_chown(struct vnode *, uint32_t, uint32_t);

static int
sfs_can_unmount(struct vnode *root)
{
	struct sfs_node *node = root->private_data;
	if (root->references != 1 || node->filesystem->references != 1)
		return -EBUSY;
	// Directory updates can outlive every child vnode. Surface a new
	// drain error before detaching, but allow a failed mount to be
	// detached on retry so the next mount can replay the journal.
	struct silliconfs *fs = node->filesystem;
	if (!fs->batch)
		return 0;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = fs->device.write_block ? sfs_batch_drain(fs) : 0;
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}
static int
sfs_sync(struct vnode *vnode)
{
	struct sfs_node *node = vnode->private_data;
	return node->filesystem->device.flush
	    ? node->filesystem->device.flush(node->filesystem->device.context)
	    : -EOPNOTSUPP;
}

// Include indirect tables in st_blocks. Skip holes without reading data.
static int
count_table(struct silliconfs *fs, uint32_t number, unsigned depth, uint64_t *count)
{
	if (!number)
		return 0;
	uint8_t table[SILLICONFS_BLOCK_SIZE];
	int error = sfs_read_block(fs, number, table);
	if (error)
		return error;
	(*count)++;
	for (unsigned i = 0; i < SFS_INDIRECT_COUNT; i++) {
		uint32_t child = get_le32(table + i * 4);
		if (!child)
			continue;
		if (depth == 1)
			(*count)++;
		else if ((error = count_table(fs, child, depth - 1, count)) != 0)
			return error;
	}
	return 0;
}

static int
count_range(struct silliconfs *fs, uint32_t first, uint32_t count, void *arg)
{
	(void)fs;
	(void)first;
	*(uint64_t *)arg += count;
	return 0;
}

static int
sfs_allocation(struct vnode *vnode, uint64_t *blocks, uint32_t *blksize)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *fs = node->filesystem;
	struct sfs_inode inode;
	uint64_t flags = 0;
	if (fs->journal)
		flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = fs->journal && !fs->device.write_block ? -EIO :
	    sfs_read_inode(fs, node->inode_number, &inode);
	if (!error) {
		uint64_t count = inode.extent_count;
		for (unsigned i = 0; i < SFS_DIRECT; i++)
			count += inode.direct[i] != 0;
		error = sfs_tree_walk(fs, &inode, count_range, &count);
		if (!error)
			error = count_table(fs, inode.indirect, 1, &count);
		if (!error)
			error = count_table(fs, inode.double_indirect, 2, &count);
		*blocks = count * (SILLICONFS_BLOCK_SIZE / 512);
		*blksize = SILLICONFS_BLOCK_SIZE;
	}
	if (fs->journal)
		spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static const struct vnode_operations sfs_operations = {
    .seek_region = sfs_seek_region,
    .allocation = sfs_allocation,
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
    .readdir_cursor = sfs_readdir_cursor,
    .destroy = sfs_destroy,
    .chmod = sfs_chmod,
    .chown = sfs_chown};

// Only v3 uses the staged block overlay. Serialize vnode operations on
// that mount so another reader cannot observe an unfinished transaction.
// Device drivers here use synchronous polling, as for the fd offset lock.
static int
journal_lookup(struct vnode *vnode, const char *name, size_t length,
    struct vnode **result)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = fs->device.write_block ?
	    sfs_lookup(vnode, name, length, result) : -EIO;
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
finish_directory(struct vnode *vnode, int error)
{
	struct sfs_node *parent = sfs_node_from_vnode(vnode);
	struct silliconfs *fs = parent->filesystem;
	struct sfs_inode inode;
	bool changed = !error && sfs_log_pending(fs);
	if (changed) {
		error = sfs_read_inode(fs, parent->inode_number, &inode);
		if (!error && sfs_now(fs)) {
			sfs_touch(fs, &inode, false);
			error = sfs_write_inode(fs, parent->inode_number, &inode);
		}
		if (error) {
			// The namespace change may already have marked a live vnode
			// for reclamation. Its directory entry survives log discard.
			fs->device.write_block = NULL;
			klog("SilliconFS: parent update failed, remount required\n");
		}
	}
	error = fs->buffering ? sfs_batch_finish(fs, error) : sfs_log_finish(fs, error);
	fs->buffering = false;
	if (!error && changed)
		sfs_sync_vnode(parent, &inode);
	return error;
}

static int
journal_create(struct vnode *vnode, const char *name, size_t length,
    enum vnode_type type, uint32_t mode, uint32_t uid, uint32_t gid,
    struct vnode **result)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	struct vnode *child = NULL;
	if (!result) {
		spinlock_unlock_irqrestore(&fs->journal_lock, flags);
		return -EINVAL;
	}
	// Stage fresh block initialization too. Directory growth may reuse
	// storage still referenced by the last committed directory tree.
	fs->buffering = fs->batch != NULL;
	int error = fs->device.write_block ? 0 : -EIO;
	if (!error)
		error = sfs_create(vnode, name, length, type, mode, uid, gid, &child);
	error = finish_directory(vnode, error);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	if (error)
		vnode_put(child);
	else
		*result = child;
	return error;
}

static int
journal_readlink(struct vnode *vnode, char *target)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *fs = node->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	struct sfs_inode inode;
	int error = fs->device.write_block ?
	    sfs_read_inode(fs, node->inode_number, &inode) : -EIO;
	if (!error)
		error = sfs_read_target(fs, &inode, target);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_symlink(struct vnode *dir, const char *name, size_t length,
    const char *target, uint32_t uid, uint32_t gid)
{
	struct silliconfs *fs = sfs_node_from_vnode(dir)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = sfs_batch_drain(fs);
	if (!error)
		error = sfs_symlink(dir, name, length, target, uid, gid);
	error = finish_directory(dir, error);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_link(struct vnode *directory, const char *name, size_t length,
    struct vnode *source)
{
	struct silliconfs *fs = sfs_node_from_vnode(directory)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = sfs_batch_drain(fs);
	if (!error)
		error = sfs_link(directory, name, length, source);
	error = finish_directory(directory, error);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_remove(struct vnode *vnode, const char *name, size_t length,
    bool directory)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	// Large orphan reaps can still checkpoint via sfs_log_finish.
	// The ordinary removal and its bitmap changes join the group.
	fs->buffering = fs->batch != NULL;
	int error = fs->device.write_block ? 0 : -EIO;
	if (!error)
		error = sfs_remove(vnode, name, length, directory);
	error = finish_directory(vnode, error);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_move(struct vnode *from, const char *old_name, struct vnode *to, const char *name)
{
	if (from->operations != to->operations)
		return -EXDEV;
	struct silliconfs *fs = sfs_node_from_vnode(from)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = sfs_batch_drain(fs);
	if (!error)
		error = sfs_move(from, old_name, to, name);
	error = finish_directory(to, error);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_rename_file(struct vnode *vnode, const char *old_name,
    size_t old_length, const char *name, size_t length)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = sfs_batch_drain(fs);
	if (!error)
		error = sfs_rename_file(vnode, old_name, old_length, name, length);
	error = finish_directory(vnode, error);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_read(struct vnode *vnode, uint64_t offset, void *buf, size_t length,
    size_t *done)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = fs->device.write_block ?
	    sfs_read(vnode, offset, buf, length, done) : -EIO;
	error = sfs_log_finish(fs, error);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_write(struct vnode *vnode, uint64_t offset, const void *buf,
    size_t length, size_t *done)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	if (done)
		*done = 0;
	bool buffered = fs->batch && length <= 4 * SILLICONFS_BLOCK_SIZE;
	int error = fs->device.write_block ? 0 : -EIO;
	// An older redo image must never overwrite a newer direct write.
	if (!error && !buffered)
		error = sfs_batch_drain(fs);
	if (!error) {
		fs->buffering = buffered;
		error = sfs_write(vnode, offset, buf, length, done);
		fs->buffering = false;
	}
	error = buffered ? sfs_batch_finish(fs, error) : sfs_log_finish(fs, error);
	if (!error && buffered && length)
		sfs_node_from_vnode(vnode)->buffered_writer = true;
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	if (error && done)
		*done = 0;
	return error;
}

static int
journal_truncate(struct vnode *vnode, uint64_t size)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = sfs_batch_drain(fs);
	if (!error)
		error = sfs_truncate(vnode, size);
	error = sfs_log_finish(fs, error);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_readdir(struct vnode *vnode, uint64_t index, struct vfs_dirent *entry)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = fs->device.write_block ?
	    sfs_readdir(vnode, index, entry) : -EIO;
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_readdir_cursor(struct vnode *vnode, uint64_t index,
    struct vfs_dirent *entry, struct vfs_dir_cursor *cursor)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = fs->device.write_block ?
	    sfs_readdir_cursor(vnode, index, entry, cursor) : -EIO;
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_chmod(struct vnode *vnode, uint32_t mode)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = sfs_batch_drain(fs);
	if (!error)
		error = sfs_chmod(vnode, mode);
	error = sfs_log_finish(fs, error);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
journal_chown(struct vnode *vnode, uint32_t uid, uint32_t gid)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	int error = sfs_batch_drain(fs);
	if (!error)
		error = sfs_chown(vnode, uid, gid);
	error = sfs_log_finish(fs, error);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static void
journal_writeback(struct vnode *root)
{
	struct silliconfs *fs = sfs_node_from_vnode(root)->filesystem;
	if (!fs->batch)
		return;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	// Commit failures are logged and latched for the next fsync.
	(void)sfs_batch_drain(fs);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
}

static int
journal_sync(struct vnode *vnode)
{
	struct silliconfs *fs = sfs_node_from_vnode(vnode)->filesystem;
	uint64_t flags = spinlock_lock_irqsave(&fs->journal_lock);
	// A successful commit already flushed the cleared journal header.
	// Keep explicit device sync for an empty batch and preserve the
	// unsupported result on devices without a flush callback.
	bool committing = fs->batch_operations != 0;
	int error = sfs_batch_drain(fs);
	if (!error && (!committing || !fs->device.flush))
		error = sfs_sync(vnode);
	spinlock_unlock_irqrestore(&fs->journal_lock, flags);
	return error;
}

static int
sfs_maintenance(struct vnode *vnode, uint64_t request, void *argument)
{
	(void)argument;
	if (request == OS_SFS_DEFRAG)
		return sfs_defrag(vnode);
	if (request == OS_SFS_TRIM)
		return sfs_trim(vnode);
	return -ENOTTY;
}

static const struct vnode_operations journal_operations = {
    .ioctl = sfs_maintenance,
    .fallocate = sfs_fallocate,
    .seek_region = sfs_seek_region,
    .allocation = sfs_allocation,
    .can_unmount = sfs_can_unmount,
    .sync = journal_sync,
    .writeback = journal_writeback,
    .lookup = journal_lookup,
    .create = journal_create,
    .link = journal_link,
    .symlink = journal_symlink,
    .readlink = journal_readlink,
    .remove = journal_remove,
    .move = journal_move,
    .rename_file = journal_rename_file,
    .read = journal_read,
    .write = journal_write,
    .truncate = journal_truncate,
    .readdir = journal_readdir,
    .readdir_cursor = journal_readdir_cursor,
    .destroy = sfs_destroy,
    .chmod = journal_chmod,
    .chown = journal_chown};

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
	uint64_t now = sfs_now(node->filesystem);
	if (now)
		inode.ctime = now;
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
	uint64_t now = sfs_now(node->filesystem);
	if (now)
		inode.ctime = now;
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
	node->vnode.atime = inode->atime;
	node->vnode.mtime = inode->mtime;
	node->vnode.ctime = inode->ctime;
	node->vnode.birthtime = inode->birthtime;
	node->vnode.nlink = inode->flags ? 0 : 1 + inode->extra_links;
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
	node->dir_generation = 0;
	node->buffered_writer = false;
	node->next_read = UINT64_MAX;
	node->vnode = (struct vnode){
		.operations = filesystem->journal ? &journal_operations : &sfs_operations,
		.inode = number,
		.references = 1,
		.private_data = node
	};
	sfs_sync_vnode(node, &inode);
	*result = &node->vnode;
	return 0;
}

static void
free_filesystem(struct silliconfs *filesystem)
{
	for (unsigned i = 0; i < SFS_INDEX_SLOTS; i++)
		(void)kheap_free(filesystem->indexes[i]);
	(void)kheap_free(filesystem->batch);
	(void)kheap_free(filesystem->journal);
	(void)kheap_free(filesystem->io_storage);
	(void)kheap_free(filesystem->cache);
	(void)kheap_free(filesystem->inode_vnodes);
	(void)kheap_free(filesystem->inode_unlinked);
	(void)kheap_free(filesystem);
}

static void
sfs_destroy(struct vnode *vnode)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct silliconfs *filesystem = node->filesystem;
	uint32_t number = node->inode_number;
	struct vnode *parent = node->unlinked_parent;

	// Newly created nodes can be dropped under journal_lock on rollback.
	// Only previously published writers need a last-reference flush.
	if (node->buffered_writer || (filesystem->batch && filesystem->references == 1)) {
		uint64_t flags = spinlock_lock_irqsave(&filesystem->journal_lock);
		(void)sfs_batch_drain(filesystem);
		spinlock_unlock_irqrestore(&filesystem->journal_lock, flags);
	}
	filesystem->inode_vnodes[number] = NULL;
	(void)kheap_free(node);
	if (filesystem->inode_unlinked[number]) {
		sfs_forget_index(filesystem, number);
		uint64_t flags = 0;
		if (filesystem->journal)
			flags = spinlock_lock_irqsave(&filesystem->journal_lock);
		if (filesystem->device.write_block) {
			int error = sfs_release_inode_storage(filesystem, number);
			(void)sfs_log_finish(filesystem, error);
		}
		filesystem->inode_unlinked[number] = 0;
		if (filesystem->journal)
			spinlock_unlock_irqrestore(&filesystem->journal_lock, flags);
	}
	if (--filesystem->references == 0)
		free_filesystem(filesystem);
	vnode_put(parent);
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
	if (!error && (filesystem->primary_bad || filesystem->backup_bad))
		klog("SilliconFS: one superblock damaged, run offline fsck to restore it\n");
	if (error == 0)
		error = sfs_log_open(filesystem);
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
		sfs_cache_init(filesystem);
		error = sfs_validate_filesystem(filesystem, NULL);
		if (error == 0)
			error = sfs_log_replay(filesystem);
		if (error == 0)
			error = sfs_recover_orphans(filesystem);
	}
	if (error == 0)
		error = sfs_make_node(filesystem, SFS_ROOT_INODE, &root_node);
	if (error != 0) {
		free_filesystem(filesystem);
		return error;
	}
	if (filesystem->journal && device->writeback)
		sfs_batch_init(filesystem);
	if (filesystem->journal && (device->write_blocks ||
	    (device->read_blocks && filesystem->cache_sets >= SFS_IO_BLOCKS)))
		filesystem->io_storage = kheap_alloc((SFS_IO_BLOCKS + 1) *
		    SILLICONFS_BLOCK_SIZE - 1);
	*root = root_node;
	return 0;
}
