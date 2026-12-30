#include "sfs_internal.h"

static uint16_t align4_u16(uint32_t);
static void write_dir_record(uint8_t *, uint32_t, uint16_t, const char *, uint8_t, uint8_t);

static void
directory_changed(struct sfs_node *node)
{
	node->dir_generation++;
	sfs_forget_index(node->filesystem, node->inode_number);
}

static int
find_directory_entry(struct silliconfs *filesystem,
	const struct sfs_inode *directory, const char *name, size_t name_length,
	uint32_t *number, uint8_t *type)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint64_t position = 0;
	int error;

	while (position < directory->size) {
		uint32_t logical = (uint32_t)(position / SILLICONFS_BLOCK_SIZE);
		uint32_t physical;
		error = sfs_read_logical_block(filesystem, directory, logical, block,
		    &physical);
		if (error != 0 || physical == 0)
			return -EIO;
		for (uint32_t offset = 0; offset < SILLICONFS_BLOCK_SIZE;) {
			const uint8_t *record = block + offset;
			uint16_t record_length = get_le16(record + 4);
			uint8_t record_name_length = record[6];

			if (record_length < SFS_DIR_HEADER ||
			    record_length > SILLICONFS_BLOCK_SIZE - offset ||
			    record_length % 4 != 0 ||
			    (record_name_length == 0 && get_le32(record) != 0) ||
			    (record_name_length != 0 && record_length < ((SFS_DIR_HEADER + record_name_length + 3U) &
			    ~3U)))
				return -EIO;
			if (record_name_length != 0 && record_name_length == name_length &&
			    memcmp(record + SFS_DIR_HEADER, name, name_length) == 0) {
				*number = get_le32(record);
				*type = record[7];
				return 0;
			}
			offset += record_length;
		}
		position += SILLICONFS_BLOCK_SIZE;
	}
	return -ENOENT;
}

struct sfs_record_location {
 uint32_t physical, offset, number;
 uint16_t length;
 uint8_t type;
};
static int
sfs_record_find(struct silliconfs *fs, const struct sfs_inode *directory,
 const char *name, size_t name_length, struct sfs_record_location *found)
{
 uint8_t block[SILLICONFS_BLOCK_SIZE];
 for(uint32_t logical=0;logical<directory->size/SILLICONFS_BLOCK_SIZE;logical++) {
  uint32_t physical;
  int error=sfs_read_logical_block(fs,directory,logical,block,&physical);
  if(error || !physical) return error ? error : -EIO;
  for(uint32_t off=0;off<SILLICONFS_BLOCK_SIZE;) {
   const uint8_t *record=block+off;
   uint16_t length=get_le16(record+4);
   uint8_t n=record[6];
   if(length<SFS_DIR_HEADER || length>SILLICONFS_BLOCK_SIZE-off || length%4 ||
      (get_le32(record)!=0 && (!n || length<align4_u16(SFS_DIR_HEADER+n))))
    return -EIO;
   if(get_le32(record) && n==name_length && !memcmp(record+SFS_DIR_HEADER,name,n)) {
    *found=(struct sfs_record_location){physical,off,get_le32(record),length,record[7]};
    return 0;
   }
   off+=length;
  }
 }
 return -ENOENT;
}
static void
sfs_restore_rename(struct silliconfs *fs, uint32_t first, const uint8_t *first_data,
 uint32_t second, const uint8_t *second_data)
{
 if(fs->journal) return; // the caller discards the entire staged update
 int a=sfs_write_block(fs,first,first_data);
 int b=second==first ? 0 : sfs_write_block(fs,second,second_data);
 if(a || b) {
  klog("panic: cannot restore failed rename directory records\n");
  kernel_halt();
 }
}
static int
drop_link(struct silliconfs *fs, uint32_t number, struct sfs_inode *inode)
{
	if (inode->extra_links)
		inode->extra_links--;
	else
		inode->flags = SFS_ORPHAN;
	uint64_t now = sfs_now(fs);
	if (now)
		inode->ctime = now;
	int error = sfs_write_inode(fs, number, inode);
	return error != 0 || fs->journal ? error : sfs_barrier(fs);
}

