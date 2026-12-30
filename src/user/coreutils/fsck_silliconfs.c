// Offline checker. Use the same on-disk parser and validation as mount.
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "sfs_internal.h"

#define BS SILLICONFS_BLOCK_SIZE

void *kheap_alloc(size_t size) { return malloc(size); }
bool kheap_free(void *ptr) { free(ptr); return true; }
void klog(const char *msg) { fputs(msg, stderr); }

#ifdef SFS_NATIVE
#include <sys/disk.h>
#include <sys/ioctl.h>
#include "../storage/storage.h"

static int
read_image(void *ctx, uint32_t block, void *buf)
{
	struct storage_io *io = ctx;
	return io->read(io->context, (uint64_t)block * BS, buf, BS);
}

static int
write_image(void *ctx, uint32_t block, const void *buf)
{
	struct storage_io *io = ctx;
	return io->write(io->context, (uint64_t)block * BS, buf, BS);
}

static int
flush_image(void *ctx)
{
	struct storage_io *io = ctx;
	return io->flush(io->context);
}
#else
static int
read_image(void *ctx, uint32_t block, void *buf)
{
	return fseeko(ctx, (off_t)block * BS, SEEK_SET) == 0 &&
	    fread(buf, 1, BS, ctx) == BS ? 0 : -EIO;
}

static int
write_image(void *ctx, uint32_t block, const void *buf)
{
	return fseeko(ctx, (off_t)block * BS, SEEK_SET) == 0 &&
	    fwrite(buf, 1, BS, ctx) == BS ? 0 : -EIO;
}

static int
flush_image(void *ctx)
{
	return fflush(ctx) == 0 && fsync(fileno(ctx)) == 0 ? 0 : -EIO;
}

#endif

// Inspect only data bits. The validator already checked metadata and
// padding bits and rejected blocks owned by more than one inode.
static int
scan_bitmap(struct silliconfs *fs, const uint8_t *seen, uint32_t *leaks, bool repair)
{
	uint8_t map[BS];
	const uint32_t bits = BS * 8;
	for (uint32_t page = 0; page < fs->super.block_bitmap_blocks; page++) {
		bool changed = false;
		uint32_t block = fs->super.block_bitmap_start + page;
		int error = sfs_read_block(fs, block, map);
		if (error)
			return error;
		for (uint32_t i = 0; i < bits; i++) {
			uint32_t number = page * bits + i;
			if (number >= fs->super.data_end)
				break;
			if (number < fs->super.data_start)
				continue;
			uint8_t mask = (uint8_t)(1U << (i % 8));
			if ((map[i / 8] & mask) && !(seen[number / 8] & mask)) {
				if (!repair && *leaks < 8)
					printf("Unreferenced block %u\n", number);
				(*leaks)++;
				map[i / 8] &= (uint8_t)~mask;
				changed = true;
			}
		}
		if (repair && changed && (sfs_write_block(fs, block, map) ||
		    sfs_log_commit(fs)))
			return -EIO;
	}
	return 0;
}

static int
repair_superblock(struct silliconfs *fs)
{
	if (!fs->primary_bad && !fs->backup_bad)
		return 0;
	uint8_t block[BS], verify[BS];
	uint32_t last = fs->device.block_count - 1;
	uint32_t source = fs->primary_bad ? last : 0;
	uint32_t target = fs->primary_bad ? 0 : last;
	if (fs->device.read_block(fs->device.context, source, block))
		return -EIO;
	uint32_t crc = get_le32(block + 72);
	put_le32(block + 72, 0);
	if (sfs_crc32(block, BS) != crc)
		return -EIO;
	put_le32(block + 72, crc);
	if (fs->device.write_block(fs->device.context, target, block) ||
	    sfs_barrier(fs) || fs->device.read_block(fs->device.context, target, verify) ||
	    memcmp(block, verify, BS))
		return -EIO;
	return 0;
}

