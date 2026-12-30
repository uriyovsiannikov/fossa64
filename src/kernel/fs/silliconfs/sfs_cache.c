#include "sfs_internal.h"
#include "kernel/spinlock.h"

// Four-way set associative, LRU within a set. No dirty blocks: the device
// always receives writes, and barriers retain their original semantics.
#define WAYS 4U
#define MAX_SETS 64U

struct cache_entry {
	uint64_t last_use;
	uint32_t block;
	uint8_t data[SILLICONFS_BLOCK_SIZE];
};

struct sfs_cache_set {
	struct spinlock lock;
	uint64_t clock;
	uint64_t generation;
	struct cache_entry entries[WAYS];
};

void
sfs_cache_init(struct silliconfs *fs)
{
	uint32_t sets = MAX_SETS;
	while (sets > 1 && sets / 2 * WAYS >= fs->super.total_blocks)
		sets /= 2;
	// Cache pressure must not prevent a mount. Zero sets means direct I/O.
	while (sets != 0) {
		fs->cache = kheap_alloc(sets * sizeof(*fs->cache));
		if (fs->cache != NULL) {
			memset(fs->cache, 0, sets * sizeof(*fs->cache));
			fs->cache_sets = sets;
			return;
		}
		sets /= 2;
	}
}

// Return either the matching entry or a victim. A zero timestamp is empty.
static struct cache_entry *
find_entry(struct sfs_cache_set *set, uint32_t block)
{
	struct cache_entry *oldest = set->entries;
	for (unsigned int i = 0; i < WAYS; i++) {
		struct cache_entry *entry = &set->entries[i];
		if (entry->last_use && entry->block == block)
			return entry;
		if (entry->last_use < oldest->last_use)
			oldest = entry;
	}
	return oldest;
}

static void
store_entry(struct sfs_cache_set *set, struct cache_entry *entry,
	uint32_t block, const void *buffer)
{
	memcpy(entry->data, buffer, SILLICONFS_BLOCK_SIZE);
	entry->block = block;
	entry->last_use = ++set->clock;
}

// Checksum pages precede the journal. The final word protects the
// page itself. Read through the overlay to verify a pending replay.
static int
checksum(struct silliconfs *fs, uint32_t block, const void *buf, bool update)
{
	uint8_t page[SILLICONFS_BLOCK_SIZE];
	uint32_t start = fs->super.checksum_start;
	if (!start || !block)
		return 0;
	uint32_t index = start + block / SFS_CRC_ENTRIES;
	int error = sfs_read_raw(fs, index, page);
	if (error)
		return error;
	uint8_t *trailer = page + sizeof(page) - 4;
	if (get_le32(trailer) != sfs_crc32(page, sizeof(page) - 4))
		return -EIO;
	uint8_t *slot = page + (block % SFS_CRC_ENTRIES) * 4;
	uint32_t crc = sfs_crc32(buf, SILLICONFS_BLOCK_SIZE);
	if (!update)
		return get_le32(slot) == crc ? 0 : -EIO;
	put_le32(slot, crc);
	put_le32(trailer, sfs_crc32(page, sizeof(page) - 4));
	return sfs_log_stage(fs, index, page);
}

// Only v3 file reads under journal_lock use the shared aligned buffer.
// Stop at a hot block and leave staged journal images authoritative.
static bool
fill_run(struct silliconfs *fs, uint32_t first, void *buffer, uint32_t count)
{
	if (!fs->read_ahead)
		return false;
	const uintptr_t mask = SILLICONFS_BLOCK_SIZE - 1;
	uint8_t *data = (uint8_t *)(((uintptr_t)fs->read_ahead + mask) & ~mask);
	uint64_t generations[SFS_READAHEAD_BLOCKS];
	uint32_t n = 1;
	while (n < count && n < SFS_READAHEAD_BLOCKS && n < fs->super.data_end - first) {
		uint32_t block = first + n;
		if (sfs_log_read(fs, block, NULL))
			break;
		struct sfs_cache_set *set = &fs->cache[block % fs->cache_sets];
		uint64_t flags = spinlock_lock_irqsave(&set->lock);
		struct cache_entry *entry = find_entry(set, block);
		bool cached = entry->last_use && entry->block == block;
		generations[n] = set->generation;
		spinlock_unlock_irqrestore(&set->lock, flags);
		if (cached)
			break;
		n++;
	}
	// A speculative failure must not turn a readable first block into EIO.
	if (n < 2 || fs->device.read_blocks(fs->device.context, first, n, data))
		return false;
	memcpy(buffer, data, SILLICONFS_BLOCK_SIZE);
	for (uint32_t i = 1; i < n; i++) {
		uint32_t block = first + i;
		struct sfs_cache_set *set = &fs->cache[block % fs->cache_sets];
		uint64_t flags = spinlock_lock_irqsave(&set->lock);
		if (generations[i] == set->generation)
			store_entry(set, find_entry(set, block), block,
			    data + i * SILLICONFS_BLOCK_SIZE);
		spinlock_unlock_irqrestore(&set->lock, flags);
	}
	return true;
}