int
sfs_rename_file(struct vnode *directory, const char *old_name, size_t old_length,
 const char *new_name, size_t new_length)
{
 struct sfs_node *node=sfs_node_from_vnode(directory);
 struct silliconfs *fs=node->filesystem;
 struct sfs_inode inode;
 struct sfs_record_location source, target;
 uint8_t old_source[SILLICONFS_BLOCK_SIZE], old_target[SILLICONFS_BLOCK_SIZE];
 uint8_t new_source[SILLICONFS_BLOCK_SIZE], new_target[SILLICONFS_BLOCK_SIZE];
 int error;
 if(!old_length || !new_length || new_length>VFS_NAME_MAX) return -EINVAL;
 if(fs->inode_unlinked[node->inode_number]) return -ENOENT;
 error=sfs_read_inode(fs,node->inode_number,&inode);
 if(error) return error;
 error=sfs_record_find(fs,&inode,old_name,old_length,&source);
 if(error) return error;
 if(source.type!=VNODE_REGULAR && source.type!=VNODE_SYMLINK) return -EOPNOTSUPP;
 error=sfs_record_find(fs,&inode,new_name,new_length,&target);
 if(error!=-ENOENT && error) return error;
 bool replacing=error==0;
 if(replacing && target.number==source.number) return 0;
 if(replacing && target.type!=VNODE_REGULAR && target.type!=VNODE_SYMLINK) return -EISDIR;
 if(!replacing && align4_u16(SFS_DIR_HEADER+new_length)>source.length)
  return -EOPNOTSUPP;
 error=sfs_read_block(fs,source.physical,old_source);
 if(error) return error;
 if(sfs_now(fs)) {
  struct sfs_inode moved;
  error=sfs_read_inode(fs,source.number,&moved);
  if(error) return error;
  moved.ctime=sfs_now(fs);
  error=sfs_write_inode(fs,source.number,&moved);
  if(error) return error;
  if(fs->inode_vnodes[source.number]) sfs_sync_vnode(fs->inode_vnodes[source.number],&moved);
 }
 directory_changed(node);
 memcpy(new_source,old_source,sizeof(new_source));
 if(!replacing) {
  write_dir_record(new_source+source.offset,source.number,source.length,new_name,
      (uint8_t)new_length,source.type);
  error=sfs_write_block(fs,source.physical,new_source);
  if(error) sfs_restore_rename(fs,source.physical,old_source,source.physical,old_source);
  return error;
 }
 struct sfs_inode overwritten;
 error=sfs_read_inode(fs,target.number,&overwritten);
 if(error) return error;
 error=drop_link(fs,target.number,&overwritten);
 if(error) return error;
 if(target.physical==source.physical) {
  put_le32(new_source+target.offset,source.number);
  new_source[target.offset+7]=source.type;
  memset(new_source+source.offset,0,source.length);
  put_le16(new_source+source.offset+4,source.length);
  error=sfs_write_block(fs,source.physical,new_source);
  if(error) sfs_restore_rename(fs,source.physical,old_source,source.physical,old_source);
 } else {
  error=sfs_read_block(fs,target.physical,old_target);
  if(error) return error;
  memcpy(new_target,old_target,sizeof(new_target));
  put_le32(new_target+target.offset,source.number);
  new_target[target.offset+7]=source.type;
  memset(new_source+source.offset,0,source.length);
  put_le16(new_source+source.offset+4,source.length);
  error=sfs_write_block(fs,target.physical,new_target);
  if(!error) error=sfs_write_block(fs,source.physical,new_source);
  if(error) sfs_restore_rename(fs,source.physical,old_source,target.physical,old_target);
 }
 if(error) return error;
 if(fs->inode_vnodes[target.number])
  sfs_sync_vnode(fs->inode_vnodes[target.number],&overwritten);
 if(!overwritten.flags) return 0;
 // the VFS holds the overwritten vnode through commit. existing opens retain
 // its inode/storage until the last reference is closed
 fs->inode_unlinked[target.number]=SFS_RECLAIM;
 if(fs->inode_vnodes[target.number]==NULL) {
  fs->inode_unlinked[target.number]=0;
  return sfs_release_inode_storage(fs,target.number);
 }
 return 0;
}

