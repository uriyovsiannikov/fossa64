#ifndef SFS_INTERNAL_H
#define SFS_INTERNAL_H

#include <stdint.h>
#include <string.h>

#include "kernel/errno.h"
#include "kernel/heap.h"
#include "kernel/log.h"
#include "kernel/silliconfs.h"
#include "kernel/spinlock.h"

#define SFS_DIRECT SILLICONFS_DIRECT_BLOCKS
#define SFS_INDIRECT_COUNT SILLICONFS_INDIRECT_BLOCKS
// double indirect blocks start after the direct and single indirect ranges
#define SFS_DOUBLE_START (SFS_DIRECT + SFS_INDIRECT_COUNT)
// version 2 added the double indirect block; version 1 images still mount
#define SFS_VERSION 3U
#define SFS_ROOT_INODE 1U
// Persist unlink intent until the last open vnode is released.
#define SFS_ORPHAN 0x0001U
// All directory references are gone. Bitmap clearing may be replayed.
#define SFS_REAPING 0x0002U
#define SFS_CLEAR_RECORD 3U
#define SFS_RECLAIM 1U
#define SFS_CANCEL_UNLINK 2U
#define SFS_MODE_TYPE 0170000U
#define SFS_MODE_REGULAR 0100000U
#define SFS_MODE_DIRECTORY 0040000U
#define SFS_MODE_SYMLINK 0120000U
#define SFS_MODE_SOCKET 0140000U
#define SFS_DIR_HEADER 8U

static inline uint16_t
sfs_type_mode(enum vnode_type type)
{
	return type == VNODE_SYMLINK ? SFS_MODE_SYMLINK :
	    type == VNODE_DIRECTORY ? SFS_MODE_DIRECTORY :
	    type == VNODE_SOCKET ? SFS_MODE_SOCKET : SFS_MODE_REGULAR;
}

static inline enum vnode_type
sfs_vnode_type(uint16_t mode)
{
	return (mode & SFS_MODE_TYPE) == SFS_MODE_SYMLINK ? VNODE_SYMLINK :
	    (mode & SFS_MODE_TYPE) == SFS_MODE_DIRECTORY ? VNODE_DIRECTORY :
	    (mode & SFS_MODE_TYPE) == SFS_MODE_SOCKET ? VNODE_SOCKET : VNODE_REGULAR;
}

#define SFS_CRC_ENTRIES 1023U
struct sfs_superblock {
	uint32_t checksum_start;
	uint32_t journal_start;
	uint32_t total_blocks;
	uint32_t data_end; // exclusive, excludes the optional backup superblock
	uint32_t inode_count;
	uint32_t block_bitmap_start;
	uint32_t block_bitmap_blocks;
	uint32_t inode_bitmap_start;
	uint32_t inode_bitmap_blocks;
	uint32_t inode_table_start;
	uint32_t inode_table_blocks;
	uint32_t data_start;
};

struct sfs_inode {
	uint16_t mode;
	uint16_t flags;
	uint32_t extra_links; // zero denotes one name on existing v3 images
	uint32_t uid;
	uint32_t gid;
	uint64_t size;
	uint64_t atime, mtime, ctime, birthtime;
	uint32_t direct[SFS_DIRECT];
	uint32_t indirect;
	uint32_t double_indirect;
	uint32_t extent_logical, extent_start, extent_count, extent_root;
};

static inline bool
sfs_in_extent(const struct sfs_inode *inode, uint32_t logical)
{
	return logical >= inode->extent_logical &&
	    logical - inode->extent_logical < inode->extent_count;
}

#define SFS_IO_BLOCKS 8U
#define SFS_INDEX_SLOTS 8U
struct silliconfs {
	struct sfs_index *indexes[SFS_INDEX_SLOTS];
	struct silliconfs_device device;
	struct sfs_superblock super;
	struct sfs_journal *journal;
	struct sfs_journal *batch;
	unsigned batch_operations;
	bool buffering;
	bool replay_pending;
	bool primary_bad, backup_bad;
	struct spinlock journal_lock;
	uint32_t next_block;
	uint32_t next_inode_bit;
	struct sfs_cache_set *cache;
	uint32_t cache_sets;
	void *io_storage;
	uint32_t references;
	struct sfs_node **inode_vnodes;
	uint8_t *inode_unlinked;
};

