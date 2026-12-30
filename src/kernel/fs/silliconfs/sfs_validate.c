#include "sfs_internal.h"

struct sfs_name_slot {
	uint32_t hash;
	uint32_t offset;
};

static int
mark_referenced_block(struct silliconfs *filesystem, uint8_t *seen,
	uint32_t block, bool replay)
{
	bool allocated;
	uint8_t mask;
	int error = sfs_block_allocated(filesystem, block, &allocated);

	if (error != 0 || (!allocated && !replay))
		return error != 0 ? error : -EIO;
	mask = (uint8_t)(1U << (block % 8));
	if ((seen[block / 8] & mask) != 0)
		return -EIO;
	seen[block / 8] |= mask;
	return 0;
}

struct mark_context {
	uint8_t *seen;
	bool replay;
};

static int
mark_range(struct silliconfs *fs, uint32_t first, uint32_t count, void *arg)
{
	struct mark_context *ctx = arg;
	for (uint32_t i = 0; i < count; i++) {
		int error = mark_referenced_block(fs, ctx->seen, first + i, ctx->replay);
		if (error)
			return error;
	}
	return 0;
}

static int
mark_table_blocks(struct silliconfs *filesystem, uint32_t table_block,
	uint8_t *seen_blocks, bool replay, const struct sfs_inode *inode, uint32_t base)
{
	uint8_t table[SILLICONFS_BLOCK_SIZE];
	int error = mark_referenced_block(filesystem, seen_blocks, table_block, replay);

	if (error != 0)
		return error;
	error = sfs_read_block(filesystem, table_block, table);
	if (error != 0)
		return error;
	for (unsigned int i = 0; i < SFS_INDIRECT_COUNT; i++) {
		uint32_t block = get_le32(table + i * 4);

		if (block == 0)
			continue;
		if (sfs_in_extent(inode, base + i))
			return -EIO;
		if (inode->extent_root) {
			uint32_t mapped, end;
			error = sfs_tree_find(filesystem, inode, base + i, &mapped, &end);
			if (error || mapped)
				return -EIO;
		}
		error = mark_referenced_block(filesystem, seen_blocks, block, replay);
		if (error != 0)
			return error;
	}
	return 0;
}

static int
validate_inode_blocks(struct silliconfs *filesystem,
	const struct sfs_inode *inode, uint8_t *seen_blocks)
{
	uint8_t double_indirect[SILLICONFS_BLOCK_SIZE];
	bool replay = inode->flags == SFS_REAPING;
	int error;

	struct mark_context ctx = { seen_blocks, replay };
	error = sfs_tree_walk(filesystem, inode, mark_range, &ctx);
	if (error)
		return error;
	for (uint32_t i = 0; i < inode->extent_count; i++) {
		error = mark_referenced_block(filesystem, seen_blocks,
		    inode->extent_start + i, replay);
		if (error)
			return error;
	}
	for (unsigned int i = 0; i < SFS_DIRECT; i++) {
		if (inode->direct[i] == 0)
			continue;
		if (sfs_in_extent(inode, i))
			return -EIO;
		error = mark_referenced_block(filesystem, seen_blocks,
		    inode->direct[i], replay);
		if (error != 0)
			return error;
	}
	if (inode->indirect != 0) {
		error = mark_table_blocks(filesystem, inode->indirect, seen_blocks, replay,
		    inode, SFS_DIRECT);
		if (error != 0)
			return error;
	}
	if (inode->double_indirect == 0)
		return 0;
	error = mark_referenced_block(filesystem, seen_blocks,
	    inode->double_indirect, replay);
	if (error != 0)
		return error;
	error = sfs_read_block(filesystem, inode->double_indirect, double_indirect);
	if (error != 0)
		return error;
	for (unsigned int i = 0; i < SFS_INDIRECT_COUNT; i++) {
		uint32_t table = get_le32(double_indirect + i * 4);

		if (table == 0)
			continue;
		error = mark_table_blocks(filesystem, table, seen_blocks, replay,
		    inode, SFS_DOUBLE_START + i * SFS_INDIRECT_COUNT);
		if (error != 0)
			return error;
	}
	return 0;
}

static uint32_t
name_hash(const uint8_t *name, size_t length)
{
	uint32_t hash = 2166136261U;

	for (size_t i = 0; i < length; i++) {
		hash ^= name[i];
		hash *= 16777619U;
	}
	return hash == 0 ? 1 : hash;
}

static uint32_t
name_table_size(uint64_t maximum_entries)
{
	uint64_t needed = maximum_entries * 2;
	uint32_t size = 1;

	while (size < needed && size <= UINT32_MAX / 2)
		size <<= 1;
	return size >= needed ? size : 0;
}