static int
check_empty_directory(struct silliconfs *fs, const struct sfs_inode *child)
{
	uint64_t pos = 0;
	unsigned int entries = 0;
	uint8_t scan[SILLICONFS_BLOCK_SIZE];
	while (pos < child->size) {
		uint32_t physical;
		int error = sfs_read_logical_block(fs, child,
		    (uint32_t)(pos / SILLICONFS_BLOCK_SIZE), scan, &physical);
		if (error != 0 || physical == 0) return -EIO;
		for (uint32_t off = 0; off < SILLICONFS_BLOCK_SIZE;) {
			uint16_t len = get_le16(scan + off + 4);
			if (len < SFS_DIR_HEADER || len > SILLICONFS_BLOCK_SIZE-off)
				return -EIO;
			if (get_le32(scan + off) != 0) entries++;
			off += len;
		}
		pos += SILLICONFS_BLOCK_SIZE;
	}
	if (entries > 2) return -ENOTEMPTY;
	return 0;
}

int
sfs_remove(struct vnode *directory_node, const char *name, size_t name_length,
	bool remove_directory)
{
	struct sfs_node *parent_node = sfs_node_from_vnode(directory_node);
	struct silliconfs *fs = parent_node->filesystem;
	struct sfs_inode parent, child;
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint64_t position = 0;
	uint32_t child_number = 0;
	uint8_t child_type = 0;
	uint32_t entry_physical = 0, entry_offset = 0;
	int error;
	if (directory_node->type != VNODE_DIRECTORY) return -ENOTDIR;
	if (name == NULL || name_length == 0 || name_length > VFS_NAME_MAX ||
	    sfs_name_is((const uint8_t *)name, (uint8_t)name_length, ".") ||
	    sfs_name_is((const uint8_t *)name, (uint8_t)name_length, ".."))
		return -EINVAL;
	error = sfs_read_inode(fs, parent_node->inode_number, &parent);
	if (error != 0) return error;
	while (position < parent.size) {
		uint32_t physical;
		error = sfs_read_logical_block(fs, &parent,
		    (uint32_t)(position / SILLICONFS_BLOCK_SIZE), block, &physical);
		if (error != 0 || physical == 0) return -EIO;
		for (uint32_t offset = 0; offset < SILLICONFS_BLOCK_SIZE;) {
			uint8_t *record = block + offset;
			uint16_t length = get_le16(record + 4);
			uint8_t n = record[6];
			if (length < SFS_DIR_HEADER ||
			    length > SILLICONFS_BLOCK_SIZE - offset ||
			    length % 4 != 0 ||
			    (n == 0 && get_le32(record) != 0) ||
			    (n != 0 && length <
			    ((SFS_DIR_HEADER + n + 3U) & ~3U)))
				return -EIO;
			if (n == name_length && get_le32(record) != 0 &&
			    memcmp(record + SFS_DIR_HEADER, name, name_length) == 0) {
				child_number = get_le32(record);
				child_type = record[7];
				entry_physical = physical;
				entry_offset = offset;
				break;
			}
			offset += length;
		}
		if (child_number != 0) break;
		position += SILLICONFS_BLOCK_SIZE;
	}
	if (child_number == 0) return -ENOENT;
	if ((child_type == VNODE_DIRECTORY) != remove_directory)
		return remove_directory ? -ENOTDIR : -EISDIR;
	error = sfs_read_inode(fs, child_number, &child);
	if (error != 0) return error;
	if (remove_directory) {
		error = check_empty_directory(fs, &child);
		if (error)
			return error;
	}
	// a zero inode marks a reusable directory record while preserving layout
	error = sfs_read_block(fs, entry_physical, block);
	if (error != 0) return error;
	error = drop_link(fs, child_number, &child);
	if (error != 0)
		return error;
	// retain the actual parent, so '..' cannot resolve a recycled inode
	struct sfs_node *held_child = remove_directory ?
	    fs->inode_vnodes[child_number] : NULL;
	if (held_child != NULL && !vnode_get(directory_node))
		return -EOVERFLOW;
	{
		uint8_t *record = block + entry_offset;
		uint16_t length = get_le16(record + 4);
		memset(record, 0, length);
		put_le16(record + 4, length);
		directory_changed(parent_node);
		error = sfs_write_block(fs, entry_physical, block);
	}
	if (error != 0) {
		if (held_child != NULL)
			vnode_put(directory_node);
		return error;
	}
	if (fs->inode_vnodes[child_number])
		sfs_sync_vnode(fs->inode_vnodes[child_number], &child);
	if (!child.flags)
		return 0;
	if (held_child != NULL)
		held_child->unlinked_parent = directory_node;
	fs->inode_unlinked[child_number] = SFS_RECLAIM;
	if (fs->inode_vnodes[child_number] == NULL) {
		sfs_forget_index(fs, child_number);
		fs->inode_unlinked[child_number] = 0;
		return sfs_release_inode_storage(fs, child_number);
	}
	return 0;
}

