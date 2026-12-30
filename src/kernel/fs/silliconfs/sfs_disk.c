#include "sfs_internal.h"

uint32_t
sfs_crc32(const uint8_t *bytes, size_t length)
{
	uint32_t crc = UINT32_MAX;
	size_t i;
	unsigned int bit;

	for (i = 0; i < length; i++) {
		uint8_t value = bytes[i];

		crc ^= value;
		for (bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0U);
	}
	return crc ^ UINT32_MAX;
}

static uint32_t
blocks_for(uint64_t count, uint64_t per_block)
{
	return (uint32_t)(count / per_block + (count % per_block != 0));
}

bool
sfs_zero_bytes(const uint8_t *bytes, size_t length)
{
	size_t i;

	for (i = 0; i < length; i++) {
		if (bytes[i] != 0)
			return false;
	}
	return true;
}

int
sfs_load_superblock(struct silliconfs *filesystem)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	const uint8_t *bytes = block;
	uint32_t block_count;
	uint32_t inode_count;
	uint32_t version;
	uint64_t expected;
	uint64_t end;
	int error;

	error = sfs_read_block(filesystem, 0, block);
	if (error != 0)
		return error;
	uint32_t checksum = get_le32(bytes + 72);
	put_le32(block + 72, 0);
	version = get_le16(bytes + 8);
	if (memcmp(bytes, "SILFS1\0\0", 8) != 0 || version == 0 ||
	    version > SFS_VERSION ||
	    get_le16(bytes + 10) != 80 || get_le32(bytes + 12) !=
	    SILLICONFS_BLOCK_SIZE || get_le32(bytes + 16) != 0 ||
	    get_le32(bytes + 20) != 0 || get_le32(bytes + 24) != 0 ||
	    get_le32(bytes + 36) != SFS_ROOT_INODE ||
	    get_le32(bytes + 68) != (version == 3 ? SFS_LOG_SLOTS + 1 : 0) ||
	    !sfs_zero_bytes(bytes + 76, SILLICONFS_BLOCK_SIZE - 76) ||
	    checksum != sfs_crc32(bytes, sizeof(block)))
		return -EIO;
	block_count = get_le32(bytes + 28);
	inode_count = get_le32(bytes + 32);
	if (block_count != filesystem->device.block_count || block_count == 0 ||
	    inode_count == 0)
		return -EIO;
	filesystem->super = (struct sfs_superblock){
		.total_blocks = block_count,
		.inode_count = inode_count,
		.block_bitmap_start = get_le32(bytes + 40),
		.block_bitmap_blocks = get_le32(bytes + 44),
		.inode_bitmap_start = get_le32(bytes + 48),
		.inode_bitmap_blocks = get_le32(bytes + 52),
		.inode_table_start = get_le32(bytes + 56),
		.inode_table_blocks = get_le32(bytes + 60),
		.data_start = get_le32(bytes + 64)
	};
	if (filesystem->super.block_bitmap_start != 1 ||
	    filesystem->super.block_bitmap_blocks !=
	    blocks_for(block_count, 32768) ||
	    filesystem->super.inode_bitmap_start != 1 +
	    filesystem->super.block_bitmap_blocks ||
	    filesystem->super.inode_bitmap_blocks !=
	    blocks_for(inode_count, 32768) ||
	    filesystem->super.inode_table_start !=
	    filesystem->super.inode_bitmap_start +
	    filesystem->super.inode_bitmap_blocks ||
	    filesystem->super.inode_table_blocks != blocks_for(inode_count, 32))
		return -EIO;
	expected = (uint64_t)filesystem->super.inode_table_start +
	    filesystem->super.inode_table_blocks;
	if (version == 3) {
		filesystem->super.journal_start = (uint32_t)expected;
		expected += SFS_LOG_SLOTS + 1;
	}
	end = expected + 1;
	if (expected > UINT32_MAX || end > block_count ||
	    filesystem->super.data_start != expected)
		return -EIO;
	return 0;
}

