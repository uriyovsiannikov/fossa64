#include "sfs_internal.h"

#define BS SILLICONFS_BLOCK_SIZE
#define LOG_MAGIC "SFS3REDO"

// Keep the entire commit record in one 512-byte sector. Even on 512e
// devices, the other sectors of the header remain zero across every write.
// A checksum covers each consecutive pair of payloads (or the final single).
#define CRC_BASE (16U + SFS_LOG_SLOTS * 4U)
_Static_assert(CRC_BASE + ((SFS_LOG_SLOTS + 1U) / 2U) * 4U <= 512,
    "journal commit must fit in one sector");
struct sfs_journal {
	uint32_t count;
	uint32_t targets[SFS_LOG_SLOTS];
	uint8_t header[BS];
	uint8_t data[SFS_LOG_SLOTS][BS];
};

static uint32_t
pair_crc(struct sfs_journal *log, uint32_t first, uint32_t count)
{
	const uint8_t *bytes = (const uint8_t *)&log->data;
	return sfs_crc32(bytes + first * BS, first + 1 < count ? 2 * BS : BS);
}

static bool
valid_target(struct silliconfs *fs, uint32_t block)
{
	return block > 0 && block < fs->super.data_end &&
	    (block < fs->super.journal_start || block >= fs->super.data_start);
}

bool
sfs_log_room(struct silliconfs *fs, unsigned int slots)
{
	// Each metadata update can touch one additional checksum page.
	if (fs->super.checksum_start)
		slots *= 2;
	return !fs->journal || slots <= SFS_LOG_SLOTS - fs->journal->count;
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

static bool
read_image(struct sfs_journal *log, uint32_t block, void *buf)
{
	for (uint32_t i = 0; i < log->count; i++) {
		if (log->targets[i] == block) {
			if (buf)
				memcpy(buf, log->data[i], BS);
			return true;
		}
	}
	return false;
}

bool
sfs_log_read(struct silliconfs *fs, uint32_t block, void *buf)
{
	return read_image(fs->journal, block, buf) ||
	    (fs->batch && read_image(fs->batch, block, buf));
}

static int
stage_image(struct sfs_journal *log, uint32_t block, const void *buf)
{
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

int
sfs_log_stage(struct silliconfs *fs, uint32_t block, const void *buf)
{
	if (!valid_target(fs, block) || !fs->device.write_block)
		return -EIO;
	return stage_image(fs->journal, block, buf);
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
	    !sfs_zero_bytes(header + 16 + count * 4, (SFS_LOG_SLOTS - count) * 4) ||
	    !sfs_zero_bytes(header + CRC_BASE + ((count + 1) / 2) * 4,
	    BS - CRC_BASE - ((count + 1) / 2) * 4))
		return -EIO;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t target = get_le32(header + 16 + i * 4);
		if (!valid_target(fs, target))
			return -EIO;
		for (uint32_t j = 0; j < i; j++)
			if (log->targets[j] == target)
				return -EIO;
		log->targets[i] = target;
		error = fs->device.read_block(fs->device.context, start + 1 + i,
		    log->data[i]);
		if (error)
			return -EIO;
	}
	for (uint32_t i = 0; i < count; i += 2) {
		if (get_le32(header + CRC_BASE + i * 2) != pair_crc(log, i, count))
			return -EIO;
	}
	fs->replay_pending = true;
	log->count = count;
	return 0;
}

static int
write_log(struct silliconfs *fs, uint32_t offset, const void *data)
{
	if (!fs->device.write_block)
		return -EIO;
	int error = fs->device.write_block(fs->device.context,
	    fs->super.journal_start + offset, data);
	return error > 0 ? -EIO : error;
}

// Replay is idempotent. Do not clear the commit record until every home
// block is durable, and do not reuse payload slots until the clear is durable.
int
sfs_log_replay(struct silliconfs *fs)
{
	if (!sfs_log_pending(fs))
		return 0;
	struct sfs_journal *log = fs->journal;
	int error = 0;
	for (uint32_t i = 0; i < log->count && !error; i++)
		error = sfs_write_home(fs, log->targets[i], log->data[i]);
	if (!error)
		error = sfs_barrier(fs);
	if (!error) {
		memset(log->header, 0, BS);
		error = write_log(fs, 0, log->header);
	}
	if (!error)
		error = sfs_barrier(fs);
	if (error)
		fs->device.write_block = NULL;
	else {
		log->count = 0;
		fs->replay_pending = false;
	}
	return error;
}