bool
sfs_name_is(const uint8_t *name, uint8_t length, const char *literal)
{
	size_t literal_length = strlen(literal);

	return length == literal_length && memcmp(name, literal, length) == 0;
}

static int
validate_directory(struct silliconfs *filesystem, uint32_t number,
	const struct sfs_inode *inode, uint32_t *references, uint32_t *parents,
	uint32_t *dotdot)
{
	uint8_t *contents;
	struct sfs_name_slot *slots;
	uint32_t slot_count;
	uint64_t max_entries = inode->size / 12;
	uint64_t position = 0;
	bool dot_found = false;
	bool dotdot_found = false;
	int error = 0;

	if (inode->size > SIZE_MAX)
		return -EIO;
	slot_count = name_table_size(max_entries);
	if (slot_count == 0)
		return -EIO;
	contents = kheap_alloc((size_t)inode->size);
	slots = kheap_alloc((size_t)slot_count * sizeof(*slots));
	if (contents == NULL || slots == NULL) {
		(void)kheap_free(contents);
		(void)kheap_free(slots);
		return -ENOMEM;
	}
	memset(slots, 0, (size_t)slot_count * sizeof(*slots));
	for (uint32_t logical = 0; logical < inode->size / SILLICONFS_BLOCK_SIZE;
	    logical++) {
		uint32_t physical;
		error = sfs_read_logical_block(filesystem, inode, logical,
		    contents + (size_t)logical * SILLICONFS_BLOCK_SIZE, &physical);
		if (error != 0 || physical == 0) {
			error = -EIO;
			goto done;
		}
	}
	while (position < inode->size) {
		uint64_t block_end = (position / SILLICONFS_BLOCK_SIZE + 1) *
		    SILLICONFS_BLOCK_SIZE;
		const uint8_t *record = contents + position;
		uint32_t target;
		uint16_t record_length;
		uint8_t name_length;
		uint8_t type;
		uint32_t hash;
		uint32_t slot;
		struct sfs_inode target_inode;

		if (block_end - position < SFS_DIR_HEADER) {
			error = -EIO;
			goto done;
		}
		target = get_le32(record);
		record_length = get_le16(record + 4);
		name_length = record[6];
		type = record[7];
		if (target == 0 && name_length == 0 && type == 0) {
			if (record_length < SFS_DIR_HEADER || record_length % 4 != 0 ||
			    record_length > block_end - position ||
			    !sfs_zero_bytes(record + SFS_DIR_HEADER,
			    record_length - SFS_DIR_HEADER)) {
				error = -EIO;
				goto done;
			}
			position += record_length;
			continue;
		}
		if (target == 0 || target > filesystem->super.inode_count ||
		    name_length == 0 ||
		    record_length < ((SFS_DIR_HEADER + name_length + 3U) & ~3U) ||
		    record_length % 4 != 0 || record_length > block_end - position ||
		    !sfs_zero_bytes(record + SFS_DIR_HEADER + name_length,
		    record_length - SFS_DIR_HEADER - name_length) ||
		    (type != VNODE_REGULAR && type != VNODE_DIRECTORY &&
		    type != VNODE_SOCKET && type != VNODE_SYMLINK)) {
			error = -EIO;
			goto done;
		}
		for (unsigned int i = 0; i < name_length; i++) {
			if (record[SFS_DIR_HEADER + i] == 0 ||
			    record[SFS_DIR_HEADER + i] == '/') {
				error = -EIO;
				goto done;
			}
		}
		if (sfs_read_inode(filesystem, target, &target_inode) != 0 ||
		    (target_inode.mode & SFS_MODE_TYPE) !=
		    sfs_type_mode((enum vnode_type)type)) {
			error = -EIO;
			goto done;
		}
		if (sfs_name_is(record + SFS_DIR_HEADER, name_length, ".")) {
			if (dot_found || target != number || type != VNODE_DIRECTORY) {
				error = -EIO;
				goto done;
			}
			dot_found = true;
		} else if (sfs_name_is(record + SFS_DIR_HEADER, name_length, "..")) {
			if (dotdot_found || type != VNODE_DIRECTORY) {
				error = -EIO;
				goto done;
			}
			dotdot_found = true;
			dotdot[number] = target;
		} else {
			if (references[target] > target_inode.extra_links) {
				error = -EIO;
				goto done;
			}
			references[target]++;
			parents[target] = number;
		}
		hash = name_hash(record + SFS_DIR_HEADER, name_length);
		slot = hash & (slot_count - 1);
		while (slots[slot].hash != 0) {
			const uint8_t *previous = contents + slots[slot].offset;
			uint8_t previous_length = previous[6];

			if (slots[slot].hash == hash && previous_length == name_length &&
			    memcmp(previous + SFS_DIR_HEADER,
			    record + SFS_DIR_HEADER, name_length) == 0) {
				error = -EIO;
				goto done;
			}
			slot = (slot + 1) & (slot_count - 1);
		}
		slots[slot].hash = hash;
		slots[slot].offset = (uint32_t)position;
		position += record_length;
	}
	if (!dot_found || !dotdot_found || (number == SFS_ROOT_INODE &&
	    dotdot[number] != SFS_ROOT_INODE))
		error = -EIO;
done:
	(void)kheap_free(slots);
	(void)kheap_free(contents);
	return error;
}

