#include <stdint.h>
#include <string.h>

#include "kernel/errno.h"
#include "abi/ioctl.h"
#include "kernel/fd.h"
#include "kernel/heap.h"
#include "kernel/vfs.h"

#define VFS_SEEK_SET 0
#define VFS_SEEK_CUR 1
#define VFS_SEEK_END 2
#define VFS_SEEK_DATA 3
#define VFS_SEEK_HOLE 4

struct vfs_mount {
	char path[VFS_PATH_MAX];
	size_t path_length;
	struct vnode *root;
	// NULL for mounts directly below the replaceable namespace root
	struct vnode *parent;
	struct vfs_mount *next;
};

struct vfs_file_context {
	struct vnode *node;
	uint32_t flags;
	uint32_t lock;
	struct spinlock lock_guard;
	struct vfs_dir_cursor dir_cursor;
};

static struct vfs_mount *mounts;
static uint64_t next_inode = 1;
static bool initialized;

static bool
path_has_prefix(const char *path, const char *prefix, size_t length)
{
	size_t i;

	for (i = 0; i < length; i++) {
		if (path[i] == '\0' || path[i] != prefix[i])
			return false;
	}
	return true;
}

// A mutation resolves the parent but preserves its final directory entry.
static int walk(struct vnode *, const char *, uint32_t, uint32_t, bool,
	struct vnode **, char *, bool, struct vnode **, char *);

static int
canonicalize_path(const char *path, char output[VFS_PATH_MAX],
	uint32_t uid, uint32_t gid)
{
	if (!path || *path != '/')
		return -EINVAL;
	if (!strcmp(path, "/")) {
		memcpy(output, "/", 2);
		return 0;
	}
	return walk(NULL, path, uid, gid, false, NULL, output, true, NULL, NULL);
}

static bool
strip_final_slash(char *path)
{
	size_t length = strlen(path);
	if (length <= 1 || path[length - 1] != '/')
		return false;
	path[length - 1] = '\0';
	return true;
}

int
vfs_resolve_path(const char *base_path, const char *path, char *output,
	size_t capacity)
{
	return vfs_resolve_path_as(base_path, path, output, capacity, 0, 0);
}

int
vfs_resolve_path_as(const char *base_path, const char *path, char *output,
	size_t capacity, uint32_t uid, uint32_t gid)
{
	char combined[VFS_PATH_MAX];
	char canonical[VFS_PATH_MAX];
	size_t base_length;
	size_t path_length;
	int error;

	if (path == NULL || output == NULL || capacity == 0)
		return -EINVAL;
	if (path[0] == '\0')
		return -ENOENT;
	if (path[0] == '/')
		error = canonicalize_path(path, canonical, uid, gid);
	else {
		if (base_path == NULL || base_path[0] != '/')
			return -EINVAL;
		base_length = strlen(base_path);
		path_length = strlen(path);
		if (base_length + (base_length > 1U ? 1U : 0U) + path_length >=
		    sizeof(combined))
			return -ENAMETOOLONG;
		memcpy(combined, base_path, base_length);
		if (base_length > 1U)
			combined[base_length++] = '/';
		memcpy(combined + base_length, path, path_length + 1U);
		error = canonicalize_path(combined, canonical, uid, gid);
	}
	if (error != 0)
		return error;
	base_length = strlen(canonical) + 1U;
	if (base_length > capacity)
		return -ENAMETOOLONG;
	memcpy(output, canonical, base_length);
	return 0;
}

bool
vfs_init(void)
{
	if (initialized)
		return false;
	mounts = NULL;
	next_inode = 1;
	initialized = true;
	return true;
}

bool
vnode_get(struct vnode *node)
{
	if (node == NULL || node->references == 0 ||
	    node->references == UINT32_MAX)
		return false;
	node->references++;
	return true;
}

void
vnode_put(struct vnode *node)
{
	if (node == NULL || node->references == 0)
		return;
	node->references--;
	if (node->references != 0)
		return;
	if (node->operations->destroy != NULL)
		node->operations->destroy(node);
}

static struct vfs_mount *
find_mount(const char *path)
{
	struct vfs_mount *mount;
	struct vfs_mount *best = NULL;

	for (mount = mounts; mount != NULL; mount = mount->next) {
		if (mount->path_length > (best == NULL ? 0 : best->path_length) &&
		    path_has_prefix(path, mount->path, mount->path_length) &&
		    (mount->path_length == 1 || path[mount->path_length] == '\0' ||
		    path[mount->path_length] == '/'))
			best = mount;
	}
	return best;
}

uint64_t
vfs_allocate_inode(void)
{
	if (next_inode == UINT64_MAX)
		return 0;
	return next_inode++;
}

int
vfs_mount(const char *path, struct vnode *root)
{
	struct vfs_mount *mount;
	struct vfs_mount *existing;
	struct vnode *mountpoint = NULL;
	char canonical[VFS_PATH_MAX];
	int error;

	if (!initialized || root == NULL || root->type != VNODE_DIRECTORY)
		return -EINVAL;
	error = canonicalize_path(path, canonical, 0, 0);
	if (error != 0)
		return error;
	(void)strip_final_slash(canonical);
	for (existing = mounts; existing != NULL; existing = existing->next) {
		if (existing->path_length > strlen(canonical) &&
		    path_has_prefix(
			existing->path, canonical, strlen(canonical)) &&
		    existing->path[strlen(canonical)] == '/')
			return -EBUSY;
		if (existing->path_length == strlen(canonical) &&
		    memcmp(existing->path, canonical, existing->path_length) == 0)
			return -EBUSY;
	}
	if (strcmp(canonical, "/") != 0) {
		if (find_mount("/") == NULL)
			return -EINVAL;
		error = vfs_lookup(canonical, &mountpoint);
		if (error != 0)
			return error;
		if (mountpoint->type != VNODE_DIRECTORY) {
			vnode_put(mountpoint);
			return -ENOTDIR;
		}
	}
	mount = kheap_alloc(sizeof(*mount));
	if (mount == NULL) {
		vnode_put(mountpoint);
		return -ENOMEM;
	}
	if (!vnode_get(root)) {
		(void)kheap_free(mount);
		vnode_put(mountpoint);
		return -EINVAL;
	}
	memcpy(mount->path, canonical, strlen(canonical) + 1);
	mount->path_length = strlen(canonical);
	mount->root = root;
	mount->parent = NULL;
	char *slash = strrchr(canonical, '/');
	if (slash != canonical) {
		*slash = '\0';
		error = vfs_lookup(canonical, &mount->parent);
		if (error != 0) {
			vnode_put(root);
			vnode_put(mountpoint);
			(void)kheap_free(mount);
			return error;
		}
	}
	mount->next = mounts;
	mounts = mount;
	vnode_put(mountpoint);
	return 0;
}

