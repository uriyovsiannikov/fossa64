#include "sfs_internal.h"

#define BS SILLICONFS_BLOCK_SIZE
#define LOG_MAGIC "SFS3REDO"

// One transaction at a time. The commit record fits in the first sector.
// Its CRC covers the entire block, including all target and payload CRC pairs.
struct sfs_journal {
	uint32_t count;
	uint32_t targets[SFS_LOG_SLOTS];
	uint8_t header[BS];
	uint8_t data[SFS_LOG_SLOTS][BS];
};

static bool
valid_target(struct silliconfs *fs, uint32_t block)
{
	return block > 0 && block < fs->super.total_blocks &&
	    (block < fs->super.journal_start || block >= fs->super.data_start);
}

bool
sfs_log_pending(struct silliconfs *fs)
{
	return fs->journal && fs->journal->count != 0;
}

void
sfs_log_discard(struct silliconfs *fs)
{
	fs->journal->count = 0;
}

bool
sfs_log_read(struct silliconfs *fs, uint32_t block, void *buf)
{
	struct sfs_journal *log = fs->journal;
	for (uint32_t i = 0; i < log->count; i++) {
		if (log->targets[i] == block) {
			memcpy(buf, log->data[i], BS);
			return true;
		}
	}
	return false;
}

int
sfs_log_stage(struct silliconfs *fs, uint32_t block, const void *buf)
{
	struct sfs_journal *log = fs->journal;
	if (!valid_target(fs, block) || !fs->device.write_block)
		return -EIO;
	uint32_t i = 0;
	while (i < log->count && log->targets[i] != block)
		i++;
	if (i == SFS_LOG_SLOTS)
		return -ENOSPC;
	if (i == log->count)
		log->targets[log->count++] = block;
	memcpy(log->data[i], buf, BS);
	return 0;
}

// Load the entire committed overlay before validating it or writing anything.
int
sfs_log_open(struct silliconfs *fs)
{
	uint32_t start = fs->super.journal_start;
	if (!start)
		return 0;
	struct sfs_journal *log = kheap_alloc(sizeof(*log));
	if (!log)
		return -ENOMEM;
	fs->journal = log;
	log->count = 0;
	uint8_t *header = log->header;
	int error = fs->device.read_block(fs->device.context, start, header);
	if (error)
		return -EIO;
	if (sfs_zero_bytes(header, BS))
		return 0;
	uint32_t count = get_le32(header + 8);
	uint32_t crc = get_le32(header + 12);
	put_le32(header + 12, 0);
	if (memcmp(header, LOG_MAGIC, 8) || !count || count > SFS_LOG_SLOTS ||
	    crc != sfs_crc32(header, BS) ||
	    !sfs_zero_bytes(header + 16 + count * 8, BS - 16 - count * 8))
		return -EIO;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t target = get_le32(header + 16 + i * 8);
		if (!valid_target(fs, target))
			return -EIO;
		for (uint32_t j = 0; j < i; j++)
			if (log->targets[j] == target)
				return -EIO;
		log->targets[i] = target;
		error = fs->device.read_block(fs->device.context, start + 1 + i,
		    log->data[i]);
		if (error || get_le32(header + 20 + i * 8) != sfs_crc32(log->data[i], BS))
			return -EIO;
	}
	log->count = count;
	return 0;
}
