#include "sfs_internal.h"

#define BS SILLICONFS_BLOCK_SIZE
#define SPAN 2048U
#define LIMIT ((BS - 8) / 8)

// Root slots partition logical space into 8 MiB regions. A leaf holds
// sorted (relative logical block, length, physical block) tuples.
static uint8_t *
entry(uint8_t *leaf, unsigned i)
{
	return leaf + 8 + i * 8;
}

static int
read_leaf(struct silliconfs *fs, uint32_t number, uint8_t *leaf)
{
	int error = sfs_read_block(fs, number, leaf);
	if (error)
		return error;
	if (!get_le32(leaf) || get_le32(leaf) > LIMIT || get_le32(leaf + 4))
		return -EIO;
	return 0;
}

// Return the physical mapping and the next possible change to this map.
int
sfs_tree_find(struct silliconfs *fs, const struct sfs_inode *inode,
    uint32_t logical, uint32_t *physical, uint32_t *end)
{
	uint8_t buf[BS];
	uint32_t slot = logical / SPAN, base = slot * SPAN;
	*physical = 0;
	*end = SILLICONFS_MAX_FILE_BLOCKS;
	if (!inode->extent_root)
		return 0;
	int error = sfs_read_block(fs, inode->extent_root, buf);
	if (error)
		return error;
	uint32_t number = get_le32(buf + slot * 4);
	if (!number) {
		while (++slot < SFS_INDIRECT_COUNT && !get_le32(buf + slot * 4))
			;
		*end = slot * SPAN;
		return 0;
	}
	error = read_leaf(fs, number, buf);
	if (error)
		return error;
	unsigned lo = 0, hi = get_le32(buf);
	while (lo < hi) {
		unsigned mid = (lo + hi) / 2;
		uint8_t *p = entry(buf, mid);
		if (base + get_le16(p) + get_le16(p + 2) <= logical)
			lo = mid + 1;
		else
			hi = mid;
	}
	*end = base + SPAN;
	if (lo < get_le32(buf)) {
		uint8_t *p = entry(buf, lo);
		uint32_t first = base + get_le16(p);
		*end = first;
		if (logical >= first) {
			*physical = get_le32(p + 4) + (logical - first);
			*end += get_le16(p + 2);
		}
	}
	return *end > logical ? 0 : -EIO;
}

// Visit metadata before dereferencing it. Orphan cleanup uses the same
// traversal, with the REAPING marker protecting partially freed blocks.
int
sfs_tree_walk(struct silliconfs *fs, const struct sfs_inode *inode,
    sfs_visit_fn visit, void *arg)
{
	if (!inode->extent_root)
		return 0;
	uint8_t root[BS], leaf[BS];
	int error = visit(fs, inode->extent_root, 1, arg);
	if (!error)
		error = sfs_read_block(fs, inode->extent_root, root);
	if (error)
		return error;
	bool any = false;
	for (unsigned i = 0; i < SFS_INDIRECT_COUNT; i++) {
		uint32_t number = get_le32(root + i * 4);
		if (!number)
			continue;
		any = true;
		error = visit(fs, number, 1, arg);
		if (!error)
			error = read_leaf(fs, number, leaf);
		if (error)
			return error;
		uint32_t prev = 0;
		unsigned count = get_le32(leaf);
		for (unsigned j = 0; j < count; j++) {
			uint8_t *p = entry(leaf, j);
			uint32_t off = get_le16(p), len = get_le16(p + 2);
			uint32_t first = i * SPAN + off, block = get_le32(p + 4);
			if (!len || off < prev || off + len > SPAN || first < SFS_DIRECT ||
			    first + len > (inode->size + BS - 1) / BS ||
			    (inode->extent_count && first < inode->extent_logical + inode->extent_count &&
			    first + len > inode->extent_logical) ||
			    block < fs->super.data_start || (uint64_t)block + len > fs->super.total_blocks)
				return -EIO;
			error = visit(fs, block, len, arg);
			if (error)
				return error;
			prev = off + len;
		}
		if (!sfs_zero_bytes(entry(leaf, count), (LIMIT - count) * 8))
			return -EIO;
	}
	return any ? 0 : -EIO;
}