static int
check_image(struct silliconfs_device device, bool repair)
{
	struct silliconfs fs = { .device = device };
	struct sfs_validation_result result = { 0 };
	int status = 8;
	fs.super.total_blocks = device.block_count;
	if (sfs_load_superblock(&fs) != 0) {
		fprintf(stderr, "Invalid or unreadable SilliconFS superblock\n");
		return 8;
	}
	fs.inode_unlinked = calloc((size_t)fs.super.inode_count + 1, 1);
	if (!fs.inode_unlinked) {
		fprintf(stderr, "Insufficient memory for inode map\n");
		return 8;
	}
	if (sfs_log_open(&fs)) {
		fprintf(stderr, "Unreadable or corrupt journal, refusing replay\n");
		goto out;
	}
	bool replay = sfs_log_pending(&fs);
	if (replay)
		puts("Committed journal transaction awaiting replay");
	sfs_cache_init(&fs);
	// Also scrub pages that currently describe only data or free space.
	// Mount checks pages on demand as it visits live metadata.
	if (fs.super.checksum_start) {
		uint8_t page[BS];
		for (uint32_t i = fs.super.checksum_start; i < fs.super.journal_start; i++) {
			if (sfs_read_raw(&fs, i, page) ||
			    get_le32(page + BS - 4) != sfs_crc32(page, BS - 4)) {
				fprintf(stderr, "Invalid metadata checksum page %u\n", i);
				goto out;
			}
		}
	}
	int error = sfs_validate_filesystem(&fs, &result);
	if (error != 0) {
		fprintf(stderr, "Validation failed at %s %u (error %d)\n",
		    result.phase, result.number, -error);
		goto out;
	}
	uint32_t pending = 0;
	for (uint64_t i = 2; i <= fs.super.inode_count; i++)
		pending += fs.inode_unlinked[i] != 0;
	uint32_t leaks = 0;
	if (scan_bitmap(&fs, result.seen_blocks, &leaks, false)) {
		fprintf(stderr, "Cannot read block bitmap\n");
		goto out;
	}
	printf("%u blocks, %u inodes, %u pending deletions, %u leaked blocks\n",
	    fs.super.total_blocks, fs.super.inode_count, pending, leaks);
	if (fs.primary_bad || fs.backup_bad)
		printf("Damaged %s superblock, valid mirror available\n",
		    fs.primary_bad ? "primary" : "backup");
	status = replay || pending || leaks || fs.primary_bad || fs.backup_bad ? 4 : 0;
	if (status == 4 && repair) {
		uint32_t cleared = 0;
		if (sfs_log_replay(&fs) ||
		    scan_bitmap(&fs, result.seen_blocks, &cleared, true) ||
		    sfs_recover_orphans(&fs) || sfs_barrier(&fs) || repair_superblock(&fs)) {
			fprintf(stderr, "Repair interrupted. Check the volume again.\n");
			status = 8;
		} else {
			status = 1;
		}
	}
out:
	free(result.seen_blocks);
	free(fs.inode_unlinked);
	free(fs.cache);
	free(fs.journal);
	return status;
}

int
main(int argc, char **argv)
{
	bool repair = argc == 3 && !strcmp(argv[1], "-y");
	if ((argc != 2 && !repair && !(argc == 3 && !strcmp(argv[1], "-n"))) ||
	    argv[argc - 1][0] == '-') {
		fprintf(stderr, "usage: fsck_silliconfs [-n | -y] volume\n");
		return 8;
	}
	const char *path = argv[argc - 1];
#ifdef SFS_NATIVE
	struct storage_device disk;
	int error = storage_open(&disk, path, repair);
	if (error) {
		fprintf(stderr, "Cannot open %s (error %d)\n", path, -error);
		return 8;
	}
	struct os_disk_partinfo info;
	if (ioctl(disk.fd, DIOCGPARTINFO, &info) != 0 ||
	    (info.flags & OS_DISK_MOUNTED) ||
	    (repair && !(info.flags & OS_DISK_RAW_WRITE_ALLOWED)) ||
	    disk.io.bytes % BS || disk.io.bytes / BS > UINT32_MAX) {
		fprintf(stderr, "Expected an unmounted, accessible volume: %s\n", path);
		storage_close(&disk);
		return 8;
	}
	struct silliconfs_device dev = { .context = &disk.io, .read_block = read_image,
	    .block_count = (uint32_t)(disk.io.bytes / BS) };
#else
	FILE *file = fopen(path, repair ? "r+b" : "rb");
	struct stat st;
	if (!file || fstat(fileno(file), &st) || !S_ISREG(st.st_mode) ||
	    st.st_size <= 0 || st.st_size % BS || st.st_size / BS > UINT32_MAX) {
		fprintf(stderr, "Cannot open a block-aligned image: %s\n", path);
		if (file)
			fclose(file);
		return 8;
	}
	struct silliconfs_device dev = { .context = file, .read_block = read_image,
	    .block_count = (uint32_t)(st.st_size / BS) };
#endif
	if (repair) {
		dev.write_block = write_image;
		dev.flush = flush_image;
	}
	int status = check_image(dev, repair);
	if (status == 1) {
		puts("Repair completed. Rechecking from disk.");
		dev.write_block = NULL;
		if (check_image(dev, false) != 0)
			status = 4;
	}
#ifdef SFS_NATIVE
	return storage_close(&disk) ? 8 : status;
#else
	return fclose(file) ? 8 : status;
#endif
}
