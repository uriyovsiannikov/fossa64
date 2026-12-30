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

// Only the leaf containing EOF can need a partial rewrite. All later
// leaves detach in the same journal transaction as the inode size.
int
sfs_tree_trim(struct silliconfs *fs, struct sfs_inode *inode, uint64_t size)
{
	if (!inode->extent_root)
		return 0;
	uint8_t root[BS], leaf[BS], tail[BS];
	uint32_t keep = (size + BS - 1) / BS;
	int error = sfs_read_block(fs, inode->extent_root, root);
	if (error)
		return error;
	bool dirty = false;
	for (unsigned i = (uint32_t)(size / BS) / SPAN; i < SFS_INDIRECT_COUNT; i++) {
		uint32_t number = get_le32(root + i * 4);
		if (!number)
			continue;
		error = read_leaf(fs, number, leaf);
		if (error)
			return error;
		unsigned count = get_le32(leaf), saved = 0;
		for (unsigned j = 0; j < count; j++) {
			uint8_t *p = entry(leaf, j);
			uint32_t first = i * SPAN + get_le16(p);
			uint32_t len = get_le16(p + 2), block = get_le32(p + 4);
			uint32_t n = keep <= first ? 0 : keep - first;
			if (n > len)
				n = len;
			if (n && first + n == keep && size % BS) {
				error = sfs_read_raw(fs, block + n - 1, tail);
				if (error)
					return error;
				memset(tail + size % BS, 0, BS - size % BS);
				error = sfs_log_stage(fs, block + n - 1, tail);
				if (error)
					return error;
			}
			for (uint32_t k = n; k < len; k++) {
				error = sfs_free_block(fs, block + k);
				if (error)
					return error;
			}
			if (n) {
				put_le16(p + 2, n);
				saved++;
			}
		}
		if (saved) {
			put_le32(leaf, saved);
			memset(entry(leaf, saved), 0, (count - saved) * 8);
			error = sfs_write_block(fs, number, leaf);
		} else {
			error = sfs_free_block(fs, number);
			put_le32(root + i * 4, 0);
			dirty = true;
		}
		if (error)
			return error;
	}
	if (!dirty)
		return 0;
	if (!sfs_zero_bytes(root, BS))
		return sfs_write_block(fs, inode->extent_root, root);
	error = sfs_free_block(fs, inode->extent_root);
	inode->extent_root = 0;
	return error;
}

// The caller has verified that this logical block is a hole. Reserve
// metadata first so the next data block can extend the physical run.
int
sfs_tree_write(struct silliconfs *fs, struct sfs_inode *inode, uint32_t logical,
    const uint8_t *data)
{
	uint8_t root[BS], leaf[BS];
	uint32_t slot = logical / SPAN, off = logical % SPAN;
	uint32_t top = inode->extent_root, number = 0, block;
	int error;
	if (top) {
		error = sfs_read_block(fs, top, root);
		if (error)
			return error;
		number = get_le32(root + slot * 4);
	} else {
		memset(root, 0, BS);
	}
	if (number) {
		error = read_leaf(fs, number, leaf);
		if (error)
			return error;
	} else {
		memset(leaf, 0, BS);
	}
	unsigned count = get_le32(leaf), pos = 0;
	if (count == LIMIT)
		return -ENOSPC;
	while (pos < count && get_le16(entry(leaf, pos)) < off)
		pos++;
	if (!top) {
		error = sfs_allocate_block(fs, &top);
		if (error)
			return error;
	}
	if (!number) {
		error = sfs_allocate_block(fs, &number);
		if (error)
			goto undo;
	}
	error = sfs_allocate_block(fs, &block);
	if (error)
		goto undo;
	error = sfs_write_home(fs, block, data);
	if (error) {
		if (sfs_free_block(fs, block))
			error = -EIO;
		goto undo;
	}

	uint8_t *prev = pos ? entry(leaf, pos - 1) : NULL;
	uint8_t *next = pos < count ? entry(leaf, pos) : NULL;
	bool left = prev && get_le16(prev) + get_le16(prev + 2) == off &&
	    get_le32(prev + 4) + get_le16(prev + 2) == block;
	bool right = next && off + 1 == get_le16(next) && block + 1 == get_le32(next + 4);
	if (left) {
		uint32_t len = get_le16(prev + 2) + 1;
		if (right) {
			len += get_le16(next + 2);
			memmove(next, next + 8, (count - pos - 1) * 8);
			memset(entry(leaf, --count), 0, 8);
		}
		put_le16(prev + 2, len);
	} else if (right) {
		put_le16(next, off);
		put_le16(next + 2, get_le16(next + 2) + 1);
		put_le32(next + 4, block);
	} else {
		uint8_t *p = entry(leaf, pos);
		memmove(p + 8, p, (count - pos) * 8);
		put_le16(p, off);
		put_le16(p + 2, 1);
		put_le32(p + 4, block);
		count++;
	}
	put_le32(leaf, count);
	// The caller reserves journal room for both nodes and all bitmaps.
	error = sfs_write_block(fs, number, leaf);
	if (!error && !get_le32(root + slot * 4)) {
		put_le32(root + slot * 4, number);
		error = sfs_write_block(fs, top, root);
	}
	if (error)
		return -EIO;
	inode->extent_root = top;
	return 0;

undo:
	if (!get_le32(root + slot * 4) && number && sfs_free_block(fs, number))
		error = -EIO;
	if (!inode->extent_root && sfs_free_block(fs, top))
		error = -EIO;
	return error;
}