void
vfs_writeback_all(void)
{
	for (struct vfs_mount *m = mounts; m; m = m->next) {
		if (m->root->operations->writeback)
			m->root->operations->writeback(m->root);
	}
}

int
vfs_sync_all(void)
{
	int result = 0;
	for (struct vfs_mount *m = mounts; m; m = m->next) {
		if (!m->root->operations->sync)
			continue;
		int error = m->root->operations->sync(m->root);
		if (error && error != -EOPNOTSUPP && !result)
			result = error;
	}
	return result;
}

int
vfs_unmount_check(const char *path)
{
	char canonical[VFS_PATH_MAX];
	int error = canonicalize_path(path, canonical, 0, 0);
	if (error)
		return error;
	(void)strip_final_slash(canonical);
	if (strcmp(canonical, "/") == 0)
		return -EBUSY;
	size_t length = strlen(canonical);
	struct vfs_mount *target = NULL;
	for (struct vfs_mount *m = mounts; m; m = m->next) {
		if (strcmp(m->path, canonical) == 0)
			target = m;
		else if (m->path_length > length &&
		    path_has_prefix(m->path, canonical, length) &&
		    m->path[length] == '/')
			return -EBUSY;
	}
	if (!target)
		return -ENOENT;
	if (!target->root->operations->can_unmount)
		return -EOPNOTSUPP;
	return target->root->operations->can_unmount(target->root);
}

int
vfs_unmount(const char *path)
{
	int error = vfs_unmount_check(path);
	if (error)
		return error;
	char canonical[VFS_PATH_MAX];
	error = canonicalize_path(path, canonical, 0, 0);
	if (error)
		return error;
	(void)strip_final_slash(canonical);
	struct vfs_mount **link = &mounts;
	while (*link && strcmp((*link)->path, canonical))
		link = &(*link)->next;
	if (!*link)
		return -ENOENT;
	struct vfs_mount *mount = *link;
	*link = mount->next;
	vnode_put(mount->root);
	vnode_put(mount->parent);
	(void)kheap_free(mount);
	return 0;
}

int
vfs_replace_root(struct vnode *root)
{
	struct vfs_mount *mount;
	struct vnode *old;

	if (!initialized || root == NULL || root->type != VNODE_DIRECTORY)
		return -EINVAL;
	for (mount = mounts; mount != NULL; mount = mount->next)
		if (mount->path_length == 1 && mount->path[0] == '/')
			break;
	if (mount == NULL || !vnode_get(root))
		return -EINVAL;
	old = mount->root;
	mount->root = root;
	vnode_put(old);
	return 0;
}

int
vfs_lookup_as(const char *path, uint32_t uid, uint32_t gid,
	struct vnode **result)
{
	if (!path || *path != '/' || !result)
		return -EINVAL;
	return vfs_walk_as(NULL, path, uid, gid, true, result);
}

int
vfs_lookup(const char *path, struct vnode **result)
{
	return vfs_lookup_as(path, 0, 0, result);
}

int
vfs_lookup_at_as(const char *base_path, const char *path,
	uint32_t uid, uint32_t gid, struct vnode **result)
{
	char base[VFS_PATH_MAX];
	char combined[VFS_PATH_MAX];
	char canonical[VFS_PATH_MAX];
	size_t base_length;
	size_t path_length;
	int error;

	if (path == NULL || result == NULL)
		return -EINVAL;
	if (path[0] == '/')
		return vfs_lookup_as(path, uid, gid, result);
	if (path[0] == '\0')
		return -ENOENT;
	if (base_path == NULL)
		return -EINVAL;
	error = canonicalize_path(base_path, base, uid, gid);
	if (error != 0)
		return error;
	base_length = strlen(base);
	path_length = strlen(path);
	if (base_length + (base_length > 1U ? 1U : 0U) + path_length >=
	    sizeof(combined))
		return -ENAMETOOLONG;
	memcpy(combined, base, base_length);
	if (base_length > 1U)
		combined[base_length++] = '/';
	memcpy(combined + base_length, path, path_length + 1U);
	error = canonicalize_path(combined, canonical, uid, gid);
	if (error != 0)
		return error;
	return vfs_lookup_as(canonical, uid, gid, result);
}

// Iterative expansion keeps the kernel stack bounded even for cyclic links.
// Relative targets restart at the containing directory, absolute ones at /.
static int
walk(struct vnode *directory, const char *path, uint32_t uid, uint32_t gid,
	bool follow, struct vnode **result, char *physical, bool parent_only,
	struct vnode **missing_parent, char *missing_name)
{
	char pending[VFS_PATH_MAX], target[VFS_PATH_MAX];
	struct vfs_mount *root_mount = find_mount("/");
	size_t position = 0, used = 1;
	unsigned int links = 0;
	int error;

