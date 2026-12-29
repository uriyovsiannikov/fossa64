#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "storage.h"
#define MIB (1024U * 1024U)
#define TABLE_BYTES 16384U
static const uint8_t esp_type[16] = {0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8,
	    0xd2, 0x11, 0xba, 0x4b, 0, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b};
static const uint8_t sfs_type[16] = {0x46, 0x4c, 0x49, 0x53, 0, 0x53, 0,
	    0x40, 0x80, 0, 0x4f, 0x50, 0x45, 0x4e, 0x53, 0x49};

int
gpt_layout_plan(
    const struct storage_io *io, uint32_t esp_mib, struct gpt_layout *p)
{
	if (!io || !p || (io->sector != 512 && io->sector != 4096) ||
	    io->bytes % io->sector || io->bytes > INT64_MAX || esp_mib < 64 ||
	    (io->sector == 4096 && esp_mib < 260))
		return -EINVAL;
	uint64_t sectors = io->bytes / io->sector,
		 table = TABLE_BYTES / io->sector;
	uint64_t align = MIB / io->sector,
		 esp = (uint64_t)esp_mib * MIB / io->sector;
	if (sectors < 2 * table + 4)
		return -ENOSPC;
	uint64_t first = ((2 + table + align - 1) / align) * align,
		 last = sectors - table - 2;
	if (first > last || esp > last - first)
		return -ENOSPC;
	uint64_t root = first + esp, fs_align = 4096 / io->sector;
	uint64_t end = ((last + 1) / fs_align) * fs_align;
	if (end <= root || end - root < (64U * MIB) / io->sector ||
	    (end - root) * io->sector / 4096 > UINT32_MAX)
		return -ENOSPC;
	*p = (struct gpt_layout){.sectors = sectors,
	    .table_sectors = table,
	    .first_usable = 2 + table,
	    .last_usable = last,
	    .esp_first = first,
	    .esp_sectors = esp,
	    .root_first = root,
	    .root_sectors = end - root};
	return 0;
}
static void
header(uint8_t *p, const struct storage_io *io, const struct gpt_layout *l,
    const uint8_t *uuid, uint32_t array_crc, int backup)
{
	memset(p, 0, io->sector);
	memcpy(p, "EFI PART", 8);
	storage_le32(p + 8, 0x10000);
	storage_le32(p + 12, 92);
	storage_le64(p + 24, backup ? l->sectors - 1 : 1);
	storage_le64(p + 32, backup ? 1 : l->sectors - 1);
	storage_le64(p + 40, l->first_usable);
	storage_le64(p + 48, l->last_usable);
	memcpy(p + 56, uuid, 16);
	storage_le64(p + 72, backup ? l->sectors - l->table_sectors - 1 : 2);
	storage_le32(p + 80, 128);
	storage_le32(p + 84, 128);
	storage_le32(p + 88, array_crc);
	storage_le32(p + 16, storage_crc32(p, 92));
}
static void
entry(uint8_t *p, const uint8_t *type, const uint8_t *uuid, uint64_t first,
    uint64_t count, const char *label)
{
	memcpy(p, type, 16);
	memcpy(p + 16, uuid, 16);
	storage_le64(p + 32, first);
	storage_le64(p + 40, first + count - 1);
	for (unsigned i = 0; label[i] && i < 36; i++)
		storage_le16(p + 56 + i * 2, (uint16_t)(uint8_t)label[i]);
}
static int
verify(const struct storage_io *io, uint64_t offset, const uint8_t *expected,
    size_t bytes)
{
	uint8_t block[4096];
	while (bytes) {
		size_t n = bytes > sizeof(block) ? sizeof(block) : bytes;
		int error = io->read(io->context, offset, block, n);
		if (error)
			return error;
		if (memcmp(expected, block, n) != 0)
			return -EIO;
		expected += n;
		offset += n;
		bytes -= n;
	}
	return 0;
}
int
gpt_layout_write(
    const struct storage_io *io, uint32_t esp_mib, const uint8_t uuids[48])
{
	static const uint8_t zero[16];
	struct gpt_layout layout;
	int error = gpt_layout_plan(io, esp_mib, &layout);
	if (error)
		return error;
	if (!uuids || !io->read || !io->write || !io->flush)
		return -EINVAL;
	for (unsigned i = 0; i < 3; i++) {
		if (memcmp(uuids + i * 16, zero, 16) == 0)
			return -EINVAL;
		for (unsigned j = 0; j < i; j++)
			if (memcmp(uuids + i * 16, uuids + j * 16, 16) == 0)
				return -EINVAL;
	}
	uint8_t *array = calloc(1, TABLE_BYTES);
	if (!array)
		return -ENOMEM;
	entry(array, esp_type, uuids + 16, layout.esp_first, layout.esp_sectors,
	    "EFI System");
	entry(array + 128, sfs_type, uuids + 32, layout.root_first,
	    layout.root_sectors, "Fossa64");
	uint32_t crc = storage_crc32(array, TABLE_BYTES);
	uint8_t block[4096];
	uint64_t backup_array =
	    (layout.sectors - layout.table_sectors - 1) * io->sector;
	header(block, io, &layout, uuids, crc, 1);
	error = io->write(io->context, backup_array, array, TABLE_BYTES);
	if (!error)
		error = io->write(io->context,
		    (layout.sectors - 1) * io->sector, block, io->sector);
	if (!error)
		error = io->flush(io->context);
	if (error)
		goto out;
	header(block, io, &layout, uuids, crc, 0);
	error = io->write(io->context, 2 * io->sector, array, TABLE_BYTES);
	if (!error)
		error = io->write(io->context, io->sector, block, io->sector);
	if (!error)
		error = io->flush(io->context);
	if (error)
		goto out;
	error = verify(io, io->sector, block, io->sector);
	if (!error)
		error = verify(io, 2 * io->sector, array, TABLE_BYTES);
	if (!error)
		error = verify(io, backup_array, array, TABLE_BYTES);
	if (error)
		goto out;
	header(block, io, &layout, uuids, crc, 1);
	error =
	    verify(io, (layout.sectors - 1) * io->sector, block, io->sector);
	if (error)
		goto out;
	/* Publish the protective MBR only after both GPT copies are durable. */
	memset(block, 0, io->sector);
	block[447] = 0;
	block[448] = 2;
	block[449] = 0;
	block[450] = 0xee;
	block[451] = 0xff;
	block[452] = 0xff;
	block[453] = 0xff;
	storage_le32(block + 454, 1);
	storage_le32(block + 458,
	    layout.sectors - 1 > UINT32_MAX ? UINT32_MAX
					    : (uint32_t)(layout.sectors - 1));
	block[510] = 0x55;
	block[511] = 0xaa;
	error = io->write(io->context, 0, block, io->sector);
	if (!error)
		error = io->flush(io->context);
	if (!error)
		error = verify(io, 0, block, io->sector);
out:
	free(array);
	return error;
}

