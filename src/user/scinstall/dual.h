#ifndef SCINSTALL_DUAL_H
#define SCINSTALL_DUAL_H

#include <sys/disk.h>

#include "../storage/storage.h"

struct partition_row {
	unsigned number;
	uint64_t mib;
	const char *kind;
};

struct dual_targets {
	unsigned count;
	struct partition_row rows[128];
	struct esp_menu menu;
	struct os_disk_partinfo esp, root;
};

/* Find exactly one unused EFI/SilliconFS pair on an existing GPT disk. */
int dual_find(const char *disk, struct dual_targets *targets);
int dual_space_check(struct storage_io *, const struct gpt_space *);
int dual_space_create(struct storage_device *, const char *, const struct gpt_space *,
    struct dual_targets *);
int dual_check_esp(const char *path, const struct os_disk_partinfo *expected);

#endif