	if (result)
		*result = NULL;
	if (!initialized || !path || !root_mount)
		return -EINVAL;
	if (!*path)
		return -ENOENT;
	if (strlen(path) >= sizeof(pending))
		return -ENAMETOOLONG;
	memcpy(pending, path, strlen(path) + 1);
	struct vnode *current = *path == '/' ? root_mount->root : directory;
	if (!current || current->type != VNODE_DIRECTORY)
		return -ENOTDIR;
	if (!vnode_get(current))
		return -EOVERFLOW;
	if (physical)
		physical[0] = '/';
	for (;;) {
		while (pending[position] == '/')
			position++;
		if (!pending[position])
			break;
		size_t begin = position;
		while (pending[position] && pending[position] != '/')
			position++;
		size_t length = position - begin;
		struct vnode *next = NULL;
		bool dot = length == 1 && pending[begin] == '.';
		bool up = length == 2 && pending[begin] == '.' && pending[begin + 1] == '.';
		size_t tail = position;
		while (pending[tail] == '/')
			tail++;
		bool preserve = parent_only && !pending[tail] && !dot && !up;
		if (preserve) {
			if (current->type != VNODE_DIRECTORY) {
				error = -ENOTDIR;
				goto fail;
			}
			goto append;
		}
		if (current->type != VNODE_DIRECTORY) {
			error = -ENOTDIR;
			goto fail;
		}
		if (!vfs_access(current, uid, gid, VFS_ACCESS_EXEC)) {
			error = -EACCES;
			goto fail;
		}
		if (length == 1 && pending[begin] == '.') {
			if (!vnode_get(current)) {
				error = -EOVERFLOW;
				goto fail;
			}
			next = current;
		} else {
			bool parent = length == 2 && pending[begin] == '.' &&
			    pending[begin + 1] == '.';
			for (struct vfs_mount *mount = mounts; mount != NULL;
			    mount = mount->next) {
				struct vnode *target = NULL;
				struct vnode *mount_parent = mount->parent == NULL ?
				    root_mount->root : mount->parent;
				const char *name = strrchr(mount->path, '/') + 1;
				if (parent && current == mount->root)
					target = mount->path_length == 1 ? current : mount_parent;
				else if (!parent && mount->path_length > 1 &&
				    current == mount_parent && strlen(name) == length &&
				    memcmp(name, pending + begin, length) == 0)
					target = mount->root;
				if (target == NULL)
					continue;
				if (!vnode_get(target)) {
					error = -EOVERFLOW;
					goto fail;
				}
				next = target;
				break;
			}
			if (next == NULL) {
				if (current->operations->lookup == NULL) {
					error = -ENOTDIR;
					goto fail;
				}
				error = current->operations->lookup(current, pending + begin,
				    length, &next);
				if (error == -ENOENT && missing_parent && !pending[position] &&
				    !dot && !up) {
					*missing_parent = current;
					memcpy(missing_name, pending + begin, length + 1);
					return -ENOENT;
				}
				if (error != 0)
					goto fail;
				if (next == NULL) {
					error = -EIO;
					goto fail;
				}
			}
		}
		if (next->type == VNODE_SYMLINK && (follow || pending[position])) {
			error = ++links > 40 ? -ELOOP : !next->operations->readlink ?
			    -EIO : next->operations->readlink(next, target);
			vnode_put(next);
			if (error)
				goto fail;
			size_t n = strlen(target), rest = strlen(pending + position);
			if (!n || n + rest >= sizeof(pending)) {
				error = n ? -ENAMETOOLONG : -ENOENT;
				goto fail;
			}
			memmove(pending + n, pending + position, rest + 1);
			memcpy(pending, target, n);
			position = 0;
			if (pending[0] == '/') {
				if (!vnode_get(root_mount->root)) {
					error = -EOVERFLOW;
					goto fail;
				}
				vnode_put(current);
				current = root_mount->root;
				used = 1;
			}
			continue;
		}
		vnode_put(current);
		current = next;
append:
		if (physical && up) {
			while (used > 1 && physical[used - 1] != '/')
				used--;
			if (used > 1)
				used--;
		} else if (physical && !dot) {
			if (used + (used > 1) + length >= VFS_PATH_MAX) {
				error = -ENAMETOOLONG;
				goto fail;
			}
			if (used > 1)
				physical[used++] = '/';
			memcpy(physical + used, pending + begin, length);
			used += length;
		}
	}
	if (pending[position - 1] == '/') {
		if (current->type != VNODE_DIRECTORY) {
			error = -ENOTDIR;
			goto fail;
		}
		if (physical && used > 1) {
			if (used + 1 >= VFS_PATH_MAX) {
				error = -ENAMETOOLONG;
				goto fail;
			}
			physical[used++] = '/';
		}
	}
	if (physical)
		physical[used] = 0;
	if (result)
		*result = current;
	else
		vnode_put(current);
	return 0;
fail:
	vnode_put(current);
	return error;
}

int
vfs_walk_as(struct vnode *directory, const char *path, uint32_t uid, uint32_t gid,
	bool follow, struct vnode **result)
{
	if (!result)
		return -EINVAL;
	return walk(directory, path, uid, gid, follow, result, NULL, false, NULL, NULL);
}

int
vfs_lookup_from_as(struct vnode *directory, const char *path,
	uint32_t uid, uint32_t gid, struct vnode **result)
{
	return vfs_walk_as(directory, path, uid, gid, true, result);
}

int
vfs_realpath_as(const char *path, uint32_t uid, uint32_t gid, char *output)
{
	return walk(NULL, path, uid, gid, true, NULL, output, false, NULL, NULL);
}

