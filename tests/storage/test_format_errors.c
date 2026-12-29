/* Fail every individual device operation in turn on synthetic partitions. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "storage.h"

static unsigned char media[64 * 1024 * 1024];
static unsigned operation, fail_at;

static int
step(uint64_t offset, size_t size)
{
	assert(offset <= sizeof(media) && size <= sizeof(media) - offset);
	assert(offset % 512 == 0 && size % 512 == 0);
	return ++operation == fail_at ? -EIO : 0;
}

static int
read_disk(void *ctx, uint64_t offset, void *data, size_t size)
{
	if (step(offset, size))
		return -EIO;
	memcpy(data, (char *)ctx + offset, size);
	return 0;
}

static int
write_disk(void *ctx, uint64_t offset, const void *data, size_t size)
{
	if (step(offset, size))
		return -EIO;
	memcpy((char *)ctx + offset, data, size);
	return 0;
}

static int
flush_disk(void *ctx)
{
	assert(ctx == media);
	return step(0, 0);
}

static int
source(void *ctx, uint64_t offset, void *data, size_t size)
{
	(void)ctx;
	assert(offset + size <= 5001);
	memset(data, 0x5a, size);
	return 0;
}

static int
format(int esp)
{
	struct storage_io io = {media, sizeof(media), 512, read_disk, write_disk, flush_disk};
	if (!esp)
		return sfs_format(&io, 4096);
	struct esp_file files[ESP_FILE_COUNT];
	for (unsigned i = 0; i < ESP_FILE_COUNT; i++)
		files[i] = (struct esp_file){NULL, 5001, source};
	return esp_format(&io, 2048, 1, files);
}

/* Store only the ends of a synthetic 4 GiB disk. Any access to the
 * partition payload, or a write to the MBR during append, is a test failure. */
#define CAPACITY (4ULL << 30)
#define EDGE 32768U
static uint64_t
mapped(uint64_t offset, size_t size)
{
	assert(offset + size <= EDGE || (offset >= CAPACITY - EDGE && offset + size <= CAPACITY));
	return offset < EDGE ? offset : offset - (CAPACITY - 2 * EDGE);
}

static int
read_gpt(void *ctx, uint64_t offset, void *data, size_t size)
{
	return read_disk(ctx, mapped(offset, size), data, size);
}

static int
write_gpt(void *ctx, uint64_t offset, const void *data, size_t size)
{
	assert(offset != 0);
	return write_disk(ctx, mapped(offset, size), data, size);
}

static void
test_append(unsigned sector)
{
	static unsigned char initial[2 * EDGE];
	const uint8_t ids[32] = {4, [16] = 5};
	struct storage_io io = {media, CAPACITY, sector, read_gpt, write_gpt, flush_disk};
	memset(media, 0, sizeof(initial));
	media[450] = 0xee;
	storage_le32(media + 454, 1);
	storage_le32(media + 458, CAPACITY / sector - 1);
	storage_le16(media + 510, 0xaa55);
	for (int backup = 0; backup <= 1; backup++) {
		uint64_t last = CAPACITY / sector - 1;
		uint64_t array = backup ? last - 16384 / sector : 2;
		uint8_t *e = media + mapped(array * sector, 16384);
		e[0] = 1;
		e[16] = 2;
		storage_le64(e + 32, (1ULL << 20) / sector);
		storage_le64(e + 40, (512ULL << 20) / sector - 1);
		uint8_t *h = media + mapped((backup ? last : 1) * sector, sector);
		memcpy(h, "EFI PART", 8);
		storage_le32(h + 8, 65536);
		storage_le32(h + 12, 92);
		storage_le64(h + 24, backup ? last : 1);
		storage_le64(h + 32, backup ? 1 : last);
		storage_le64(h + 40, 2 + 16384 / sector);
		storage_le64(h + 48, last - 1 - 16384 / sector);
		h[56] = 3;
		storage_le64(h + 72, array);
		storage_le32(h + 80, 128);
		storage_le32(h + 84, 128);
		storage_le32(h + 88, storage_crc32(e, 16384));
		storage_le32(h + 16, storage_crc32(h, 92));
	}
	memcpy(initial, media, sizeof(initial));
	struct gpt_space space;
	operation = fail_at = 0;
	assert(!gpt_space_plan(&io, &space));
	assert(space.esp_number == 2 && space.root_number == 3);
	assert(space.layout.esp_first * sector == (512ULL << 20));
	assert(space.layout.root_first * sector == (1ULL << 30));
	operation = 0;
	assert(!gpt_space_apply(&io, &space, ids));
	assert(!memcmp(initial + sector * 2, media + sector * 2, 128));
	unsigned total = operation;
	for (fail_at = 1; fail_at <= total; fail_at++) {
		memcpy(media, initial, sizeof(initial));
		operation = 0;
		assert(gpt_space_apply(&io, &space, ids) < 0);
		assert(operation == fail_at);
		assert(!memcmp(initial + sector * 2, media + sector * 2, 128));
		assert(!memcmp(initial, media, sector));
	}
	printf("GPT append (%u): stopped at each of %u injected I/O errors\n", sector, total);
}

int
main(void)
{
	for (int esp = 0; esp <= 1; esp++) {
		operation = fail_at = 0;
		assert(format(esp) == 0);
		unsigned total = operation;
		assert(total > 0);
		for (fail_at = 1; fail_at <= total; fail_at++) {
			operation = 0;
			assert(format(esp) == -EIO);
			assert(operation == fail_at);
		}
		printf("%s stopped at each of %u injected I/O errors\n",
		    esp ? "FAT32" : "SilliconFS", total);
	}
	test_append(512);
	test_append(4096);
}