int
sfs_lookup(struct vnode *directory_node, const char *name, size_t name_length,
	struct vnode **result)
{
	struct sfs_node *node = sfs_node_from_vnode(directory_node);
	struct sfs_inode directory;
	uint32_t number;
	uint8_t type;
	int error;

	if (directory_node->type != VNODE_DIRECTORY)
		return -ENOTDIR;
	if (name == NULL || name_length == 0 || name_length > VFS_NAME_MAX ||
	    result == NULL)
		return -EINVAL;
	if (node->unlinked_parent != NULL && name_length == 2 &&
	    name[0] == '.' && name[1] == '.') {
		if (!vnode_get(node->unlinked_parent))
			return -EOVERFLOW;
		*result = node->unlinked_parent;
		return 0;
	}
	error = sfs_read_inode(node->filesystem, node->inode_number, &directory);
	if (error != 0)
		return error;
	if (directory.size > SILLICONFS_BLOCK_SIZE)
		error = sfs_index_lookup(node, &directory, name, name_length, &number);
	if (directory.size <= SILLICONFS_BLOCK_SIZE || error == -ENOMEM)
		error = find_directory_entry(node->filesystem, &directory, name,
		    name_length, &number, &type);
	if (error != 0)
		return error;
	return sfs_make_node(node->filesystem, number, result);
}

static uint16_t
align4_u16(uint32_t length)
{
	return (uint16_t)((length + 3U) & ~3U);
}

static void
write_dir_record(uint8_t *record, uint32_t number, uint16_t length,
	const char *name, uint8_t name_length, uint8_t type)
{
	put_le32(record, number);
	put_le16(record + 4, length);
	record[6] = name_length;
	record[7] = type;
	memcpy(record + SFS_DIR_HEADER, name, name_length);
	memset(record + SFS_DIR_HEADER + name_length, 0,
	    length - SFS_DIR_HEADER - name_length);
}