int
vfs_create_path_as(const char *path, enum vnode_type type, uint32_t mode,
	uint32_t uid, uint32_t gid, struct vnode **result)
{
	char canonical[VFS_PATH_MAX];
	char parent_path[VFS_PATH_MAX];
	struct vnode *parent;
	bool parent_is_directory;
	const char *name;
	char *slash;
	uint32_t caller_gid = gid;
	int error;

	if (!initialized || result == NULL ||
	    (type != VNODE_REGULAR && type != VNODE_DIRECTORY &&
	    type != VNODE_SOCKET))
		return -EINVAL;
	*result = NULL;
	error = canonicalize_path(path, canonical, uid, gid);
	if (error != 0)
		return error;
	if (strip_final_slash(canonical) && type != VNODE_DIRECTORY)
		return -ENOTDIR;
	if (strcmp(canonical, "/") == 0)
		return -EEXIST;
	slash = strrchr(canonical, '/');
	name = slash + 1;
	if (slash == canonical) {
		parent_path[0] = '/';
		parent_path[1] = '\0';
	} else {
		size_t parent_length = (size_t)(slash - canonical);
		memcpy(parent_path, canonical, parent_length);
		parent_path[parent_length] = '\0';
	}
	error = vfs_lookup_as(parent_path, uid, gid, &parent);
	if (error != 0)
		return error;
	if (parent->type != VNODE_DIRECTORY || parent->operations->create == NULL) {
		parent_is_directory = parent->type == VNODE_DIRECTORY;
		vnode_put(parent);
		return parent_is_directory ? -EROFS : -ENOTDIR;
	}
	if (!vfs_access(parent, uid, gid,
	    VFS_ACCESS_WRITE | VFS_ACCESS_EXEC)) {
		vnode_put(parent);
		return -EACCES;
	}
	if ((parent->mode & 02000U) != 0) {
		gid = parent->gid;
		if (type == VNODE_DIRECTORY)
			mode |= 02000U;
	}
	// inheriting a directory's group does not grant the caller the right
	// to create a setgid executable for that group
	if (uid != 0 && type == VNODE_REGULAR && gid != caller_gid)
		mode &= ~02000U;
	error = parent->operations->create(parent, name, strlen(name), type, mode,
	    uid, gid, result);
	vnode_put(parent);
	return error;
}

int
vfs_create_path(const char *path, enum vnode_type type, uint32_t mode,
	struct vnode **result)
{
	return vfs_create_path_as(path, type, mode, 0, 0, result);
}

bool
vfs_path_has_dot_basename(const char *path)
{
	size_t end, begin;
	if (path == NULL)
		return false;
	end = strlen(path);
	while (end > 0 && path[end - 1] == '/')
		end--;
	begin = end;
	while (begin > 0 && path[begin - 1] != '/')
		begin--;
	return (end - begin == 1 && path[begin] == '.') ||
	    (end - begin == 2 && path[begin] == '.' && path[begin + 1] == '.');
}

int
vfs_remove_path_as(const char *path, bool directory, uint32_t uid,
	uint32_t gid)
{
	char canonical[VFS_PATH_MAX], parent_path[VFS_PATH_MAX];
	struct vnode *parent = NULL;
	struct vfs_mount *mount;
	char *slash;
	const char *name;
	int error;
	if (!initialized || path == NULL)
		return -EINVAL;
	if (vfs_path_has_dot_basename(path))
		return directory ? -EINVAL : -EISDIR;
	error = canonicalize_path(path, canonical, uid, gid);
	if (error != 0) return error;
	if (strcmp(canonical, "/") == 0) return -EBUSY;
	if (canonical[strlen(canonical) - 1] == '/') {
		struct vnode *target = NULL;
		(void)strip_final_slash(canonical);
		error = vfs_walk_as(NULL, canonical, uid, gid, false, &target);
		if (error != 0)
			return error;
		if (target->type != VNODE_DIRECTORY)
			error = -ENOTDIR;
		vnode_put(target);
		if (error != 0)
			return error;
	}
	for (mount = mounts; mount != NULL; mount = mount->next)
		if (strcmp(mount->path, canonical) == 0) return -EBUSY;
	slash = strrchr(canonical, '/');
	name = slash + 1;
	if (slash == canonical) {
		parent_path[0] = '/'; parent_path[1] = '\0';
	} else {
		size_t n = (size_t)(slash - canonical);
		memcpy(parent_path, canonical, n); parent_path[n] = '\0';
	}
	error = vfs_lookup_as(parent_path, uid, gid, &parent);
	if (error != 0) return error;
	if (parent->type != VNODE_DIRECTORY || parent->operations->remove == NULL)
		error = parent->type == VNODE_DIRECTORY ? -EROFS : -ENOTDIR;
	else if (!vfs_access(parent, uid, gid,
	    VFS_ACCESS_WRITE | VFS_ACCESS_EXEC))
		error = -EACCES;
	else {
		// a writable sticky directory still protects other users' entries
		if ((parent->mode & 01000U) != 0 && uid != 0 &&
		    uid != parent->uid) {
			struct vnode *target = NULL;
			if (parent->operations->lookup == NULL)
				error = -EIO;
			else
				error = parent->operations->lookup(parent, name,
				    strlen(name), &target);
			if (error == 0)
				error = target == NULL ? -EIO :
				    uid == target->uid ? 0 : -EPERM;
			vnode_put(target);
		}
		if (error == 0)
			error = parent->operations->remove(parent, name,
			    strlen(name), directory);
	}
	vnode_put(parent);
	return error;
}

// namespace mutations and regular file syscalls are BSP owned. the backend
// commits directory records together; open descriptions retain their inodes
static bool
contains_mount(const char *path)
{
	size_t len = strlen(path);
	for (struct vfs_mount *m = mounts; m; m = m->next)
		if (path_has_prefix(m->path, path, len) &&
		    (!m->path[len] || m->path[len] == '/'))
			return true;
	return false;
}

static int
rename_parent(char *path, uint32_t uid, uint32_t gid, struct vnode **parent)
{
	char *slash = strrchr(path, '/');
	*slash = 0;
	int error = vfs_lookup_as(slash == path ? "/" : path, uid, gid, parent);
	*slash = '/';
	if (!error && !vfs_access(*parent, uid, gid, VFS_ACCESS_WRITE | VFS_ACCESS_EXEC))
		return -EACCES;
	return error;
}

static bool
sticky_denied(struct vnode *dir, struct vnode *entry, uint32_t uid)
{
	return entry && (dir->mode & 01000U) && uid && uid != dir->uid && uid != entry->uid;
}

