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

static int
read_image(void *ctx, uint32_t block, void *buf)
{
	return fseeko(ctx, (off_t)block * BS, SEEK_SET) == 0 &&
	    fread(buf, 1, BS, ctx) == BS ? 0 : -EIO;
}

// Inspect only data bits. The validator already checked metadata and
// padding bits and rejected blocks owned by more than one inode.
static int
scan_bitmap(struct silliconfs *fs, const uint8_t *seen, uint32_t *leaks)
{
	uint8_t map[BS];
	const uint32_t bits = BS * 8;
	for (uint32_t page = 0; page < fs->super.block_bitmap_blocks; page++) {
		uint32_t block = fs->super.block_bitmap_start + page;
		int error = sfs_read_block(fs, block, map);
		if (error)
			return error;
		for (uint32_t i = 0; i < bits; i++) {
			uint32_t number = page * bits + i;
			if (number >= fs->super.total_blocks)
				break;
			if (number < fs->super.data_start)
				continue;
			uint8_t mask = (uint8_t)(1U << (i % 8));
			if ((map[i / 8] & mask) && !(seen[number / 8] & mask)) {
				if (*leaks < 8)
					printf("Unreferenced block %u\n", number);
				(*leaks)++;
			}
		}
	}
	return 0;
}

static int
check_image(struct silliconfs_device device)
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
	sfs_cache_init(&fs);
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
	if (scan_bitmap(&fs, result.seen_blocks, &leaks)) {
		fprintf(stderr, "Cannot read block bitmap\n");
		goto out;
	}
	printf("%u blocks, %u inodes, %u pending deletions, %u leaked blocks\n",
	    fs.super.total_blocks, fs.super.inode_count, pending, leaks);
	status = pending || leaks ? 4 : 0;
out:
	free(result.seen_blocks);
	free(fs.inode_unlinked);
	free(fs.cache);
	return status;
}

int
main(int argc, char **argv)
{
	if (argc != 2 || argv[1][0] == '-') {
		fprintf(stderr, "usage: fsck_silliconfs image\n");
		return 8;
	}
	FILE *file = fopen(argv[1], "rb");
	struct stat st;
	if (!file || fstat(fileno(file), &st) || !S_ISREG(st.st_mode) ||
	    st.st_size <= 0 || st.st_size % BS || st.st_size / BS > UINT32_MAX) {
		fprintf(stderr, "Cannot open a block-aligned image: %s\n", argv[1]);
		if (file)
			fclose(file);
		return 8;
	}
	struct silliconfs_device dev = { .context = file, .read_block = read_image,
	    .block_count = (uint32_t)(st.st_size / BS) };
	int status = check_image(dev);
	return fclose(file) ? 8 : status;
}
