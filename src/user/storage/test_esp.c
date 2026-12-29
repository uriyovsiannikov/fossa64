#include <assert.h>
#include <string.h>
#include "storage.h"

static unsigned char disk[64 * 1024 * 1024];
static unsigned writes;

static int
read_mem(void *context, uint64_t offset, void *p, size_t size)
{
	memcpy(p, (char *)context + offset, size);
	return 0;
}

static int
write_mem(void *context, uint64_t offset, const void *p, size_t size)
{
	writes++;
	memcpy((char *)context + offset, p, size);
	return 0;
}

static int
flush(void *context)
{
	return context != disk;
}

int
main(void)
{
	struct storage_io io = {disk, sizeof(disk), 512, read_mem, write_mem, flush};
	uint8_t root[16] = {1}, other[16] = {2};
	char config[ESP_CONFIG_MAX];
	int n = esp_limine_config(config, sizeof(config), root, NULL);
	assert(n > 0);
	const char prefix[] = "timeout: 10\n/Fossa64\n";
	const char legacy[] = "timeout: 10\n/OpenSillicon\n";
	char old[ESP_CONFIG_MAX];
	assert(!strncmp(config, prefix, sizeof(prefix) - 1));
	memcpy(old, legacy, sizeof(legacy) - 1);
	size_t tail_size = n - (sizeof(prefix) - 1);
	size_t old_size = sizeof(legacy) - 1 + tail_size;
	memcpy(old + sizeof(legacy) - 1, config + sizeof(prefix) - 1, tail_size);
	assert(esp_config_matches((uint8_t *)old, old_size, root));
	assert(!esp_config_matches((uint8_t *)old, old_size, other));
	old[sizeof(legacy) - 3] ^= 1;
	assert(!esp_config_matches((uint8_t *)old, old_size, root));
	struct esp_file files[ESP_FILE_COUNT];
	for (unsigned i = 0; i < ESP_FILE_COUNT; i++)
		files[i] = (struct esp_file){config, (size_t)n, read_mem};
	assert(!esp_matches_root(&io, root));
	assert(!esp_format(&io, 2048, 1, files));
	struct fat32_layout layout;
	assert(!fat32_plan(&io, &layout));
	uint8_t *volume = disk + layout.data_start * io.sector;
	assert(!memcmp(volume, "FOSSA64    ", 11));
	for (unsigned i = 0; i < 2; i++) {
		uint8_t *boot = disk + i * 6 * io.sector;
		assert(!memcmp(boot + 3, "FOSSA64 ", 8));
		assert(!memcmp(boot + 71, volume, 11));
		/* A kernel update must leave an older disk's identity intact. */
		memcpy(boot + 3, "OPENOS  ", 8);
		memcpy(boot + 71, "SILLICON   ", 11);
	}
	memcpy(volume, "SILLICON   ", 11);
	assert(esp_matches_root(&io, root));
	assert(!esp_matches_root(&io, other));
	writes = 0;
	assert(esp_update_boot(&io, files, files, other) < 0 && !writes);
	assert(!esp_update_boot(&io, files, files, root) && writes);
	assert(!memcmp(volume, "SILLICON   ", 11));
	assert(!memcmp(disk + 3, "OPENOS  ", 8));
	assert(!memcmp(disk + 71, volume, 11));
	assert(esp_matches_root(&io, root));
	struct esp_menu targets = {.count = 3};
	strcpy(targets.entries[0].path, "/EFI/Linux/Workstation-6.15.3-test-x64.efi");
	strcpy(targets.entries[1].path, "/EFI/Other OS/shimx64.EFI");
	strcpy(targets.entries[2].path, "/EFI/Example/grubx64.efi");
	for (unsigned i = 0; i < targets.count; i++)
		memcpy(targets.entries[i].uuid, other, 16);
	assert(!esp_valid_path("/EFI/../loader.efi"));
	assert(!esp_valid_path("/EFI/test\n/entry.efi"));
	assert(!esp_valid_path("/EFI/$macro.efi"));
	n = esp_limine_config(config, sizeof(config), root, &targets);
	assert(n > 512 && strstr(config, "):/EFI/Other OS/shimx64.EFI\n"));
	assert(strstr(config, "/Reboot\n") && strstr(config, "/Shutdown\n"));
	files[1].bytes = n;
	assert(!esp_format(&io, 2048, 1, files));
	assert(esp_matches_root(&io, root) && !esp_matches_root(&io, other));
	assert(!fat32_plan(&io, &layout));
	uint8_t *menu = disk + (layout.data_start + 5) * 512;
	assert(!memcmp(menu, config, n));
	assert(!esp_update_boot(&io, files, files, root));
	assert(!memcmp(menu, config, n) && esp_matches_root(&io, root));
	/* Move the second menu sector from cluster 8 to cluster 100. */
	assert(n < 1024);
	uint8_t *tail = disk + (layout.data_start + 98) * 512;
	memcpy(tail, menu + 512, 512);
	memset(menu + 512, 0, 512);
	for (unsigned i = 0; i < 2; i++) {
		uint8_t *fat = disk + (32 + i * layout.fat_sectors) * 512;
		storage_le32(fat + 7 * 4, 100);
		storage_le32(fat + 8 * 4, 0);
		storage_le32(fat + 100 * 4, 0x0fffffff);
	}
	assert(esp_matches_root(&io, root));
	tail[n - 512 - 2] ^= 1;
	assert(!esp_matches_root(&io, root));

	targets.count = ESP_ENTRY_MAX;
	for (unsigned i = 0; i < targets.count; i++) {
		char *path = targets.entries[i].path;
		memcpy(targets.entries[i].uuid, other, 16);
		memcpy(path, "/EFI/", 5);
		memset(path + 5, 'a' + i, ESP_PATH_MAX - 9);
		strcpy(path + ESP_PATH_MAX - 4, ".efi");
	}
	n = esp_limine_config(config, sizeof(config), root, &targets);
	assert(n > 0 && esp_config_matches((uint8_t *)config, n, root));
}