static int
append_directory_entry(struct silliconfs *filesystem, uint32_t parent_number,
	struct sfs_inode *parent, const char *name, size_t name_length,
	uint32_t child_number, uint8_t type)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint16_t needed = align4_u16(SFS_DIR_HEADER + (uint32_t)name_length);
	int error;

	for (uint32_t logical = 0; logical < parent->size / SILLICONFS_BLOCK_SIZE;
	    logical++) {
		uint32_t physical;
		error = sfs_read_logical_block(filesystem, parent, logical, block, &physical);
		if (error != 0 || physical == 0)
			return -EIO;
		for (uint32_t offset = 0; offset < SILLICONFS_BLOCK_SIZE;) {
			uint8_t *record = block + offset;
			uint16_t old_length = get_le16(record + 4);
			uint16_t minimal = align4_u16(SFS_DIR_HEADER + record[6]);

			if (old_length < minimal || old_length > SILLICONFS_BLOCK_SIZE - offset)
				return -EIO;
			if (!get_le32(record) && old_length >= needed) {
				write_dir_record(record, child_number, old_length,
				    name, (uint8_t)name_length, type);
				return sfs_write_block(filesystem, physical, block);
			}
			if (old_length - minimal >= needed) {
				uint16_t new_length = old_length - minimal;

				put_le16(record + 4, minimal);
				write_dir_record(record + minimal, child_number, new_length,
				    name, (uint8_t)name_length, type);
				return sfs_write_block(filesystem, physical, block);
			}
			offset += old_length;
		}
	}
	{
		uint32_t physical;
		uint32_t logical = (uint32_t)(parent->size / SILLICONFS_BLOCK_SIZE);

		error = sfs_map_block(filesystem, parent_number, parent, logical, true,
		    &physical);
		if (error != 0)
			return error;
		memset(block, 0, sizeof(block));
		write_dir_record(block, child_number, SILLICONFS_BLOCK_SIZE, name,
		    (uint8_t)name_length, type);
		error = sfs_write_block(filesystem, physical, block);
		if (error != 0)
			return error;
		parent->size += SILLICONFS_BLOCK_SIZE;
		return sfs_write_inode(filesystem, parent_number, parent);
	}
}


// A move is one v3 transaction. The caller pins both parents and any
// replacement until the transaction has either committed or been discarded.
static int
move_parent(struct silliconfs *fs, uint32_t number, struct sfs_inode *dir,
    uint32_t parent)
{
	uint32_t ancestor = parent;
	for (uint32_t i = 0; ancestor != SFS_ROOT_INODE; i++) {
		if (ancestor == number)
			return -EINVAL;
		if (i >= fs->super.inode_count)
			return -EIO;
		struct sfs_inode current;
		uint8_t type;
		int error = sfs_read_inode(fs, ancestor, &current);
		if (!error)
			error = find_directory_entry(fs, &current, "..", 2, &ancestor, &type);
		if (error || type != VNODE_DIRECTORY)
			return -EIO;
	}
	struct sfs_record_location up;
	int error = sfs_record_find(fs, dir, "..", 2, &up);
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	if (!error)
		error = sfs_read_block(fs, up.physical, block);
	if (error)
		return error;
	put_le32(block + up.offset, parent);
	return sfs_write_block(fs, up.physical, block);
}