int
vfs_rename_file_as(const char *old_path, const char *new_path,
    uint32_t uid, uint32_t gid)
{
	char old[VFS_PATH_MAX], new[VFS_PATH_MAX];
	struct vnode *source = NULL, *target = NULL, *from = NULL, *to = NULL;
	if (!initialized || !old_path || !new_path ||
	    vfs_path_has_dot_basename(old_path) || vfs_path_has_dot_basename(new_path))
		return -EINVAL;
	int error = canonicalize_path(old_path, old, uid, gid);
	if (!error)
		error = canonicalize_path(new_path, new, uid, gid);
	if (error)
		return error;
	bool old_slash = strip_final_slash(old), new_slash = strip_final_slash(new);
	if (contains_mount(old) || contains_mount(new))
		return -EBUSY;
	if (find_mount(old) != find_mount(new))
		return -EXDEV;
	error = vfs_walk_as(NULL, old, uid, gid, false, &source);
	if (error)
		return error;
	bool directory = source->type == VNODE_DIRECTORY;
	if (!directory && (old_slash || new_slash)) {
		error = -ENOTDIR;
		goto out;
	}
	if (!directory && source->type != VNODE_REGULAR && source->type != VNODE_SYMLINK) {
		error = -EOPNOTSUPP;
		goto out;
	}
	error = rename_parent(old, uid, gid, &from);
	if (!error)
		error = rename_parent(new, uid, gid, &to);
	if (error)
		goto out;
	error = vfs_walk_as(NULL, new, uid, gid, false, &target);
	if (error && error != -ENOENT)
		goto out;
	if (target && directory != (target->type == VNODE_DIRECTORY)) {
		error = directory ? -ENOTDIR : -EISDIR;
		goto out;
	}
	if (target && !directory && target->type != VNODE_REGULAR && target->type != VNODE_SYMLINK) {
		error = -EOPNOTSUPP;
		goto out;
	}
	if (sticky_denied(from, source, uid) || sticky_denied(to, target, uid)) {
		error = -EPERM;
		goto out;
	}
	if (directory && from != to && !vfs_access(source, uid, gid, VFS_ACCESS_WRITE)) {
		error = -EACCES;
		goto out;
	}
	const char *a = strrchr(old, '/') + 1, *b = strrchr(new, '/') + 1;
	if (from->operations->move)
		error = from->operations->move(from, a, to, b);
	else if (!from->operations->rename_file)
		error = -EROFS;
	else if (from != to || directory)
		error = -EOPNOTSUPP;
	else
		error = from->operations->rename_file(from, a, strlen(a), b, strlen(b));
out:
	vnode_put(target);
	vnode_put(source);
	vnode_put(from);
	vnode_put(to);
	return error;
}

bool
vfs_access(const struct vnode *node, uint32_t uid, uint32_t gid,
	unsigned int requested)
{
	unsigned int bits;
	if (node == NULL || (requested & ~(VFS_ACCESS_EXEC | VFS_ACCESS_WRITE |
	    VFS_ACCESS_READ)) != 0)
		return false;
	if (uid == 0) {
		if ((requested & VFS_ACCESS_EXEC) != 0 &&
		    node->type == VNODE_REGULAR && (node->mode & 0111U) == 0)
			return false;
		return true;
	}
	if (uid == node->uid)
		bits = (node->mode >> 6) & 7U;
	else if (gid == node->gid)
		bits = (node->mode >> 3) & 7U;
	else
		bits = node->mode & 7U;
	return ((requested & VFS_ACCESS_READ) == 0 || (bits & 4U) != 0) &&
	    ((requested & VFS_ACCESS_WRITE) == 0 || (bits & 2U) != 0) &&
	    ((requested & VFS_ACCESS_EXEC) == 0 || (bits & 1U) != 0);
}

int
vfs_chmod_node_as(struct vnode *node, uint32_t mode, uint32_t uid,
	uint32_t gid)
{
	int error;
	if (node == NULL)
		return -EINVAL;
	if (uid != 0 && uid != node->uid) {
		return -EACCES;
	}
	if (uid != 0 && (mode & 02000U) != 0 && gid != node->gid)
		return -EACCES;
	if (node->operations->chmod == NULL)
		return -EROFS;
	error = node->operations->chmod(node, mode & 07777U);
	return error;
}

int
vfs_chmod_as(const char *path, uint32_t mode, uint32_t uid, uint32_t gid)
{
	struct vnode *node;
	int error = vfs_lookup_as(path, uid, gid, &node);
	if (error != 0)
		return error;
	error = vfs_chmod_node_as(node, mode, uid, gid);
	vnode_put(node);
	return error;
}

int
vfs_chown_as(const char *path, uint32_t owner, uint32_t group,
	uint32_t euid, uint32_t egid)
{
	struct vnode *node;
	int error;
	(void)egid;
	if (euid != 0)
		return -EPERM;
	error = vfs_lookup_as(path, euid, 0, &node);
	if (error != 0)
		return error;
	if (node->operations->chown == NULL)
		error = -EROFS;
	else
		error = node->operations->chown(node,
		    owner == UINT32_MAX ? node->uid : owner,
		    group == UINT32_MAX ? node->gid : group);
	vnode_put(node);
	return error;
}

static int
file_read(void *context, uint64_t offset, void *buffer, size_t length,
	size_t *read_length)
{
	struct vfs_file_context *file = context;

	if ((file->flags & OS_O_ACCMODE) == OS_O_WRONLY)
		return -EBADF;
	if (file->node->type == VNODE_DIRECTORY)
		return -EISDIR;
	if (file->node->operations->read == NULL)
		return -EBADF;
	return file->node->operations->read(file->node, offset, buffer, length,
	    read_length);
}

static int
prepare_node_write(struct vnode *node, uint32_t uid)
{
	if (uid == 0 || node->type != VNODE_REGULAR || (node->mode & 06000U) == 0)
		return 0;
	if (node->operations->chmod == NULL)
		return -EROFS;
	// a writable descriptor permits data changes, not retaining the owner's
	// set ID authority on content supplied by another process
	return node->operations->chmod(node, node->mode & ~06000U);
}