int
sfs_validate_filesystem(struct silliconfs *filesystem,
	struct sfs_validation_result *result)
{
	uint32_t inode_count = filesystem->super.inode_count;
	uint32_t *references;
	uint32_t *parents;
	uint32_t *dotdot;
	uint8_t *seen_blocks;
	size_t seen_blocks_size = ((size_t)filesystem->super.total_blocks + 7) / 8;
	uint8_t bitmap[SILLICONFS_BLOCK_SIZE];
	bool allocated;
	int error;

	struct sfs_validation_result local;
	bool export_map = result != NULL;
	if (!result)
		result = &local;
	*result = (struct sfs_validation_result){ .phase = "allocation" };
	references = kheap_alloc(((size_t)inode_count + 1) * sizeof(*references));
	parents = kheap_alloc(((size_t)inode_count + 1) * sizeof(*parents));
	dotdot = kheap_alloc(((size_t)inode_count + 1) * sizeof(*dotdot));
	seen_blocks = kheap_alloc(seen_blocks_size);
	if (references == NULL || parents == NULL || dotdot == NULL ||
	    seen_blocks == NULL) {
		(void)kheap_free(references);
		(void)kheap_free(parents);
		(void)kheap_free(dotdot);
		(void)kheap_free(seen_blocks);
		return -ENOMEM;
	}
	memset(references, 0, ((size_t)inode_count + 1) * sizeof(*references));
	memset(parents, 0, ((size_t)inode_count + 1) * sizeof(*parents));
	memset(dotdot, 0, ((size_t)inode_count + 1) * sizeof(*dotdot));
	memset(seen_blocks, 0, seen_blocks_size);
	result->phase = "block bitmap page";
	for (uint32_t block = 0; block < filesystem->super.block_bitmap_blocks;
	    block++) {
		result->number = block;
		error = sfs_read_block(filesystem,
		    filesystem->super.block_bitmap_start + block, bitmap);
		if (error != 0)
			goto done;
		for (uint32_t bit = 0; bit < 32768; bit++) {
			uint64_t number = (uint64_t)block * 32768 + bit;
			bool set = (bitmap[bit / 8] & (1U << (bit % 8))) != 0;

			if ((number >= filesystem->super.total_blocks ||
			    number < filesystem->super.data_start) && !set) {
				error = -EIO;
				goto done;
			}
		}
	}
	result->phase = "inode bitmap page";
	for (uint32_t block = 0; block < filesystem->super.inode_bitmap_blocks;
	    block++) {
		result->number = block;
		error = sfs_read_block(filesystem,
		    filesystem->super.inode_bitmap_start + block, bitmap);
		if (error != 0)
			goto done;
		for (uint32_t bit = 0; bit < 32768; bit++) {
			uint64_t number = (uint64_t)block * 32768 + bit;
			bool set = (bitmap[bit / 8] & (1U << (bit % 8))) != 0;

			if (number >= inode_count && !set) {
				error = -EIO;
				goto done;
			}
		}
	}
	for (uint64_t candidate = 1; candidate <= inode_count; candidate++) {
		uint32_t number = (uint32_t)candidate;
		result->phase = "inode";
		result->number = number;
		struct sfs_inode inode;
		uint8_t raw[SILLICONFS_BLOCK_SIZE];
		uint64_t record_offset = (uint64_t)(number - 1) * 128;
		uint32_t table_block = filesystem->super.inode_table_start +
		    (uint32_t)(record_offset / SILLICONFS_BLOCK_SIZE);
		uint32_t within = (uint32_t)(record_offset % SILLICONFS_BLOCK_SIZE);

		error = sfs_bitmap_get(filesystem, true, number - 1, &allocated);
		if (error != 0)
			goto done;
		error = sfs_read_block(filesystem, table_block, raw);
		if (error != 0)
			goto done;
		if (!allocated) {
			if (number != SFS_ROOT_INODE &&
			    get_le16(raw + within + 2) == SFS_REAPING) {
				// The inode bit was cleared after all blocks were freed.
				// Never follow pointers from an unallocated record.
				filesystem->inode_unlinked[number] = SFS_CLEAR_RECORD;
				continue;
			}
			if (!sfs_zero_bytes(raw + within, 128)) {
				error = -EIO;
				goto done;
			}
			continue;
		}
		error = sfs_read_inode(filesystem, number, &inode);
		if (error != 0)
			goto done;
		error = validate_inode_blocks(filesystem, &inode, seen_blocks);
		if (!error && (inode.mode & SFS_MODE_TYPE) == SFS_MODE_SYMLINK)
			error = sfs_read_target(filesystem, &inode, NULL);
		if (error != 0)
			goto done;
	}
	{
		struct sfs_inode root;
		result->number = SFS_ROOT_INODE;
		error = sfs_read_inode(filesystem, SFS_ROOT_INODE, &root);
		if (error != 0 || (root.mode & SFS_MODE_TYPE) != SFS_MODE_DIRECTORY) {
			error = -EIO;
			goto done;
		}
	}
	for (uint64_t candidate = 1; candidate <= inode_count; candidate++) {
		uint32_t number = (uint32_t)candidate;
		result->phase = "directory inode";
		result->number = number;
		struct sfs_inode inode;

		error = sfs_bitmap_get(filesystem, true, number - 1, &allocated);
		if (error != 0)
			goto done;
		if (!allocated)
			continue;
		error = sfs_read_inode(filesystem, number, &inode);
		if (error != 0)
			goto done;
		if (inode.flags == SFS_REAPING ||
		    (inode.mode & SFS_MODE_TYPE) != SFS_MODE_DIRECTORY)
			continue;
		error = validate_directory(filesystem, number, &inode, references,
		    parents, dotdot);
		if (error != 0)
			goto done;
	}
	for (uint64_t candidate = 1; candidate <= inode_count; candidate++) {
		uint32_t number = (uint32_t)candidate;
		result->phase = "links for inode";
		result->number = number;
		struct sfs_inode inode;

		error = sfs_bitmap_get(filesystem, true, number - 1, &allocated);
		if (error != 0)
			goto done;
		if (!allocated)
			continue;
		error = sfs_read_inode(filesystem, number, &inode);
		if (error != 0)
			goto done;
		if (number == SFS_ROOT_INODE) {
			if (references[number] != 0 || parents[number] != 0 ||
			    dotdot[number] != SFS_ROOT_INODE) {
				error = -EIO;
				goto done;
			}
		} else if (inode.flags != 0 && references[number] == 0) {
			filesystem->inode_unlinked[number] = SFS_RECLAIM;
			continue;
		} else if (inode.flags == SFS_REAPING || references[number] != 1 + inode.extra_links ||
		    parents[number] == 0) {
			error = -EIO;
			goto done;
		}
		if (inode.flags == SFS_ORPHAN)
			filesystem->inode_unlinked[number] = SFS_CANCEL_UNLINK;
		if (number != SFS_ROOT_INODE &&
		    (inode.mode & SFS_MODE_TYPE) == SFS_MODE_DIRECTORY &&
		    (parents[number] == 0 || dotdot[number] != parents[number])) {
			error = -EIO;
			goto done;
		}
	}
	// Link counts are verified. Reuse the array for ancestry traversal.
	memset(references, 0, ((size_t)inode_count + 1) * sizeof(*references));
	references[SFS_ROOT_INODE] = 2;
	for (uint64_t candidate = 2; candidate <= inode_count; candidate++) {
		uint32_t number = (uint32_t)candidate;
		result->phase = "ancestry of inode";
		result->number = number;
		bool inode_allocated;
		uint32_t cursor;

		error = sfs_bitmap_get(filesystem, true, number - 1, &inode_allocated);
		if (error != 0)
			goto done;
		if (!inode_allocated || filesystem->inode_unlinked[number] == SFS_RECLAIM)
			continue;
		cursor = number;
		while (cursor != SFS_ROOT_INODE && references[cursor] != 2) {
			if (references[cursor] == 3 || parents[cursor] == 0) {
				error = -EIO;
				goto done;
			}
			references[cursor] = 3;
			cursor = parents[cursor];
		}
		if (cursor != SFS_ROOT_INODE && references[cursor] != 2) {
			error = -EIO;
			goto done;
		}
		cursor = number;
		while (cursor != SFS_ROOT_INODE && references[cursor] == 3) {
			references[cursor] = 2;
			cursor = parents[cursor];
		}
	}
	if (export_map) {
		result->seen_blocks = seen_blocks;
		seen_blocks = NULL;
	}
	error = 0;
done:
	(void)kheap_free(references);
	(void)kheap_free(parents);
	(void)kheap_free(dotdot);
	(void)kheap_free(seen_blocks);
	return error;
}