static uint64_t
read_lba(const uint8_t *p)
{
	uint64_t value = 0;
	for (unsigned i = 0; i < 8; i++)
		value |= (uint64_t)p[i] << (8 * i);
	return value;
}

/* Accept only the standard 128 x 128 layout. Reconstruct both headers
 * with the observed disk ID, bounds and array CRC, then compare every byte. */
int
gpt_space_plan(const struct storage_io *io, struct gpt_space *space)
{
	static const uint8_t zero[128];
	uint8_t block[4096];
	if (!io || !io->read || !space)
		return -EINVAL;
	memset(space, 0, sizeof(*space));
	struct gpt_layout *l = &space->layout;
	int error = gpt_layout_plan(io, 512, l);
	if (error)
		return error;
	uint32_t sector = space->sector = io->sector;
	if (io->read(io->context, 0, block, sector))
		return -EIO;
	memcpy(space->mbr, block, 512);
	uint8_t length[4];
	storage_le32(length, l->sectors - 1 > UINT32_MAX ? UINT32_MAX : l->sectors - 1);
	if (block[510] != 0x55 || block[511] != 0xaa || block[450] != 0xee ||
	    memcmp(block + 454, "\1\0\0\0", 4) || memcmp(block + 458, length, 4) ||
	    memcmp(block + 462, zero, 48))
		return -EINVAL;
	if (io->read(io->context, sector, block, sector) ||
	    io->read(io->context, 2 * sector, space->entries, TABLE_BYTES))
		return -EIO;
	uint64_t first = read_lba(block + 40), last = read_lba(block + 48);
	if (first < l->first_usable || last > l->last_usable || first > last ||
	    !memcmp(block + 56, zero, 16))
		return -EINVAL;
	l->first_usable = first;
	l->last_usable = last;
	memcpy(space->disk_id, block + 56, 16);
	uint32_t crc = storage_crc32(space->entries, TABLE_BYTES);
	for (int backup = 0; backup <= 1; backup++) {
		header(block, io, l, space->disk_id, crc, backup);
		if (verify(io, (backup ? l->sectors - 1 : 1) * sector, block, sector) ||
		    verify(io, read_lba(block + 72) * sector, space->entries, TABLE_BYTES))
			return -EINVAL;
	}

	/* Insertion sort the occupied extents without renumbering any entries. */
	struct extent { uint64_t start, end; } used[128];
	unsigned count = 0;
	for (unsigned i = 0; i < 128; i++) {
		const uint8_t *e = space->entries + 128 * i;
		if (!memcmp(e, zero, 16)) {
			if (memcmp(e, zero, 128))
				return -EINVAL;
			if (!space->esp_number)
				space->esp_number = i + 1;
			else if (!space->root_number)
				space->root_number = i + 1;
			continue;
		}
		uint64_t start = read_lba(e + 32), end = read_lba(e + 40);
		if (start < first || end > last || start > end ||
		    !memcmp(e + 16, zero, 16) || !memcmp(e, sfs_type, 16))
			return -EINVAL;
		for (unsigned j = 0; j < i; j++)
			if (!memcmp(e + 16, space->entries + j * 128 + 16, 16))
				return -EINVAL;
		unsigned j = count++;
		while (j && used[j - 1].start > start) {
			used[j] = used[j - 1];
			j--;
		}
		used[j] = (struct extent){start, end + 1};
	}
	if (!count || !space->root_number)
		return -ENOSPC;
	uint64_t align = MIB / sector, cursor = first, best = 0;
	for (unsigned i = 0; i <= count; i++) {
		uint64_t limit = i == count ? last + 1 : used[i].start;
		if (limit < cursor)
			return -EINVAL;
		uint64_t start = (cursor + align - 1) / align * align;
		uint64_t end = limit / align * align;
		if (start <= UINT32_MAX && end > start && end - start > best) {
			best = end - start;
			l->esp_first = start;
		}
		if (i < count)
			cursor = used[i].end;
	}
	if (best < 1024 * align)
		return -ENOSPC;
	l->root_first = l->esp_first + l->esp_sectors;
	l->root_sectors = best - l->esp_sectors;
	if (l->root_sectors > 65536 * align)
		l->root_sectors = 65536 * align;
	return 0;
}