// Shared by sequential reads and journal writes under journal_lock.
static inline uint8_t *
sfs_io_buffer(struct silliconfs *fs)
{
	const uintptr_t mask = SILLICONFS_BLOCK_SIZE - 1;
	return (uint8_t *)(((uintptr_t)fs->io_storage + mask) & ~mask);
}

struct sfs_node {
	struct vnode vnode;
	struct silliconfs *filesystem;
	uint32_t inode_number;
	struct vnode *unlinked_parent;
	uint64_t dir_generation;
	bool buffered_writer;
	uint64_t next_read;
};

static inline uint16_t
get_le16(const uint8_t *bytes)
{
	return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static inline uint32_t
get_le32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	    ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static inline uint64_t
get_le64(const uint8_t *bytes)
{
	return (uint64_t)get_le32(bytes) | ((uint64_t)get_le32(bytes + 4) << 32);
}

static inline void
put_le16(uint8_t *bytes, uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

static inline void
put_le32(uint8_t *bytes, uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

static inline void
put_le64(uint8_t *bytes, uint64_t value)
{
	put_le32(bytes, (uint32_t)value);
	put_le32(bytes + 4, (uint32_t)(value >> 32));
}

static inline uint64_t
sfs_now(struct silliconfs *fs)
{
	return fs->journal && fs->device.now_ns ? fs->device.now_ns() : 0;
}

static inline void
sfs_touch(struct silliconfs *fs, struct sfs_inode *inode, bool created)
{
	uint64_t now = sfs_now(fs);
	if (!now)
		return;
	inode->ctime = inode->mtime = now;
	if (created)
		inode->atime = inode->birthtime = now;
}

// sfs_extent.c
typedef int (*sfs_visit_fn)(struct silliconfs *, uint32_t, uint32_t, void *);
int sfs_tree_write(struct silliconfs *, struct sfs_inode *, uint32_t, const uint8_t *);
int sfs_inline_punch(struct silliconfs *, struct sfs_inode *, uint32_t, uint32_t);
int sfs_tree_punch(struct silliconfs *, struct sfs_inode *, uint32_t, uint32_t);
int sfs_tree_trim(struct silliconfs *, struct sfs_inode *, uint64_t);
int sfs_tree_walk(struct silliconfs *, const struct sfs_inode *, sfs_visit_fn, void *);
int sfs_tree_find(struct silliconfs *, const struct sfs_inode *, uint32_t, uint32_t *, uint32_t *);

// sfs_seek.c
int sfs_seek_region(struct vnode *, uint64_t, bool, uint64_t *);

// sfs_disk.c
uint32_t sfs_crc32(const uint8_t *bytes, size_t length);
int sfs_barrier(struct silliconfs *fs);

// sfs_journal.c
void sfs_batch_init(struct silliconfs *fs);
int sfs_batch_drain(struct silliconfs *fs);
int sfs_batch_finish(struct silliconfs *fs, int error);
#define SFS_LOG_SLOTS 64U
int sfs_log_open(struct silliconfs *fs);
int sfs_log_stage(struct silliconfs *fs, uint32_t block, const void *buf);
// Pass NULL to probe the overlay without copying the block.
bool sfs_log_read(struct silliconfs *fs, uint32_t block, void *buf);
bool sfs_log_room(struct silliconfs *fs, unsigned int slots);
bool sfs_log_pending(struct silliconfs *fs);
void sfs_log_discard(struct silliconfs *fs);
int sfs_log_finish(struct silliconfs *fs, int error);
int sfs_log_commit(struct silliconfs *fs);
int sfs_log_replay(struct silliconfs *fs);

// sfs_cache.c
void sfs_cache_init(struct silliconfs *fs);
int sfs_read_run(struct silliconfs *, uint32_t, void *, uint32_t);
int sfs_read_raw(struct silliconfs *, uint32_t, void *);
int sfs_read_block(struct silliconfs *filesystem, uint32_t block, void *buffer);
int sfs_write_data(struct silliconfs *fs, uint32_t block, const void *buf);
int sfs_write_home(struct silliconfs *fs, uint32_t block, const void *buf);
int sfs_write_block(struct silliconfs *filesystem, uint32_t block,
	const void *buffer);

// sfs_disk.c
bool sfs_zero_bytes(const uint8_t *bytes, size_t length);
int sfs_read_target(struct silliconfs *, const struct sfs_inode *, char *);
int sfs_load_superblock(struct silliconfs *filesystem);
int sfs_read_inode(struct silliconfs *filesystem, uint32_t number,
	struct sfs_inode *inode);
int sfs_write_inode(struct silliconfs *filesystem, uint32_t number,
	const struct sfs_inode *inode);

// sfs_alloc.c
int sfs_bitmap_get(struct silliconfs *filesystem, bool inode_map, uint32_t bit,
	bool *allocated);
int sfs_block_allocated(struct silliconfs *filesystem, uint32_t block, bool *allocated);
int sfs_allocate_block(struct silliconfs *filesystem, uint32_t *result);
int sfs_free_block(struct silliconfs *filesystem, uint32_t block);
int sfs_allocate_inode(struct silliconfs *filesystem, uint32_t *result);
int sfs_free_inode(struct silliconfs *filesystem, uint32_t number);
int sfs_validate_allocated_block(struct silliconfs *filesystem, uint32_t block);
int sfs_release_tree(struct silliconfs *fs, uint32_t block, unsigned int depth);
int sfs_release_inode_storage(struct silliconfs *filesystem, uint32_t number);

// sfs_recovery.c
int sfs_recover_orphans(struct silliconfs *fs);

// sfs_validate.c
bool sfs_name_is(const uint8_t *name, uint8_t length, const char *literal);
// On success the optional caller owns seen_blocks. On failure phase
// and number identify the check and bitmap page or inode in progress.
struct sfs_validation_result {
	const char *phase;
	uint32_t number;
	uint8_t *seen_blocks;
};
int sfs_validate_filesystem(struct silliconfs *filesystem,
	struct sfs_validation_result *result);

// sfs_index.c
void sfs_forget_index(struct silliconfs *, uint32_t);
int sfs_index_lookup(struct sfs_node *, const struct sfs_inode *, const char *, size_t, uint32_t *);

// sfs_dir.c
int sfs_move(struct vnode *, const char *, struct vnode *, const char *);
int sfs_rename_file(struct vnode *directory, const char *old_name, size_t old_length,
 const char *new_name, size_t new_length);
int sfs_symlink(struct vnode *, const char *, size_t, const char *, uint32_t, uint32_t);
int sfs_link(struct vnode *, const char *, size_t, struct vnode *);
int sfs_remove(struct vnode *directory_node, const char *name, size_t name_length,
	bool remove_directory);
int sfs_lookup(struct vnode *directory_node, const char *name, size_t name_length,
	struct vnode **result);
int sfs_create(struct vnode *directory_node, const char *name, size_t name_length,
	enum vnode_type type, uint32_t mode, uint32_t uid, uint32_t gid,
	struct vnode **result);
int sfs_readdir_cursor(struct vnode *, uint64_t, struct vfs_dirent *,
	struct vfs_dir_cursor *);
int sfs_readdir(struct vnode *vnode, uint64_t index, struct vfs_dirent *entry);

// sfs_io.c
int sfs_read_logical_block(struct silliconfs *filesystem,
    const struct sfs_inode *inode, uint32_t logical, uint8_t *block,
    uint32_t *physical);
int sfs_map_block(struct silliconfs *filesystem, uint32_t inode_number,
	struct sfs_inode *inode, uint32_t logical, bool create, uint32_t *physical);
int sfs_read(struct vnode *vnode, uint64_t offset, void *buffer, size_t length,
	size_t *read_length);
int sfs_write(struct vnode *vnode, uint64_t offset, const void *buffer,
	size_t length, size_t *write_length);

// sfs_trim.c
int sfs_reserve_block(struct silliconfs *, uint32_t *);
int sfs_relocate_run(struct silliconfs *, struct sfs_inode *, uint32_t, uint32_t, uint32_t);
int sfs_seek_inode(struct silliconfs *, const struct sfs_inode *, uint64_t, bool, uint64_t *);
int sfs_punch(struct sfs_node *, struct sfs_inode *, uint64_t, uint64_t);
int sfs_defrag(struct vnode *);
int sfs_trim(struct vnode *);

// sfs_range.c
int sfs_fallocate(struct vnode *, uint32_t, uint64_t, uint64_t);

// sfs_truncate.c
int sfs_truncate(struct vnode *vnode, uint64_t size);

// silliconfs.c
struct sfs_node *sfs_node_from_vnode(struct vnode *node);
void sfs_sync_vnode(struct sfs_node *node, const struct sfs_inode *inode);
int sfs_make_node(struct silliconfs *filesystem, uint32_t number,
	struct vnode **result);

#endif