int
sfs_move(struct vnode *from, const char *old_name, struct vnode *to, const char *name)
{
	struct sfs_node *src = sfs_node_from_vnode(from);
	struct sfs_node *dst = sfs_node_from_vnode(to);
	struct silliconfs *fs = src->filesystem;
	struct sfs_inode old_dir, new_dir, moved, victim;
	struct sfs_record_location a, b;
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	size_t length = strlen(name);
	if (!fs->journal || fs != dst->filesystem)
		return -EXDEV;
	if (!length || length > VFS_NAME_MAX || !*old_name ||
	    !strcmp(old_name, ".") || !strcmp(old_name, "..") ||
	    !strcmp(name, ".") || !strcmp(name, "..") || strchr(name, '/'))
		return -EINVAL;
	if (fs->inode_unlinked[src->inode_number] || fs->inode_unlinked[dst->inode_number])
		return -ENOENT;
	int error = sfs_read_inode(fs, src->inode_number, &old_dir);
	if (!error)
		error = sfs_read_inode(fs, dst->inode_number, &new_dir);
	if (!error)
		error = sfs_record_find(fs, &old_dir, old_name, strlen(old_name), &a);
	if (error)
		return error;
	error = sfs_record_find(fs, &new_dir, name, length, &b);
	if (error && error != -ENOENT)
		return error;
	bool replace = !error;
	bool directory = a.type == VNODE_DIRECTORY;
	if (replace) {
		if (a.number == b.number)
			return 0;
		if (directory != (b.type == VNODE_DIRECTORY))
			return directory ? -ENOTDIR : -EISDIR;
		if (!fs->inode_vnodes[b.number])
			return -EIO;
		error = sfs_read_inode(fs, b.number, &victim);
		if (!error && directory)
			error = check_empty_directory(fs, &victim);
		if (error)
			return error;
	}
	error = sfs_read_inode(fs, a.number, &moved);
	if (!error && directory && src != dst)
		error = move_parent(fs, a.number, &moved, dst->inode_number);
	if (!error)
		error = sfs_read_block(fs, a.physical, block);
	if (error)
		return error;
	memset(block + a.offset, 0, a.length);
	put_le16(block + a.offset + 4, a.length);
	error = sfs_write_block(fs, a.physical, block);
	if (error)
		return error;
	if (replace) {
		// Read the staged version when both records share a block.
		error = sfs_read_block(fs, b.physical, block);
		if (!error) {
			write_dir_record(block + b.offset, a.number, b.length, name, length, a.type);
			error = sfs_write_block(fs, b.physical, block);
		}
		if (!error)
			error = drop_link(fs, b.number, &victim);
	} else {
		error = append_directory_entry(fs, dst->inode_number, &new_dir,
		    name, length, a.number, a.type);
	}
	if (error)
		return error;
	uint64_t now = sfs_now(fs);
	if (now) {
		moved.ctime = now;
		error = sfs_write_inode(fs, a.number, &moved);
		if (!error && src != dst) {
			old_dir.mtime = old_dir.ctime = now;
			error = sfs_write_inode(fs, src->inode_number, &old_dir);
		}
		if (error)
			return error;
	}
	if (replace) {
		struct sfs_node *held = fs->inode_vnodes[b.number];
		if (directory) {
			if (!vnode_get(to))
				return -EOVERFLOW;
			held->unlinked_parent = to;
		}
		sfs_sync_vnode(held, &victim);
		if (victim.flags)
			fs->inode_unlinked[b.number] = SFS_RECLAIM;
	}
	if (fs->inode_vnodes[a.number])
		sfs_sync_vnode(fs->inode_vnodes[a.number], &moved);
	if (src != dst) {
		if (directory)
			sfs_forget_index(fs, a.number);
		sfs_sync_vnode(src, &old_dir);
		directory_changed(src);
	}
	directory_changed(dst);
	return 0;
}

static int
initialize_directory(struct silliconfs *filesystem, uint32_t number,
	uint32_t parent_number, uint32_t mode, uint32_t uid, uint32_t gid,
	struct sfs_inode *inode)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint32_t physical;
	int error;

	memset(inode, 0, sizeof(*inode));
	error = sfs_allocate_block(filesystem, &physical);
	if (error != 0)
		return error;
	inode->mode = SFS_MODE_DIRECTORY | (mode & 07777U);
	inode->uid = uid;
	inode->gid = gid;
	inode->size = SILLICONFS_BLOCK_SIZE;
	inode->direct[0] = physical;
	sfs_touch(filesystem, inode, true);
	error = sfs_write_inode(filesystem, number, inode);
	if (error != 0)
		return error;
	memset(block, 0, sizeof(block));
	write_dir_record(block, number, 12, ".", 1, VNODE_DIRECTORY);
	write_dir_record(block + 12, parent_number, SILLICONFS_BLOCK_SIZE - 12,
	    "..", 2, VNODE_DIRECTORY);
	return sfs_write_block(filesystem, physical, block);
}

static int
create_entry(struct vnode *directory_node, const char *name, size_t name_length,
	enum vnode_type type, uint32_t mode, uint32_t uid, uint32_t gid,
	struct vnode **result, const char *target)
{
	struct sfs_node *parent_node = sfs_node_from_vnode(directory_node);
	struct silliconfs *filesystem = parent_node->filesystem;
	struct sfs_inode parent;
	struct sfs_inode child = { 0 };
	struct vnode *child_node = NULL;
	uint32_t child_number;
	uint8_t found_type;
	uint32_t found_number;
	int error;

