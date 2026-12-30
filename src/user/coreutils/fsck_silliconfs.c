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
	printf("%u blocks, %u inodes, %u pending deletions\n",
	    fs.super.total_blocks, fs.super.inode_count, pending);
	status = pending ? 4 : 0;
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