// Only payload slots are contiguous. Publish the commit sector separately
// after the barrier, even if a controller splits a payload into commands.
static int
write_payload(struct silliconfs *fs, struct sfs_journal *log)
{
	if (!fs->device.write_block)
		return -EIO;
	for (uint32_t i = 0; i < log->count;) {
		uint32_t n = log->count - i;
		if (n > SFS_IO_BLOCKS)
			n = SFS_IO_BLOCKS;
		int error;
		if (n > 1 && fs->io_storage && fs->device.write_blocks) {
			uint8_t *buffer = sfs_io_buffer(fs);
			memcpy(buffer, (const uint8_t *)log->data + i * BS, n * BS);
			error = fs->device.write_blocks(fs->device.context,
			    fs->super.journal_start + 1 + i, n, buffer);
		} else {
			n = 1;
			error = write_log(fs, i + 1, log->data[i]);
		}
		if (error)
			return error > 0 ? -EIO : error;
		i += n;
	}
	return 0;
}

int
sfs_log_commit(struct silliconfs *fs)
{
	if (!sfs_log_pending(fs))
		return 0;
	struct sfs_journal *log = fs->journal;
	uint8_t *header = log->header;
	memset(header, 0, BS);
	memcpy(header, LOG_MAGIC, 8);
	put_le32(header + 8, log->count);
	for (uint32_t i = 0; i < log->count; i++) {
		put_le32(header + 16 + i * 4, log->targets[i]);
		if (i % 2 == 0)
			put_le32(header + CRC_BASE + i * 2, pair_crc(log, i, log->count));
	}
	int error = write_payload(fs, log);
	if (error)
		return error;
	put_le32(header + 12, sfs_crc32(header, BS));
	// Order file data and log payloads before publishing the commit.
	error = sfs_barrier(fs);
	if (error)
		return error;
	error = write_log(fs, 0, header);
	if (!error)
		error = sfs_barrier(fs);
	if (error) {
		// Commit outcome unknown. Only a fresh mount may reuse this log.
		fs->device.write_block = NULL;
		return error;
	}
	return sfs_log_replay(fs);
}

// A failed commit may already be durable. Stop serving the mount instead
// of allowing another operation to overwrite a possibly committed record.
static int
commit_current(struct silliconfs *fs)
{
	int error = sfs_log_commit(fs);
	if (error) {
		fs->device.write_block = NULL;
		klog("SilliconFS: journal commit failed, remount required\n");
	}
	return error;
}

void
sfs_batch_init(struct silliconfs *fs)
{
	fs->batch = kheap_alloc(sizeof(*fs->batch));
	if (fs->batch)
		fs->batch->count = 0;
}

// Called with journal_lock held. Keep the current operation isolated so
// a rollback cannot discard earlier successful writes in the group.
int
sfs_batch_drain(struct silliconfs *fs)
{
	if (!fs->device.write_block)
		return -EIO;
	if (!fs->batch || !fs->batch->count)
		return 0;
	struct sfs_journal *current = fs->journal;
	fs->journal = fs->batch;
	int error = commit_current(fs);
	fs->journal = current;
	fs->batch_operations = 0;
	return error;
}

int
sfs_batch_finish(struct silliconfs *fs, int error)
{
	struct sfs_journal *log = fs->journal;
	struct sfs_journal *batch = fs->batch;
	if (!error && log->count) {
		// Reserve for all images before merging, even if some overlap.
		if (log->count > SFS_LOG_SLOTS - batch->count)
			error = sfs_batch_drain(fs);
		for (uint32_t i = 0; !error && i < log->count; i++)
			error = stage_image(batch, log->targets[i], log->data[i]);
		if (!error && (++fs->batch_operations >= 16 || batch->count >= 48))
			error = sfs_batch_drain(fs);
	}
	sfs_log_discard(fs);
	return error;
}

int
sfs_log_finish(struct silliconfs *fs, int error)
{
	if (!fs->journal)
		return error;
	if (!error && sfs_log_pending(fs)) {
		error = sfs_batch_drain(fs);
		if (!error)
			error = commit_current(fs);
	}
	sfs_log_discard(fs);
	return error;
}
