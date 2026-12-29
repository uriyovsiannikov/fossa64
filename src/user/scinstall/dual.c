#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include "../storage/storage.h"
#include "dual.h"
#include "common/uuid.h"

static const uint8_t esp_type[16] = {0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8,
    0xd2, 0x11, 0xba, 0x4b, 0, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b};
static const uint8_t root_type[16] = {0x46, 0x4c, 0x49, 0x53, 0, 0x53, 0,
    0x40, 0x80, 0, 0x4f, 0x50, 0x45, 0x4e, 0x53, 0x49};

/* Reject existing boot records (including the backup FAT32 boot sector)
 * and common filesystem signatures. Zeroes here do not prove a disk empty. */
static int
check_header(struct storage_io *io, uint64_t base)
{
	static const uint8_t zero[4096];
	uint8_t block[4096];
	for (unsigned i = 0; i <= 16; i++) {
		int error = io->read(io->context, base + i * sizeof(block), block, sizeof(block));
		if (error)
			return error;
		if (memcmp(block, zero, sizeof(block)))
			return -EEXIST;
	}
	return 0;
}

static const char *
partition_kind(const uint8_t id[16])
{
	if (!memcmp(id, esp_type, 16))
		return "EFI System";
	if (!memcmp(id, root_type, 16))
		return "Fossa64";
	char guid[37];
	uuid_format(id, guid);
	if (!strcmp(guid, "0fc63daf-8483-4772-8e79-3d69d8477de4") ||
	    !strcmp(guid, "4f68bce3-e8cd-4db1-96e7-fbcaf984b709"))
		return "Linux filesystem";
	if (!strcmp(guid, "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f"))
		return "Linux swap";
	if (!strcmp(guid, "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"))
		return "Microsoft basic data";
	if (!strcmp(guid, "e3c9e316-0b5c-4db8-817d-f92df00215ae"))
		return "Microsoft reserved";
	if (!strcmp(guid, "de94bba4-06d1-4d40-a16a-bfd50179d6ac"))
		return "Windows recovery";
	return "Other GPT partition";
}

static int
inspect(struct storage_device *part, const char *parent, unsigned number,
    struct dual_targets *targets)
{
	struct os_disk_partinfo info;
	if (ioctl(part->fd, DIOCGPARTINFO, &info) != 0)
		return -errno;
	if (!(info.flags & OS_DISK_PARTITION) || info.partition_number != number ||
	    strcmp(info.parent, parent) || info.media_bytes != part->io.bytes)
		return -EINVAL;
	targets->rows[targets->count++] = (struct partition_row){
	    number, info.media_bytes >> 20, partition_kind(info.type_uuid)};
	struct os_disk_partinfo *slot;
	if (!memcmp(info.type_uuid, esp_type, 16))
		slot = &targets->esp;
	else if (!memcmp(info.type_uuid, root_type, 16))
		slot = &targets->root;
	else
		return 0;
	if (slot == &targets->esp)
		esp_discover(&part->io, info.uuid, &targets->menu);
	if (!(info.flags & OS_DISK_GPT_INSTALLABLE) ||
	    (info.flags & OS_DISK_MOUNTED) || !(info.flags & OS_DISK_RAW_WRITE_ALLOWED))
		return 0;
	int error = check_header(&part->io, 0);
	if (error == -EEXIST)
		return 0;
	if (error)
		return error;
	if (slot->partition_number)
		return -EEXIST;
	*slot = info;
	return 0;
}

int
dual_find(const char *disk, struct dual_targets *targets)
{
	if (!storage_valid_path(disk, 0))
		return -EINVAL;
	memset(targets, 0, sizeof(*targets));
	int ambiguous = 0;
	for (unsigned i = 1; i <= 128; i++) {
		char path[40];
		snprintf(path, sizeof(path), "%sp%u", disk, i);
		struct storage_device part;
		int error = storage_open(&part, path, 0);
		if (error == -ENOENT)
			continue;
		if (error)
			return error;
		error = inspect(&part, disk + 5, i, targets);
		storage_close(&part);
		if (error == -EEXIST)
			ambiguous = 1;
		else if (error)
			return error;
	}
	if (ambiguous)
		return -EEXIST;
	if (!targets->esp.partition_number || !targets->root.partition_number)
		return -ENOENT;
	if (!memcmp(targets->esp.uuid, targets->root.uuid, 16))
		return -EINVAL;
	return 0;
}

int
dual_check_esp(const char *path, const struct os_disk_partinfo *expected)
{
	struct storage_device part;
	int error = storage_open(&part, path, 0);
	if (error)
		return error;
	struct dual_targets current = {0};
	error = inspect(&part, expected->parent, expected->partition_number, &current);
	storage_close(&part);
	if (!error && memcmp(&current.esp, expected, sizeof(*expected)))
		error = -EAGAIN;
	return error;
}

int
dual_space_check(struct storage_io *io, const struct gpt_space *space)
{
	const struct gpt_layout *l = &space->layout;
	int error = check_header(io, l->esp_first * io->sector);
	if (!error)
		error = check_header(io, l->root_first * io->sector);
	return error;
}

int
dual_space_create(struct storage_device *disk, const char *path,
    const struct gpt_space *space, struct dual_targets *targets)
{
	uint8_t ids[32];
	int fd = open("/dev/urandom", O_RDONLY);
	if (fd < 0)
		return -errno;
	ssize_t n = read(fd, ids, sizeof(ids));
	close(fd);
	if (n != sizeof(ids))
		return -EAGAIN;
	for (unsigned i = 0; i < sizeof(ids); i += 16) {
		ids[i + 7] = (ids[i + 7] & 15) | 0x40;
		ids[i + 8] = (ids[i + 8] & 63) | 0x80;
	}
	int error = dual_space_check(&disk->io, space);
	if (!error)
		error = gpt_space_apply(&disk->io, space, ids);
	if (error)
		return error;
	if (ioctl(disk->fd, DIOCREREADGPT))
		return -errno;
	struct dual_targets found;
	error = dual_find(path, &found);
	if (error)
		return error;
	const struct gpt_layout *l = &space->layout;
	if (found.esp.partition_number != space->esp_number ||
	    found.root.partition_number != space->root_number ||
	    found.esp.first_sector != l->esp_first || found.root.first_sector != l->root_first ||
	    found.esp.media_bytes != l->esp_sectors * space->sector ||
	    found.root.media_bytes != l->root_sectors * space->sector ||
	    memcmp(found.esp.uuid, ids, 16) || memcmp(found.root.uuid, ids + 16, 16) ||
	    memcmp(&found.menu, &targets->menu, sizeof(found.menu)))
		return -EAGAIN;
	*targets = found;
	return 0;
}
