/* Use the image builder's host implementations of the kernel services. */
#define main populate_root_main
#include "../../../../tools/populate_root.c"
#undef main
#include <assert.h>
#include "kernel/driver_api.h"
#include "kernel/fd.h"
#include "firmware.h"

static bool
check_image(const uint8_t *image, size_t size, void *context)
{
	struct iwl_firmware fw;
	assert(iwl_parse_firmware(image, size, &fw));
	FILE *source = fopen(context, "rb");
	assert(source);
	for (size_t i = 0; i < size; i++)
		assert(fgetc(source) == image[i]);
	assert(fgetc(source) == EOF && !ferror(source));
	fclose(source);
	printf("VFS firmware: %zu bytes identical, %u.%08x.%u\n",
	    size, fw.major, fw.minor, fw.patch);
	return true;
}

static bool
check_pnvm(const uint8_t *image, size_t size, void *unused)
{
	(void)unused;
	struct iwl_pnvm pnvm;
	assert(!iwl_parse_pnvm(image, size - 1, 0x46, 0x10a, &pnvm));
	assert(!iwl_parse_pnvm(image, size, 0x46, 0x123, &pnvm));
	assert(iwl_parse_pnvm(image, size, 0x46, 0x10a, &pnvm));
	assert(pnvm.length[0] && pnvm.length[1]);
	return true;
}

static void
compare_file(const char *path, const char *source)
{
	struct fd_object *file;
	assert(vfs_open(path, OS_O_RDONLY, 0, &file) == 0);
	FILE *expected = fopen(source, "rb");
	assert(expected);
	uint8_t page[4096];
	size_t n;
	do {
		assert(!fd_object_read(file, page, sizeof(page), &n));
		for (size_t i = 0; i < n; i++)
			assert(fgetc(expected) == page[i]);
	} while (n);
	assert(fgetc(expected) == EOF && !ferror(expected));
	fclose(expected);
	fd_object_put(file);
	printf("VFS %s identical to %s\n", path, source);
}

int
main(int argc, char **argv)
{
	assert(argc == 3 || argc == 4 || argc == 6);
	struct image_context context = { .file = fopen(argv[1], "rb") };
	assert(context.file && fseek(context.file, 0, SEEK_END) == 0);
	struct silliconfs_device device = {
		.context = &context,
		.block_count = ftell(context.file) / SILLICONFS_BLOCK_SIZE,
		.read_block = image_read,
		.write_block = image_write
	};
	struct vnode *root = NULL;
	assert(vfs_init() && silliconfs_mount(&device, &root) == 0);
	assert(vfs_mount("/", root) == 0);
	assert(!kernel_driver_firmware("../kernel.elf", check_image, argv[2]));
	assert(!kernel_driver_firmware("missing", check_image, argv[2]));
	assert(kernel_driver_firmware(IWL_FW_NAME, check_image, argv[2]));
	if (argc == 6) {
		compare_file("/boot/modules/iwlprobe.ko", argv[4]);
		compare_file("/bin/iw", argv[5]);
	}
	if (argc >= 4)
		assert(kernel_driver_firmware(IWL_PNVM_NAME, check_pnvm, NULL));
	fclose(context.file);
	return 0;
}