static int
file_prepare_write(void *context, uint32_t uid)
{
	struct vfs_file_context *file = context;
	if ((file->flags & OS_O_ACCMODE) == OS_O_RDONLY)
		return -EBADF;
	if (file->node->operations->write == NULL)
		return -EROFS;
	return prepare_node_write(file->node, uid);
}

static int
file_write(void *context, uint64_t offset, const void *buffer, size_t length,
	size_t *write_length)
{
	struct vfs_file_context *file = context;

	if ((file->flags & OS_O_ACCMODE) == OS_O_RDONLY)
		return -EBADF;
	if (file->node->type == VNODE_DIRECTORY)
		return -EISDIR;
	if (file->node->operations->write == NULL)
		return -EROFS;
	return file->node->operations->write(file->node, offset, buffer, length,
	    write_length);
}

static int
file_readdir(void *context, uint64_t index, struct vfs_dirent *entry)
{
	struct vfs_file_context *file = context;

	if (file->node->type != VNODE_DIRECTORY)
		return -ENOTDIR;
	if ((file->flags & OS_O_ACCMODE) != OS_O_RDONLY)
		return -EBADF;
	if (file->node->operations->readdir_cursor)
		return file->node->operations->readdir_cursor(file->node, index,
		    entry, &file->dir_cursor);
	if (file->node->operations->readdir == NULL)
		return -EBADF;
	return file->node->operations->readdir(file->node, index, entry);
}

static int
file_seek(void *context, uint64_t current, int64_t offset, int whence,
	uint64_t *result)
{
	struct vfs_file_context *file = context;
	uint64_t base;
	uint64_t target;

	if (file->node->type == VNODE_DIRECTORY && whence == VFS_SEEK_SET &&
	    offset == 0) {
		*result = 0;
		return 0;
	}
	if (file->node->type != VNODE_REGULAR &&
	    !(file->node->type == VNODE_DEVICE && file->node->operations->seekable))
		return -ESPIPE;
	switch (whence) {
	case VFS_SEEK_DATA:
	case VFS_SEEK_HOLE:
		if (offset < 0 || file->node->type != VNODE_REGULAR)
			return -EINVAL;
		if (file->node->operations->seek_region)
			return file->node->operations->seek_region(file->node,
			    (uint64_t)offset, whence == VFS_SEEK_DATA, result);
		// A filesystem without a sparse map can treat all bytes as data.
		if ((uint64_t)offset >= file->node->size)
			return -ENXIO;
		*result = whence == VFS_SEEK_DATA ? (uint64_t)offset : file->node->size;
		return 0;
	case VFS_SEEK_SET:
		base = 0;
		break;
	case VFS_SEEK_CUR:
		base = current;
		break;
	case VFS_SEEK_END:
		base = file->node->size;
		break;
	default:
		return -EINVAL;
	}
	if (offset < 0) {
		uint64_t magnitude = (uint64_t)(-(offset + 1)) + 1U;
		if (magnitude > base)
			return -EINVAL;
		target = base - magnitude;
	} else {
		if ((uint64_t)offset > UINT64_MAX - base)
			return -EOVERFLOW;
		target = base + (uint64_t)offset;
	}
	if (target > INT64_MAX)
		return -EOVERFLOW;
	*result = target;
	return 0;
}

static int
file_stat(void *context, struct fd_metadata *metadata)
{
	struct vfs_file_context *file = context;
	struct vnode *node = file->node;

	if (node->type != VNODE_REGULAR && node->type != VNODE_DIRECTORY &&
	    node->type != VNODE_DEVICE)
		return -EINVAL;
	return vfs_stat_node(node, metadata);
}

int
vfs_stat_node(struct vnode *node, struct fd_metadata *metadata)
{
	*metadata = (struct fd_metadata){
		.nlink = node->nlink,
		.atime = node->atime,
		.mtime = node->mtime,
		.ctime = node->ctime,
		.birthtime = node->birthtime,
		.size = node->size,

		.inode = node->inode,
		.mode = node->mode,
		.type = (uint32_t)node->type,
		.uid = node->uid,
		.gid = node->gid
	};
	if (node->operations->allocation)
		return node->operations->allocation(node, &metadata->blocks, &metadata->blksize);
	return 0;
}

static int
file_chmod(void *context, uint32_t mode)
{
	struct vfs_file_context *file = context;
	return file->node->operations->chmod == NULL ? -EROFS :
	    file->node->operations->chmod(file->node, mode & 07777U);
}

static int
file_chown(void *context, uint32_t uid, uint32_t gid)
{
	struct vfs_file_context *file = context;
	struct vnode *node = file->node;
	return node->operations->chown == NULL ? -EROFS :
	    node->operations->chown(node, uid == UINT32_MAX ? node->uid : uid,
	    gid == UINT32_MAX ? node->gid : gid);
}

static int
file_lookup_at(void *context, const char *path, uint32_t uid, uint32_t gid,
	struct vnode **result)
{
	struct vfs_file_context *file = context;
	return vfs_lookup_from_as(file->node, path, uid, gid, result);
}

// a lock belongs to an open file description, so dup/fork share ownership.
// lock_guard serializes ownership transitions through a shared description;
// the vnode atomic accounts for contention between separate descriptions.
// final close has exclusive context ownership through the object refcount
#define VFS_LOCK_EXCLUSIVE (1U << 31)

static void
file_unlock(struct vfs_file_context *file)
{
	if (file->node == NULL || file->lock == 0)
		return;
	__atomic_fetch_sub(&file->node->advisory_locks,
	    file->lock == OS_LOCK_EX ? VFS_LOCK_EXCLUSIVE : 1U, __ATOMIC_RELEASE);
	file->lock = 0;
	fd_readiness_wake();
}