int
gpt_space_apply(const struct storage_io *io, const struct gpt_space *approved,
    const uint8_t ids[32])
{
	if (!io || !io->write || !io->flush || !approved || !ids ||
	    !memcmp(ids, ids + 16, 16))
		return -EINVAL;
	struct gpt_space *now = malloc(sizeof(*now));
	if (!now)
		return -ENOMEM;
	int error = gpt_space_plan(io, now);
	if (!error && memcmp(now, approved, sizeof(*now)))
		error = -EAGAIN;
	if (error)
		goto out;
	for (unsigned i = 0; i < 32; i += 16) {
		if (!memcmp(ids + i, now->disk_id, 16)) {
			error = -EINVAL;
			goto out;
		}
		/* Empty slots also exclude the all-zero UUID. */
		for (unsigned j = 0; j < 128; j++)
			if (!memcmp(ids + i, now->entries + j * 128 + 16, 16)) {
				error = -EINVAL;
				goto out;
			}
	}
	const struct gpt_layout *l = &now->layout;
	entry(now->entries + (now->esp_number - 1) * 128, esp_type, ids,
	    l->esp_first, l->esp_sectors, "Fossa64 EFI");
	entry(now->entries + (now->root_number - 1) * 128, sfs_type, ids + 16,
	    l->root_first, l->root_sectors, "Fossa64");
	uint32_t crc = storage_crc32(now->entries, TABLE_BYTES);
	/* Make the backup durable and verify it before touching the primary.
	 * Never rewrite the protective MBR or an existing partition. */
	for (int backup = 1; backup >= 0; backup--) {
		uint8_t block[4096];
		header(block, io, l, now->disk_id, crc, backup);
		uint64_t table = read_lba(block + 72) * io->sector;
		uint64_t offset = read_lba(block + 24) * io->sector;
		error = io->write(io->context, table, now->entries, TABLE_BYTES);
		if (!error)
			error = io->write(io->context, offset, block, io->sector);
		if (!error)
			error = io->flush(io->context);
		if (!error)
			error = verify(io, table, now->entries, TABLE_BYTES);
		if (!error)
			error = verify(io, offset, block, io->sector);
		if (error)
			break;
	}
out:
	free(now);
	return error;
}