int
sfs_read_inode(struct silliconfs *filesystem, uint32_t number,
	struct sfs_inode *inode)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint64_t record_offset;
	uint32_t block_number;
	uint32_t offset;
	bool allocated;
	const uint8_t *record;
	int error;

	if (number == 0 || number > filesystem->super.inode_count || inode == NULL)
		return -EIO;
	error = sfs_bitmap_get(filesystem, true, number - 1, &allocated);
	if (error != 0 || !allocated)
		return error != 0 ? error : -EIO;
	record_offset = (uint64_t)(number - 1) * 128;
	block_number = filesystem->super.inode_table_start +
	    (uint32_t)(record_offset / SILLICONFS_BLOCK_SIZE);
	offset = (uint32_t)(record_offset % SILLICONFS_BLOCK_SIZE);
	error = sfs_read_block(filesystem, block_number, block);
	if (error != 0)
		return error;
	record = block + offset;
	inode->mode = get_le16(record);
	inode->flags = get_le16(record + 2);
	inode->uid = get_le32(record + 4);
	inode->gid = get_le32(record + 8);
	inode->extra_links = get_le32(record + 12);
	inode->size = get_le64(record + 16);
	inode->atime = get_le64(record + 80);
	inode->mtime = get_le64(record + 88);
	inode->ctime = get_le64(record + 96);
	inode->birthtime = get_le64(record + 104);
	inode->extent_logical = get_le32(record + 112);
	inode->extent_start = get_le32(record + 116);
	inode->extent_count = get_le32(record + 120);
	inode->extent_root = get_le32(record + 124);
	if (inode->extent_root && (!filesystem->journal ||
	    (inode->mode & SFS_MODE_TYPE) != SFS_MODE_REGULAR))
		return -EIO;
	if (inode->extent_count) {
		uint64_t end = (uint64_t)inode->extent_logical + inode->extent_count;
		if (!filesystem->journal || (inode->mode & SFS_MODE_TYPE) != SFS_MODE_REGULAR ||
		    inode->extent_start < filesystem->super.data_start ||
		    (uint64_t)inode->extent_start + inode->extent_count > filesystem->super.total_blocks ||
		    end > (inode->size + SILLICONFS_BLOCK_SIZE - 1) / SILLICONFS_BLOCK_SIZE)
			return -EIO;
	} else if (inode->extent_start || inode->extent_logical) {
		return -EIO;
	}
	for (unsigned int i = 0; i < SFS_DIRECT; i++)
		inode->direct[i] = get_le32(record + 24 + i * 4);
	inode->indirect = get_le32(record + 72);
	inode->double_indirect = get_le32(record + 76);
	if ((inode->extra_links && (!filesystem->journal || inode->flags ||
	    (inode->mode & SFS_MODE_TYPE) != SFS_MODE_REGULAR ||
	    inode->extra_links == UINT32_MAX)) ||
	    (!filesystem->journal && !sfs_zero_bytes(record + 80, 32)) ||
	    (inode->flags != 0 && inode->flags != SFS_ORPHAN &&
	    inode->flags != SFS_REAPING) ||
	    (inode->flags != 0 && number == SFS_ROOT_INODE) ||
	    inode->size > SILLICONFS_MAX_FILE_SIZE ||
	    ((inode->mode & SFS_MODE_TYPE) != SFS_MODE_REGULAR &&
	    (inode->mode & SFS_MODE_TYPE) != SFS_MODE_DIRECTORY &&
	    (inode->mode & SFS_MODE_TYPE) != SFS_MODE_SOCKET &&
	    (inode->mode & SFS_MODE_TYPE) != SFS_MODE_SYMLINK) ||
	    ((inode->mode & SFS_MODE_TYPE) == SFS_MODE_SYMLINK &&
	    (!filesystem->journal || !inode->size || inode->size >= VFS_PATH_MAX ||
	    !inode->direct[0] || !sfs_zero_bytes(record + 28, 52))) ||
	    ((inode->mode & SFS_MODE_TYPE) == SFS_MODE_SOCKET && inode->size != 0) ||
	    (inode->mode & ~(SFS_MODE_TYPE | 07777U)) != 0 ||
	    ((inode->mode & SFS_MODE_TYPE) == SFS_MODE_DIRECTORY &&
	    (inode->size == 0 || inode->size % SILLICONFS_BLOCK_SIZE != 0)))
		return -EIO;
	return 0;
}

int
sfs_write_inode(struct silliconfs *filesystem, uint32_t number,
	const struct sfs_inode *inode)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	uint64_t record_offset = (uint64_t)(number - 1) * 128;
	uint32_t block_number = filesystem->super.inode_table_start +
	    (uint32_t)(record_offset / SILLICONFS_BLOCK_SIZE);
	uint32_t offset = (uint32_t)(record_offset % SILLICONFS_BLOCK_SIZE);
	uint8_t *record;
	int error;

	if (number == 0 || number > filesystem->super.inode_count)
		return -EINVAL;
	error = sfs_read_block(filesystem, block_number, block);
	if (error != 0)
		return error;
	record = block + offset;
	memset(record, 0, 128);
	put_le16(record, inode->mode);
	put_le16(record + 2, inode->flags);
	put_le32(record + 4, inode->uid);
	put_le32(record + 8, inode->gid);
	put_le32(record + 12, inode->extra_links);
	put_le64(record + 16, inode->size);
	if (filesystem->journal) {
		put_le64(record + 80, inode->atime);
		put_le64(record + 88, inode->mtime);
		put_le64(record + 96, inode->ctime);
		put_le64(record + 104, inode->birthtime);
		put_le32(record + 112, inode->extent_logical);
		put_le32(record + 116, inode->extent_start);
		put_le32(record + 120, inode->extent_count);
		put_le32(record + 124, inode->extent_root);
	}
	for (unsigned int i = 0; i < SFS_DIRECT; i++)
		put_le32(record + 24 + i * 4, inode->direct[i]);
	put_le32(record + 72, inode->indirect);
	put_le32(record + 76, inode->double_indirect);
	return sfs_write_block(filesystem, block_number, block);
}

// Host-backed devices without a flush callback provide synchronous writes.
int
sfs_barrier(struct silliconfs *fs)
{
	int error = fs->device.flush ? fs->device.flush(fs->device.context) : 0;
	return error > 0 ? -EIO : error;
}

int
sfs_read_target(struct silliconfs *fs, const struct sfs_inode *inode, char *target)
{
	uint8_t block[SILLICONFS_BLOCK_SIZE];
	if ((inode->mode & SFS_MODE_TYPE) != SFS_MODE_SYMLINK)
		return -EINVAL;
	int error = sfs_read_block(fs, inode->direct[0], block);
	if (error)
		return error;
	for (size_t i = 0; i < inode->size; i++)
		if (!block[i])
			return -EIO;
	if (!sfs_zero_bytes(block + inode->size, sizeof(block) - inode->size))
		return -EIO;
	if (target)
		memcpy(target, block, inode->size + 1);
	return 0;
}