static int
file_flock_locked(struct vfs_file_context *file, uint32_t operation)
{
	uint32_t desired = operation & ~OS_LOCK_NB;

	if (file->node->type != VNODE_REGULAR && file->node->type != VNODE_DIRECTORY)
		return -EOPNOTSUPP;
	if (desired == file->lock)
		return 0;
	// conversion releases the old lock before trying to acquire the new one
	file_unlock(file);
	if (desired == OS_LOCK_UN)
		return 0;
	uint32_t observed = __atomic_load_n(&file->node->advisory_locks, __ATOMIC_ACQUIRE);
	for (;;) {
		if ((observed & VFS_LOCK_EXCLUSIVE) != 0 ||
		    (desired == OS_LOCK_EX && observed != 0))
			return -EAGAIN;
		uint32_t next = desired == OS_LOCK_EX ? VFS_LOCK_EXCLUSIVE : observed + 1U;
		if (next == VFS_LOCK_EXCLUSIVE && desired == OS_LOCK_SH)
			return -ENOLCK;
		if (__atomic_compare_exchange_n(&file->node->advisory_locks, &observed,
		    next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
			file->lock = desired;
			return 0;
		}
	}
}

static int
file_flock(void *context, uint32_t operation)
{
	struct vfs_file_context *file = context;
	uint64_t flags = spinlock_lock_irqsave(&file->lock_guard);
	int result = file_flock_locked(file, operation);
	spinlock_unlock_irqrestore(&file->lock_guard, flags);
	return result;
}

static void
file_close(void *context)
{
	struct vfs_file_context *file = context;

	file_unlock(file);
	vnode_put(file->node);
	(void)kheap_free(file);
}

static int
file_ioctl(void *context, uint64_t request, void *argument)
{
	struct vfs_file_context *file = context;
	if (request == OS_SFS_DEFRAG && (file->flags & OS_O_ACCMODE) == OS_O_RDONLY)
		return -EBADF;
	if (file->node->operations->ioctl == NULL)
		return -ENOTTY;
	return file->node->operations->ioctl(file->node, request, argument);
}

static int
file_sync(void *context)
{
	struct vfs_file_context *file = context;
	return file->node->operations->sync
	    ? file->node->operations->sync(file->node)
	    : -EOPNOTSUPP;
}

static const struct fd_operations vfs_file_operations = {.sync = file_sync,
    .flock = file_flock,
    .ioctl = file_ioctl,
    .read = file_read,
    .write = file_write,
    .prepare_write = file_prepare_write,
    .readdir = file_readdir,
    .seek = file_seek,
    .stat = file_stat,
    .chmod = file_chmod,
    .chown = file_chown,
    .lookup_at = file_lookup_at,
    .close = file_close};

int
vfs_maintenance(struct fd_object *object, uint64_t request)
{
	if (!object || object->operations != &vfs_file_operations)
		return -ENOTTY;
	struct vfs_file_context *file = object->context;
	if (file->node->type != VNODE_REGULAR && file->node->type != VNODE_DIRECTORY)
		return -ENOTTY;
	return file_ioctl(file, request, NULL);
}

int
vfs_fallocate(struct fd_object *object, uint64_t mode, uint64_t offset, uint64_t length)
{
	if (!object)
		return -EBADF;
	if (object->operations != &vfs_file_operations)
		return -EOPNOTSUPP;
	struct vfs_file_context *file = object->context;
	struct vnode *node = file->node;
	if ((file->flags & OS_O_ACCMODE) == OS_O_RDONLY)
		return -EBADF;
	if (!length || offset > INT64_MAX || length > INT64_MAX)
		return -EINVAL;
	if (length > INT64_MAX - offset)
		return -EOVERFLOW;
	if (mode & ~(uint64_t)(OS_FALLOC_FL_KEEP_SIZE | OS_FALLOC_FL_PUNCH_HOLE))
		return -EOPNOTSUPP;
	if (mode == OS_FALLOC_FL_PUNCH_HOLE)
		return -EINVAL;
	if ((mode & OS_FALLOC_FL_PUNCH_HOLE) && (object->status_flags & OS_O_APPEND))
		return -EPERM;
	if (node->type != VNODE_REGULAR || !node->operations->fallocate)
		return -EOPNOTSUPP;
	return node->operations->fallocate(node, mode, offset, length);
}

int
vfs_ftruncate(struct fd_object *object, uint64_t size)
{
	if (!object)
		return -EBADF;
	if (object->operations != &vfs_file_operations)
		return -EOPNOTSUPP;
	struct vfs_file_context *file = object->context;
	if ((file->flags & OS_O_ACCMODE) == OS_O_RDONLY)
		return -EBADF;
	if (file->node->type != VNODE_REGULAR || size > INT64_MAX)
		return -EINVAL;
	if (!file->node->operations->truncate)
		return -EROFS;
	return file->node->operations->truncate(file->node, size);
}

static int
open_from_as(struct vnode *directory, const char *path, uint32_t flags,
 uint32_t mode, uint32_t uid, uint32_t gid, struct fd_object **result)

{
	const uint32_t allowed = OS_O_ACCMODE | OS_O_CREAT | OS_O_EXCL | OS_O_TRUNC |
	    OS_O_DIRECTORY | OS_O_NOFOLLOW | OS_O_NONBLOCK | OS_O_APPEND | OS_O_CLOEXEC;
	struct vfs_file_context *context;
	struct vnode *node = NULL;
	struct fd_object *file;
	char missing[VFS_PATH_MAX];
	struct vnode *parent = NULL;
	bool created = false;
	int error;

	if (result == NULL || (flags & ~allowed) != 0 ||
	    (flags & OS_O_ACCMODE) == OS_O_ACCMODE ||
	    ((flags & (OS_O_CREAT | OS_O_DIRECTORY)) ==
	    (OS_O_CREAT | OS_O_DIRECTORY)) ||
	    ((flags & OS_O_TRUNC) != 0 &&
	    (flags & OS_O_ACCMODE) == OS_O_RDONLY))
		return -EINVAL;
	*result = NULL;
	// allocate the open file resources before any create/truncate side
	// effect. once attached, the context owns the lookup's vnode reference
	context = kheap_alloc(sizeof(*context));
	if (context == NULL)
		return -ENOMEM;
	context->node = NULL;
	context->flags = flags;
	context->dir_cursor = (struct vfs_dir_cursor){ 0 };
	context->lock = 0;
	context->lock_guard = (struct spinlock)SPINLOCK_INITIALIZER;
	file = fd_object_create(&vfs_file_operations, context);
	if (file == NULL) {
		(void)kheap_free(context);
		return -ENOMEM;
	}
	file->status_flags = flags & (OS_O_ACCMODE | OS_O_NONBLOCK | OS_O_APPEND);
	bool exclusive = (flags & (OS_O_CREAT | OS_O_EXCL)) == (OS_O_CREAT | OS_O_EXCL);
	error = walk(directory, path, uid, gid, !exclusive && !(flags & OS_O_NOFOLLOW),
	    &node, NULL, false, flags & OS_O_CREAT ? &parent : NULL, missing);
	if (!error && exclusive)
		error = -EEXIST;
	else if (!error && node->type == VNODE_SYMLINK)
		error = -ELOOP;
	if (parent) {
		uint32_t owner_gid = parent->mode & 02000U ? parent->gid : gid;
		if (uid && owner_gid != gid)
			mode &= ~02000U;
		if (!parent->operations->create)
			error = -EROFS;
		else if (!vfs_access(parent, uid, gid, VFS_ACCESS_WRITE | VFS_ACCESS_EXEC))
			error = -EACCES;
		else
			error = parent->operations->create(parent, missing, strlen(missing),
			    VNODE_REGULAR, mode, uid, owner_gid, &node);
		vnode_put(parent);
		created = !error;
	}
	context->node = node;
	if (error)
		goto fail;
	if (node->type == VNODE_SOCKET) {
		error = -ENXIO;
		goto fail;
	}
	if (node->type == VNODE_DIRECTORY &&
	    (flags & OS_O_ACCMODE) != OS_O_RDONLY) {
		error = -EISDIR;
		goto fail;
	}
	if ((flags & OS_O_DIRECTORY) != 0 && node->type != VNODE_DIRECTORY) {
		error = -ENOTDIR;
		goto fail;
	}
	{
		unsigned int requested = 0;
		if ((flags & OS_O_ACCMODE) == OS_O_RDONLY ||
		    (flags & OS_O_ACCMODE) == OS_O_RDWR)
			requested |= VFS_ACCESS_READ;
		if ((flags & OS_O_ACCMODE) == OS_O_WRONLY ||
		    (flags & OS_O_ACCMODE) == OS_O_RDWR)
			requested |= VFS_ACCESS_WRITE;
		// the parent directory check authorizes the descriptor of a new
		// file even when the creation mode itself grants no further access
		if (!created && !vfs_access(node, uid, gid, requested)) {
			error = -EACCES;
			goto fail;
		}
	}
	if ((flags & OS_O_ACCMODE) != OS_O_RDONLY &&
	    node->operations->write == NULL && node->operations->open_device == NULL) {
		error = -EROFS;
		goto fail;
	}
	if ((flags & OS_O_TRUNC) != 0) {
		if (node->type == VNODE_DIRECTORY || node->operations->truncate == NULL) {
			error = node->type == VNODE_DIRECTORY ? -EISDIR : -EROFS;
			goto fail;
		}
		error = prepare_node_write(node, uid);
		if (error == 0)
			error = node->operations->truncate(node, 0);
		if (error != 0)
			goto fail;
	}
    if (node->operations->open_device != NULL) {
        struct fd_object *device = NULL;
        error = node->operations->open_device(node, flags & ~OS_O_CLOEXEC, &device);
        if (error != 0) goto fail;
        if (device == NULL) { error = -ENOMEM; goto fail; }
        device->status_flags = flags & (OS_O_ACCMODE | OS_O_NONBLOCK | OS_O_APPEND);
        fd_object_put(file);
        *result = device;
        return 0;
    }
	*result = file;
	return 0;
fail:
	fd_object_put(file);
	return error;
}

int
vfs_open_as(const char *path, uint32_t flags, uint32_t mode,
 uint32_t uid, uint32_t gid, struct fd_object **result)
{
 return open_from_as(NULL,path,flags,mode,uid,gid,result);
}

int
vfs_open_from_as(struct vnode *directory, const char *path, uint32_t flags,
 uint32_t mode, uint32_t uid, uint32_t gid, struct fd_object **result)
{
 if (path && path[0]=='/') return vfs_open_as(path,flags,mode,uid,gid,result);
 return open_from_as(directory,path,flags,mode,uid,gid,result);
}

int
vfs_open(const char *path, uint32_t flags, uint32_t mode,
	struct fd_object **result)
{
	return vfs_open_as(path, flags, mode, 0, 0, result);
}

// Exactly one source is supplied: a regular vnode or a literal symlink target.
int
vfs_link_as(struct vnode *directory, const char *path, struct vnode *source,
	const char *target, uint32_t uid, uint32_t gid)
{
	struct vnode *parent = NULL, *existing = NULL;
	char name[VFS_PATH_MAX];
	if (!!source == !!target)
		return -EINVAL;
	if (source && (source->type != VNODE_REGULAR || (uid && source->uid != uid)))
		return -EPERM;
	if (target && !*target)
		return -ENOENT;
	int error = walk(directory, path, uid, gid, false, &existing, NULL, false,
	    &parent, name);
	if (!error) {
		vnode_put(existing);
		return -EEXIST;
	}
	if (!parent)
		return error;
	if (!vfs_access(parent, uid, gid, VFS_ACCESS_EXEC | VFS_ACCESS_WRITE))
		error = -EACCES;
	else if (source && source->operations != parent->operations)
		error = -EXDEV;
	else if (source && parent->operations->link)
		error = parent->operations->link(parent, name, strlen(name), source);
	else if (target && parent->operations->symlink)
		error = parent->operations->symlink(parent, name, strlen(name), target,
		    uid, parent->mode & 02000U ? parent->gid : gid);
	else
		error = -EOPNOTSUPP;
	vnode_put(parent);
	return error;
}