	if (directory_node->type != VNODE_DIRECTORY)
		return -ENOTDIR;
	if (filesystem->inode_unlinked[parent_node->inode_number])
		return -ENOENT;
	if (name == NULL || name_length == 0 || name_length > VFS_NAME_MAX ||
	    result == NULL || (type != VNODE_REGULAR && type != VNODE_DIRECTORY &&
	    type != VNODE_SOCKET && !(type == VNODE_SYMLINK && target)) ||
	    sfs_name_is((const uint8_t *)name, (uint8_t)name_length, ".") ||
	    sfs_name_is((const uint8_t *)name, (uint8_t)name_length, ".."))
		return -EINVAL;
	memset(&child, 0, sizeof(child));
	for (size_t i = 0; i < name_length; i++) {
		if (name[i] == '/' || name[i] == '\0')
			return -EINVAL;
	}
	error = sfs_read_inode(filesystem, parent_node->inode_number, &parent);
	if (error != 0)
		return error;
	error = find_directory_entry(filesystem, &parent, name, name_length,
	    &found_number, &found_type);
	if (error == 0)
		return -EEXIST;
	if (error != -ENOENT)
		return error;
	error = sfs_allocate_inode(filesystem, &child_number);
	if (error != 0)
		return error;
	if (type == VNODE_DIRECTORY) {
		error = initialize_directory(filesystem, child_number,
		    parent_node->inode_number, mode, uid, gid, &child);
	} else {
		child = (struct sfs_inode){
			.mode = sfs_type_mode(type) | (mode & 07777U),
			.uid = uid,
			.gid = gid
		};
		if (target) {
			uint8_t block[SILLICONFS_BLOCK_SIZE] = { 0 };
			child.size = strlen(target);
			if (!child.size || child.size >= VFS_PATH_MAX) {
				error = child.size ? -ENAMETOOLONG : -ENOENT;
				goto rollback;
			}
			memcpy(block, target, child.size);
			error = sfs_allocate_block(filesystem, &child.direct[0]);
			if (!error)
				error = sfs_write_block(filesystem, child.direct[0], block);
			if (error)
				goto rollback;
		}
		sfs_touch(filesystem, &child, true);
		error = sfs_write_inode(filesystem, child_number, &child);
	}
	if (error != 0)
		goto rollback;
	error = sfs_make_node(filesystem, child_number, &child_node);
	if (error != 0)
		goto rollback;
	directory_changed(parent_node);
	error = append_directory_entry(filesystem, parent_node->inode_number,
	    &parent, name, name_length, child_number,
	    type);
	if (error != 0) {
		vnode_put(child_node);
		goto rollback;
	}
	*result = child_node;
	return 0;
rollback:
	for (unsigned int i = 0; i < SFS_DIRECT; i++) {
		if (child.direct[i] != 0)
			(void)sfs_free_block(filesystem, child.direct[i]);
	}
	if (child.indirect != 0)
		(void)sfs_free_block(filesystem, child.indirect);
	(void)sfs_free_inode(filesystem, child_number);
	return error;
}

int
sfs_readdir_cursor(struct vnode *vnode, uint64_t index, struct vfs_dirent *entry,
	struct vfs_dir_cursor *cursor)
{
	struct sfs_node *node = sfs_node_from_vnode(vnode);
	struct sfs_inode directory;
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint64_t current = 0, start = 0;
	int error;

