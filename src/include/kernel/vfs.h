#ifndef KERNEL_VFS_H
#define KERNEL_VFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/fcntl.h"

#define VFS_PATH_MAX 256U
#define VFS_NAME_MAX 255U

#define VFS_ACCESS_EXEC 0x01U
#define VFS_ACCESS_WRITE 0x02U
#define VFS_ACCESS_READ 0x04U

struct fd_object;
struct vnode;

enum vnode_type {
	VNODE_REGULAR = 1,
	VNODE_DIRECTORY = 2,
	VNODE_DEVICE = 3,
	VNODE_SOCKET = 4,
	VNODE_SYMLINK = 5
};

struct vfs_dirent {
	uint64_t inode;
	uint32_t type;
	char name[VFS_NAME_MAX + 1];
};

// Per-open hint only. The caller's entry index remains authoritative.
struct vfs_dir_cursor {
	uint64_t index;
	uint64_t offset;
	uint64_t generation;
};

struct fd_metadata;
int vfs_stat_node(struct vnode *, struct fd_metadata *);

struct vnode_operations {
	int (*fallocate)(struct vnode *, uint32_t, uint64_t, uint64_t);
	int (*seek_region)(struct vnode *, uint64_t, bool data, uint64_t *result);
	int (*allocation)(struct vnode *, uint64_t *blocks, uint32_t *blksize);
	// optional per open device session; called after permission checks
	int (*open_device)(struct vnode *, uint32_t flags, struct fd_object **);
	int (*can_unmount)(struct vnode *root);
	int (*sync)(struct vnode *node);
	// Periodic writeback skips clean mounts and redundant device flushes.
	void (*writeback)(struct vnode *root);
	// device nodes opt into byte offset seeking explicitly
	bool seekable;
	int (*ioctl)(struct vnode *node, uint64_t request, void *argument);
	int (*lookup)(struct vnode *directory, const char *name, size_t name_length,
	    struct vnode **result);
	int (*create)(struct vnode *directory, const char *name,
	    size_t name_length, enum vnode_type type, uint32_t mode,
	    uint32_t uid, uint32_t gid,
	    struct vnode **result);
	int (*remove)(struct vnode *directory, const char *name,
	    size_t name_length, bool directory_entry);
	// Both parents and any replacement are held by the caller.
	int (*move)(struct vnode *, const char *, struct vnode *, const char *);
	// atomic namespace replacement of regular files in this directory
	int (*rename_file)(struct vnode *directory, const char *old_name,
	    size_t old_length, const char *new_name, size_t new_length);
	int (*read)(struct vnode *node, uint64_t offset, void *buffer,
	    size_t length, size_t *read_length);
	int (*write)(struct vnode *node, uint64_t offset, const void *buffer,
	    size_t length, size_t *write_length);
	int (*truncate)(struct vnode *node, uint64_t size);
	int (*readdir)(struct vnode *directory, uint64_t index,
	    struct vfs_dirent *entry);
	void (*destroy)(struct vnode *node);
	int (*chmod)(struct vnode *node, uint32_t mode);
	int (*chown)(struct vnode *node, uint32_t uid, uint32_t gid);
	int (*readlink)(struct vnode *, char target[VFS_PATH_MAX]);
	int (*symlink)(struct vnode *, const char *, size_t, const char *,
	    uint32_t, uint32_t);
	int (*link)(struct vnode *, const char *, size_t, struct vnode *);
	int (*readdir_cursor)(struct vnode *, uint64_t, struct vfs_dirent *,
	    struct vfs_dir_cursor *);
};

struct vnode {
	const struct vnode_operations *operations;
	enum vnode_type type;
	uint32_t mode;
	uint32_t uid;
	uint32_t gid;
	uint64_t size;
	uint64_t inode;
	uint32_t references;
	uint32_t advisory_locks;
	void *private_data;
	uint64_t atime, mtime, ctime, birthtime;
	uint32_t nlink;
};

bool vfs_init(void);
bool vnode_get(struct vnode *node);
void vnode_put(struct vnode *node);
uint64_t vfs_allocate_inode(void);
int vfs_mount(const char *path, struct vnode *root);
int vfs_sync_all(void);
void vfs_writeback_all(void);
void vfs_writeback_start(void);
void vfs_writeback_poll(void);
int vfs_unmount_check(const char *path);
int vfs_unmount(const char *path);
int vfs_replace_root(struct vnode *root);
int vfs_lookup(const char *path, struct vnode **result);
int vfs_link_as(struct vnode *, const char *, struct vnode *, const char *, uint32_t, uint32_t);
int vfs_walk_as(struct vnode *, const char *, uint32_t, uint32_t, bool, struct vnode **);
int vfs_realpath_as(const char *, uint32_t, uint32_t, char *);
int vfs_lookup_as(const char *path, uint32_t uid, uint32_t gid,
	struct vnode **result);
int vfs_resolve_path(const char *base_path, const char *path,
	char *output, size_t capacity);
int vfs_resolve_path_as(const char *base_path, const char *path,
	char *output, size_t capacity, uint32_t uid, uint32_t gid);
int vfs_lookup_at_as(const char *base_path, const char *path,
	uint32_t uid, uint32_t gid, struct vnode **result);
int vfs_lookup_from_as(struct vnode *directory, const char *path,
	uint32_t uid, uint32_t gid, struct vnode **result);
int vfs_create_path(const char *path, enum vnode_type type, uint32_t mode,
	struct vnode **result);
int vfs_create_path_as(const char *path, enum vnode_type type, uint32_t mode,
	uint32_t uid, uint32_t gid, struct vnode **result);
int vfs_remove_path_as(const char *path, bool directory, uint32_t uid,
	uint32_t gid);
// check before canonicalization, which erases the final '.' or '..'
int vfs_rename_file_as(const char *old_path, const char *new_path,
 uint32_t uid, uint32_t gid);
bool vfs_path_has_dot_basename(const char *path);
int vfs_fallocate(struct fd_object *, uint64_t, uint64_t, uint64_t);
int vfs_maintenance(struct fd_object *, uint64_t);
int vfs_ftruncate(struct fd_object *, uint64_t size);
int vfs_open(const char *path, uint32_t flags, uint32_t mode,
	struct fd_object **result);
int vfs_open_from_as(struct vnode *directory, const char *path, uint32_t flags,
 uint32_t mode, uint32_t uid, uint32_t gid, struct fd_object **result);
int vfs_open_as(const char *path, uint32_t flags, uint32_t mode,
	uint32_t uid, uint32_t gid, struct fd_object **result);
bool vfs_access(const struct vnode *node, uint32_t uid, uint32_t gid,
	unsigned int requested);
int vfs_chmod_as(const char *path, uint32_t mode, uint32_t uid,
	uint32_t gid);
int vfs_chmod_node_as(struct vnode *node, uint32_t mode, uint32_t uid,
	uint32_t gid);
int vfs_chown_as(const char *path, uint32_t owner, uint32_t group,
	uint32_t euid, uint32_t egid);
struct vnode *ramfs_create_root(void);
int initramfs_mount(const void *archive, size_t archive_size,
	struct vnode **root);

#endif
