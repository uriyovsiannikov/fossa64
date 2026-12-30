#include "sfs_internal.h"

// A disposable, per-mount index. Only the directory records are authoritative.
// A hash match always requires a byte-for-byte name check.
struct slot {
	uint32_t hash, physical;
	uint16_t offset;
};

struct sfs_index {
	uint32_t inode, capacity;
	struct slot slots[];
};

static uint32_t
name_hash(const uint8_t *name, size_t length)
{
	uint32_t hash = 2166136261U;
	for (size_t i = 0; i < length; i++)
		hash = (hash ^ name[i]) * 16777619U;
	return hash;
}

void
sfs_forget_index(struct silliconfs *fs, uint32_t number)
{
	struct sfs_index **index = &fs->indexes[number % SFS_INDEX_SLOTS];
	if (*index && (*index)->inode == number) {
		(void)kheap_free(*index);
		*index = NULL;
	}
}

static int
build_index(struct silliconfs *fs, const struct sfs_inode *dir, struct sfs_index *index)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint32_t mask = index->capacity - 1, used = 0;
	for (uint32_t i = 0; i < dir->size / sizeof(block); i++) {
		uint32_t physical;
		int error = sfs_read_logical_block(fs, dir, i, block, &physical);
		if (error || !physical)
			return error ? error : -EIO;
		for (size_t off = 0; off < sizeof(block);) {
			if (sizeof(block) - off < SFS_DIR_HEADER)
				return -EIO;
			const uint8_t *record = block + off;
			uint16_t length = get_le16(record + 4);
			if (length < SFS_DIR_HEADER + record[6] || length % 4 ||
			    length > sizeof(block) - off)
				return -EIO;
			if (get_le32(record)) {
				if (++used > index->capacity * 3 / 4)
					return -ENOMEM;
				uint32_t hash = name_hash(record + SFS_DIR_HEADER, record[6]);
				uint32_t slot = hash & mask;
				while (index->slots[slot].physical)
					slot = (slot + 1) & mask;
				index->slots[slot] = (struct slot){hash, physical, off};
			}
			off += length;
		}
	}
	return 0;
}

int
sfs_index_lookup(struct sfs_node *parent, const struct sfs_inode *dir,
    const char *name, size_t length, uint32_t *number)
{
	struct silliconfs *fs = parent->filesystem;
	uint32_t ino = parent->inode_number;
	struct sfs_index **bucket = &fs->indexes[ino % SFS_INDEX_SLOTS];
	struct sfs_index *index = *bucket;
	if (!index || index->inode != ino) {
		uint32_t capacity = 512;
		while (capacity < 8192 && capacity < dir->size / 8)
			capacity *= 2;
		size_t bytes = sizeof(*index) + capacity * sizeof(struct slot);
		index = kheap_alloc(bytes);
		if (!index)
			return -ENOMEM;
		memset(index, 0, bytes);
		index->inode = ino;
		index->capacity = capacity;
		int error = build_index(fs, dir, index);
		if (error) {
			(void)kheap_free(index);
			return error;
		}
		(void)kheap_free(*bucket);
		*bucket = index;
	}
	uint32_t hash = name_hash((const uint8_t *)name, length);
	uint32_t mask = index->capacity - 1;
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	for (uint32_t i = hash & mask; index->slots[i].physical; i = (i + 1) & mask) {
		const struct slot *slot = &index->slots[i];
		if (slot->hash != hash)
			continue;
		int error = sfs_read_block(fs, slot->physical, block);
		if (error)
			return error;
		const uint8_t *record = block + slot->offset;
		if (record[6] == length && length <= sizeof(block) - slot->offset - SFS_DIR_HEADER &&
		    !memcmp(record + SFS_DIR_HEADER, name, length)) {
			*number = get_le32(record);
			return 0;
		}
	}
	return -ENOENT;
}