// Remove complete logical blocks. Rebuild only intersecting leaves so
// a middle cut can retain both halves of a run.
static int
append_run(uint8_t *leaf, uint32_t off, uint32_t len, uint32_t block)
{
	if (!len)
		return 0;
	unsigned count = get_le32(leaf);
	if (count == LIMIT)
		return -ENOSPC;
	uint8_t *p = entry(leaf, count);
	put_le16(p, off);
	put_le16(p + 2, len);
	put_le32(p + 4, block);
	put_le32(leaf, count + 1);
	return 0;
}

int
sfs_tree_punch(struct silliconfs *fs, struct sfs_inode *inode, uint32_t first, uint32_t end)
{
	if (!inode->extent_root || first >= end)
		return 0;
	uint8_t root[BS], leaf[BS], out[BS];
	int error = sfs_read_block(fs, inode->extent_root, root);
	if (error)
		return error;
	bool dirty = false;
	for (unsigned i = first / SPAN; i <= (end - 1) / SPAN; i++) {
		uint32_t number = get_le32(root + i * 4);
		if (!number)
			continue;
		error = read_leaf(fs, number, leaf);
		if (error)
			return error;
		memset(out, 0, BS);
		for (unsigned j = 0; j < get_le32(leaf); j++) {
			uint8_t *p = entry(leaf, j);
			uint32_t off = get_le16(p), len = get_le16(p + 2);
			uint32_t start = i * SPAN + off, block = get_le32(p + 4);
			if (start >= end || start + len <= first) {
				error = append_run(out, off, len, block);
			} else {
				uint32_t a = first > start ? first - start : 0;
				uint32_t b = end < start + len ? end - start : len;
				error = append_run(out, off, a, block);
				if (!error)
					error = append_run(out, off + b, len - b, block + b);
				for (uint32_t k = a; k < b && !error; k++)
					error = sfs_free_block(fs, block + k);
			}
			if (error)
				return error;
		}
		if (!get_le32(out)) {
			error = sfs_free_block(fs, number);
			put_le32(root + i * 4, 0);
			dirty = true;
		} else if (memcmp(out, leaf, BS)) {
			error = sfs_write_block(fs, number, out);
		}
		if (error)
			return error;
	}
	if (!dirty)
		return 0;
	if (!sfs_zero_bytes(root, BS))
		return sfs_write_block(fs, inode->extent_root, root);
	error = sfs_free_block(fs, inode->extent_root);
	inode->extent_root = 0;
	return error;
}

// Preserve part of a split inline extent without copying its data.
// Allocate all required metadata before any detached blocks become free.
static int
relocate_run(struct silliconfs *fs, struct sfs_inode *inode, uint32_t logical,
    uint32_t block, uint32_t length)
{
	while (length && logical < SFS_DIRECT) {
		inode->direct[logical++] = block++;
		length--;
	}
	if (!length)
		return 0;
	uint8_t root[BS], leaf[BS];
	int error;
	if (!inode->extent_root) {
		error = sfs_allocate_block(fs, &inode->extent_root);
		memset(root, 0, BS);
	} else {
		error = sfs_read_block(fs, inode->extent_root, root);
	}
	if (error)
		return error;
	while (length) {
		uint32_t slot = logical / SPAN, off = logical % SPAN;
		uint32_t n = length < SPAN - off ? length : SPAN - off;
		uint32_t number = get_le32(root + slot * 4);
		if (!number) {
			error = sfs_allocate_block(fs, &number);
			if (error)
				return error;
			memset(leaf, 0, BS);
			put_le32(root + slot * 4, number);
		} else {
			error = read_leaf(fs, number, leaf);
			if (error)
				return error;
		}
		unsigned count = get_le32(leaf), pos = 0;
		if (count == LIMIT)
			return -ENOSPC;
		while (pos < count && get_le16(entry(leaf, pos)) < off)
			pos++;
		uint8_t *p = entry(leaf, pos);
		memmove(p + 8, p, (count - pos) * 8);
		put_le16(p, off);
		put_le16(p + 2, n);
		put_le32(p + 4, block);
		put_le32(leaf, count + 1);
		error = sfs_write_block(fs, number, leaf);
		if (error)
			return error;
		block += n;
		logical += n;
		length -= n;
	}
	return sfs_write_block(fs, inode->extent_root, root);
}

int
sfs_inline_punch(struct silliconfs *fs, struct sfs_inode *inode, uint32_t first, uint32_t end)
{
	uint32_t start = inode->extent_logical, len = inode->extent_count;
	uint32_t block = inode->extent_start;
	if (!len || start >= end || start + len <= first)
		return 0;
	uint32_t a = first > start ? first - start : 0;
	uint32_t b = end < start + len ? end - start : len;
	bool keep_right = a <= len - b;
	if (a && b < len) {
		int error = keep_right ? relocate_run(fs, inode, start, block, a) :
		    relocate_run(fs, inode, start + b, block + b, len - b);
		if (error)
			return error;
	}
	inode->extent_count = keep_right ? len - b : a;
	if (keep_right) {
		inode->extent_logical += b;
		inode->extent_start += b;
	}
	if (!inode->extent_count)
		inode->extent_logical = inode->extent_start = 0;
	for (uint32_t i = a; i < b; i++) {
		int error = sfs_free_block(fs, block + i);
		if (error)
			return error;
	}
	return 0;
}