	if (vnode->type != VNODE_DIRECTORY)
		return -ENOTDIR;
	if (entry == NULL)
		return -EINVAL;
	error = sfs_read_inode(node->filesystem, node->inode_number, &directory);
	if (error != 0)
		return error;
	// Remember the last returned record itself. getdents can retry it
	// when the record did not fit in the previous userspace buffer.
	uint64_t generation = node->dir_generation;
	if (cursor && cursor->generation == generation && cursor->index <= index) {
		current = cursor->index;
		start = cursor->offset;
	}
	for (uint64_t base = start - start % SILLICONFS_BLOCK_SIZE;
	    base < directory.size; base += SILLICONFS_BLOCK_SIZE) {
		uint32_t logical = (uint32_t)(base / SILLICONFS_BLOCK_SIZE);
		uint32_t physical;
		error = sfs_read_logical_block(node->filesystem, &directory, logical, block,
		    &physical);
		if (error != 0 || physical == 0)
			return -EIO;
		uint32_t offset = start > base ? (uint32_t)(start - base) : 0;
		while (offset < SILLICONFS_BLOCK_SIZE) {
			if (SILLICONFS_BLOCK_SIZE - offset < SFS_DIR_HEADER)
				return -EIO;
			const uint8_t *record = block + offset;
			uint16_t length = get_le16(record + 4);
			uint8_t name_length = record[6];

			if (length < SFS_DIR_HEADER ||
			    length > SILLICONFS_BLOCK_SIZE - offset ||
			    length % 4 != 0 ||
			    (name_length == 0 && get_le32(record) != 0) ||
			    (name_length != 0 && length <
			    ((SFS_DIR_HEADER + name_length + 3U) & ~3U)))
				return -EIO;
			if (get_le32(record) != 0 && current++ == index) {
				struct sfs_inode target;
				uint32_t number = get_le32(record);

				error = sfs_read_inode(node->filesystem, number, &target);
				if (error != 0)
					return error;
				memset(entry, 0, sizeof(*entry));
				entry->inode = number;
				entry->type = sfs_vnode_type(target.mode);
				memcpy(entry->name, record + SFS_DIR_HEADER, name_length);
				if (cursor)
					*cursor = (struct vfs_dir_cursor){
					    .index = index, .offset = base + offset,
					    .generation = generation };
				return 1;
			}
			offset += length;
		}
	}
	return 0;
}

int
sfs_readdir(struct vnode *vnode, uint64_t index, struct vfs_dirent *entry)
{
	return sfs_readdir_cursor(vnode, index, entry, NULL);
}

int
sfs_link(struct vnode *directory, const char *name, size_t length,
	struct vnode *source)
{
	struct sfs_node *parent = sfs_node_from_vnode(directory);
	struct silliconfs *fs = parent->filesystem;
	if (source->operations != directory->operations ||
	    sfs_node_from_vnode(source)->filesystem != fs)
		return -EXDEV;
	struct sfs_node *target = sfs_node_from_vnode(source);
	if (source->type != VNODE_REGULAR)
		return -EPERM;
	if (fs->inode_unlinked[parent->inode_number] ||
	    fs->inode_unlinked[target->inode_number])
		return -ENOENT;
	if (!length || length > VFS_NAME_MAX || directory->type != VNODE_DIRECTORY)
		return -EINVAL;
	for (size_t i = 0; i < length; i++)
		if (!name[i] || name[i] == '/')
			return -EINVAL;
	struct sfs_inode dir, inode;
	int error = sfs_read_inode(fs, parent->inode_number, &dir);
	if (error)
		return error;
	uint32_t existing;
	uint8_t type;
	error = find_directory_entry(fs, &dir, name, length, &existing, &type);
	if (error != -ENOENT)
		return error ? error : -EEXIST;
	error = sfs_read_inode(fs, target->inode_number, &inode);
	if (error)
		return error;
	if (inode.extra_links == UINT32_MAX - 1)
		return -EMLINK;
	inode.extra_links++;
	uint64_t now = sfs_now(fs);
	if (now)
		inode.ctime = now;
	error = sfs_write_inode(fs, target->inode_number, &inode);
	if (!error)
		error = append_directory_entry(fs, parent->inode_number, &dir,
		    name, length, target->inode_number, VNODE_REGULAR);
	if (!error) {
		directory_changed(parent);
		sfs_sync_vnode(target, &inode);
	}
	return error;
}

int
sfs_create(struct vnode *dir, const char *name, size_t length, enum vnode_type type,
	uint32_t mode, uint32_t uid, uint32_t gid, struct vnode **result)
{
	return create_entry(dir, name, length, type, mode, uid, gid, result, NULL);
}

int
sfs_symlink(struct vnode *dir, const char *name, size_t length,
	const char *target, uint32_t uid, uint32_t gid)
{
	struct vnode *child = NULL;
	int error = create_entry(dir, name, length, VNODE_SYMLINK, 0777, uid, gid,
	    &child, target);
	vnode_put(child);
	return error;
}