static int
read_cached(struct silliconfs *fs, uint32_t block, void *buffer, bool metadata,
    uint32_t count)
{
	if (fs->journal && sfs_log_read(fs, block, buffer))
		return metadata && fs->replay_pending ? checksum(fs, block, buffer, false) : 0;
	if (block >= fs->super.total_blocks)
		return -EIO;
	struct sfs_cache_set *set = fs->cache_sets ?
	    &fs->cache[block % fs->cache_sets] : NULL;
	uint64_t generation = 0;
	if (set) {
		uint64_t flags = spinlock_lock_irqsave(&set->lock);
		struct cache_entry *entry = find_entry(set, block);
		if (entry->last_use && entry->block == block) {
			memcpy(buffer, entry->data, SILLICONFS_BLOCK_SIZE);
			entry->last_use = ++set->clock;
			spinlock_unlock_irqrestore(&set->lock, flags);
			return 0;
		}
		generation = set->generation;
		spinlock_unlock_irqrestore(&set->lock, flags);
	}

	// Never hold a spinlock over device I/O. A concurrent write makes
	// this read unsuitable for insertion, even if it succeeded.
	int error = 0;
	if (count < 2 || !fill_run(fs, block, buffer, count))
		error = fs->device.read_block(fs->device.context, block, buffer);
	if (error != 0)
		return error < 0 ? error : -EIO;
	if (metadata && (error = checksum(fs, block, buffer, false)) != 0)
		return error;
	if (set) {
		uint64_t flags = spinlock_lock_irqsave(&set->lock);
		if (generation == set->generation)
			store_entry(set, find_entry(set, block), block, buffer);
		spinlock_unlock_irqrestore(&set->lock, flags);
	}
	return 0;
}

int
sfs_read_run(struct silliconfs *fs, uint32_t block, void *buffer, uint32_t count)
{
	return read_cached(fs, block, buffer, false, count);
}

int
sfs_read_raw(struct silliconfs *fs, uint32_t block, void *buffer)
{
	return read_cached(fs, block, buffer, false, 1);
}

int
sfs_read_block(struct silliconfs *fs, uint32_t block, void *buffer)
{
	return read_cached(fs, block, buffer, true, 1);
}

int
sfs_write_data(struct silliconfs *fs, uint32_t block, const void *buffer)
{
	return fs->buffering ? sfs_log_stage(fs, block, buffer) :
	    sfs_write_home(fs, block, buffer);
}

int
sfs_write_home(struct silliconfs *fs, uint32_t block, const void *buffer)
{
	if (block >= fs->super.total_blocks || !fs->device.write_block)
		return -EIO;
	struct sfs_cache_set *set = fs->cache_sets ?
	    &fs->cache[block % fs->cache_sets] : NULL;
	uint64_t generation = 0;
	if (set) {
		uint64_t flags = spinlock_lock_irqsave(&set->lock);
		generation = set->generation;
		spinlock_unlock_irqrestore(&set->lock, flags);
	}
	int error = fs->device.write_block(fs->device.context, block, buffer);
	if (set) {
		uint64_t flags = spinlock_lock_irqsave(&set->lock);
		struct cache_entry *entry = find_entry(set, block);
		if (!error && generation == set->generation)
			store_entry(set, entry, block, buffer);
		else if (entry->block == block)
			entry->last_use = 0; // Failed or overlapping write: reread.
		set->generation++;
		spinlock_unlock_irqrestore(&set->lock, flags);
	}
	return error > 0 ? -EIO : error;
}

int
sfs_write_block(struct silliconfs *fs, uint32_t block, const void *buffer)
{
	if (fs->journal) {
		int error = checksum(fs, block, buffer, true);
		return error ? error : sfs_log_stage(fs, block, buffer);
	}
	return sfs_write_home(fs, block, buffer);
}
