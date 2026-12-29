#define _XOPEN_SOURCE 700

#include <ftw.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/heap.h"
#include "kernel/log.h"
#include "kernel/silliconfs.h"
#include "kernel/vfs.h"

struct image_context {
	FILE *file;
};

void *kheap_alloc(size_t size) { return malloc(size); }
bool kheap_free(void *pointer) { free(pointer); return true; }
void klog(const char *message) { fputs(message, stderr); }
void klog_u64(uint64_t value) { fprintf(stderr, "%llu", (unsigned long long)value); }
_Noreturn void kernel_halt(void) { abort(); }
bool serial_write(const char *buffer, size_t length)
{ return fwrite(buffer, 1, length, stderr) == length; }
int tty_read(void *buffer, size_t length, size_t *read_length)
{ (void)buffer; (void)length; *read_length = 0; return -5; }
bool tty_write(const void *buffer, size_t length)
{ (void)buffer; (void)length; return true; }
void process_wake_channel(void *channel) { (void)channel; }
bool terminal_input_available(void) { return false; }

static int
image_read(void *argument, uint32_t block, void *buffer)
{
	struct image_context *context = argument;
	if (fseek(context->file, (long)block * SILLICONFS_BLOCK_SIZE, SEEK_SET) != 0 ||
	    fread(buffer, 1, SILLICONFS_BLOCK_SIZE, context->file) !=
	    SILLICONFS_BLOCK_SIZE)
		return -EIO;
	return 0;
}

static int
image_write(void *argument, uint32_t block, const void *buffer)
{
	struct image_context *context = argument;
	if (fseek(context->file, (long)block * SILLICONFS_BLOCK_SIZE, SEEK_SET) != 0 ||
	    fwrite(buffer, 1, SILLICONFS_BLOCK_SIZE, context->file) !=
	    SILLICONFS_BLOCK_SIZE || fflush(context->file) != 0)
		return -EIO;
	return 0;
}

static int
add_directory(const char *path, uint32_t mode)
{
	struct vnode *node = NULL;
	int error = vfs_create_path(path, VNODE_DIRECTORY, mode, &node);
	if (error == 0)
		vnode_put(node);
	return error;
}

static int
add_file(const char *path, const char *host_path, uint32_t mode)
{
	FILE *source = fopen(host_path, "rb");
	struct vnode *node = NULL;
	unsigned char buffer[2048];
	uint64_t offset = 0;
	int error;

	if (source == NULL) {
		int open_error = errno;
		fprintf(stderr, "could not open %s for %s: %s\n",
		    host_path, path, strerror(open_error));
		return -open_error;
	}
	error = vfs_create_path(path, VNODE_REGULAR, mode, &node);
	if (error != 0) {
		fprintf(stderr, "could not create %s: error %d\n", path, error);
		fclose(source);
		return error;
	}
	for (;;) {
		size_t amount = fread(buffer, 1, sizeof(buffer), source);
		size_t written = 0;
		if (amount != 0) {
			error = node->operations->write(node, offset, buffer, amount,
			    &written);
			if (error != 0 || written != amount) {
				error = error != 0 ? error : -EIO;
				fprintf(stderr, "could not populate %s from %s at offset "
				    "%llu: error %d (wrote %zu of %zu bytes)\n",
				    path, host_path, (unsigned long long)offset,
				    error, written, amount);
				break;
			}
			offset += written;
		}
		if (amount < sizeof(buffer)) {
			if (ferror(source)) error = -EIO;
			break;
		}
	}
	vnode_put(node);
	fclose(source);
	return error;
}


// Copy a trusted build tree without following host symlinks or importing
// special files, ownership, or set-id bits. Existing directories may be shared
// with the base image, but a staged file must never replace a base file.
static size_t stage_prefix;

static int
stage_entry(const char *host, const struct stat *st, int type, struct FTW *info)
{
	const char *path = host + stage_prefix;
	int error = -EINVAL;
	if (!info->level)
		return type == FTW_D ? 0 : -ENOTDIR;
	if (type == FTW_D) {
		struct vnode *node;
		error = vfs_lookup(path, &node);
		if (!error) {
			error = node->type == VNODE_DIRECTORY ? 0 : -ENOTDIR;
			vnode_put(node);
		} else if (error == -ENOENT) {
			error = add_directory(path, 0755);
		}
	} else if (type == FTW_F && S_ISREG(st->st_mode)) {
		error = add_file(path, host, st->st_mode & 0111 ? 0755 : 0644);
	}
	if (error)
		fprintf(stderr, "cannot stage %s: %d\n", host, error);
	return error;
}

static int
add_data(const char *path, const void *data, size_t length, uint32_t mode)
{
	struct vnode *node = NULL;
	size_t written = 0;
	int error = vfs_create_path(path, VNODE_REGULAR, mode, &node);
	if (error == 0) {
		error = node->operations->write(node, 0, data, length, &written);
		if (error == 0 && written != length)
			error = -EIO;
		vnode_put(node);
	}
	return error;
}

int
main(int argc, char **argv)
{
	struct image_context context;
	struct silliconfs_device device;
	struct vnode *root = NULL;
	FILE *image;
	int error;
	char **runtime = NULL;
	int coreutils_start = 0;
	int coreutils_count = 0;
	const char *libc_path = NULL, *test_library = NULL;
	const char *weston_path = NULL, *stage = NULL;
	const char *pkg_ca_path = NULL;
	const char *iwl_image = NULL, *iwl_notice = NULL, *pnvm = NULL;
	const char *svctl_path = NULL;
	const char *scinstall_path = NULL;
	const char *boot_files[3] = {NULL, NULL, NULL};
	const char *service_paths[32];
	size_t service_count = 0;
	const char *policies[32];
	size_t policy_count = 0;
	const char *module_paths[32];
	size_t module_count = 0;
	int arg;

	if (argc < 4) {
		fprintf(stderr,
		    "usage: %s image init-elf shell-elf [--runtime rtld libc rescue-sh] [--libc test] [--test-library so] [--stage directory] [--weston-stage directory] [--pkg-ca file.pem] [--svctl elf] [--scinstall elf] [--service file.conf] [--pcc-policy file.psc] [--boot-files loader kernel initramfs] [--iwl-firmware image notice] [--iwl-pnvm file] [--module file.ko] [--coreutils coreutils...]\n",
		    argv[0]);
		return 2;
	}
	for (arg = 4; arg < argc; arg++) {
		if (strcmp(argv[arg], "--libc") == 0 && arg + 1 < argc) {
			if (libc_path != NULL) return 2;
			libc_path = argv[++arg];
		} else if (!strcmp(argv[arg], "--test-library") && arg + 1 < argc) {
			test_library = argv[++arg];
		} else if (!strcmp(argv[arg], "--stage") && arg + 1 < argc) {
			if (stage) return 2;
			stage = argv[++arg];
		} else if (strcmp(argv[arg], "--weston-stage") == 0 && arg + 1 < argc) {
			if (weston_path != NULL) return 2;
			weston_path = argv[++arg];
		} else if (strcmp(argv[arg], "--pkg-ca") == 0 && arg + 1 < argc) {
			if (pkg_ca_path != NULL) return 2;
			pkg_ca_path = argv[++arg];
		} else if (strcmp(argv[arg], "--boot-files") == 0 &&
		    arg + 3 < argc) {
			if (boot_files[0] != NULL)
				return 2;
			for (unsigned i = 0; i < 3; i++)
				boot_files[i] = argv[++arg];
		} else if (!strcmp(argv[arg], "--runtime") && arg + 3 < argc) {
			if (runtime) return 2;
			runtime = &argv[arg + 1];
			arg += 3;
		} else if (!strcmp(argv[arg], "--iwl-pnvm") && arg + 1 < argc) {
			if (pnvm) return 2;
			pnvm = argv[++arg];
		} else if (strcmp(argv[arg], "--iwl-firmware") == 0 &&
		    arg + 2 < argc) {
			if (iwl_image != NULL) return 2;
			iwl_image = argv[++arg];
			iwl_notice = argv[++arg];
		} else if (strcmp(argv[arg], "--module") == 0 &&
		    arg + 1 < argc) {
			if (module_count == 32) return 2;
			module_paths[module_count++] = argv[++arg];
		} else if (strcmp(argv[arg], "--svctl") == 0 &&
		    arg + 1 < argc) {
			if (svctl_path != NULL) return 2;
			svctl_path = argv[++arg];
		} else if (strcmp(argv[arg], "--service") == 0 &&
		    arg + 1 < argc) {
			if (service_count == sizeof(service_paths) / sizeof(service_paths[0]))
				return 2;
			service_paths[service_count++] = argv[++arg];
		} else if (!strcmp(argv[arg], "--pcc-policy") && arg + 1 < argc) {
			if (policy_count == sizeof(policies) / sizeof(policies[0]))
				return 2;
			policies[policy_count++] = argv[++arg];
		} else if (strcmp(argv[arg], "--scinstall") == 0 && arg + 1 < argc) {
			if (scinstall_path != NULL) return 2;
			scinstall_path = argv[++arg];
		} else if (strcmp(argv[arg], "--coreutils") == 0) {
			if (coreutils_start != 0) return 2;
			coreutils_start = arg + 1;
			break;
		} else {
			fprintf(stderr, "unexpected argument: %s\n", argv[arg]);
			return 2;
		}
	}
	if (coreutils_start != 0)
		coreutils_count = argc - coreutils_start;
	image = fopen(argv[1], "r+b");
	if (image == NULL) {
		perror(argv[1]);
		return 1;
	}
	context.file = image;
	device = (struct silliconfs_device){
		.context = &context,
		.block_count = 0,
		.read_block = image_read,
		.write_block = image_write
	};
	if (fseek(image, 0, SEEK_END) != 0) return 1;
	device.block_count = (uint32_t)(ftell(image) / SILLICONFS_BLOCK_SIZE);
	if (!vfs_init() || silliconfs_mount(&device, &root) != 0 ||
	    vfs_mount("/", root) != 0) {
		fprintf(stderr, "could not mount formatted SilliconFS image\n");
		fclose(image);
		return 1;
	}
	vnode_put(root);
	if ((error = add_directory("/bin", 0755)) != 0 ||
	    (error = add_directory("/usr", 0755)) != 0 ||
	    (error = add_directory("/usr/bin", 0755)) != 0 ||
	    (error = add_directory("/sbin", 0755)) != 0 ||
	    (error = add_directory("/etc", 0755)) != 0 ||
	    (error = add_directory("/var", 0755)) != 0 ||
	    (error = add_directory("/var/db", 0755)) != 0 ||
	    (error = add_directory("/var/db/pkg", 0755)) != 0 ||
	    (error = add_directory("/tmp", 01777)) != 0 ||
	    (error = add_directory("/home", 0755)) != 0 ||
	    (error = add_directory("/home/user", 0700)) != 0 ||
	    (error = vfs_chown_as("/home/user", 1000, 1000, 0, 0)) != 0 ||
	    (error = add_file("/sbin/init", argv[2], 0755)) != 0 ||
	    (error = add_file("/bin/sh", argv[3], 0755)) != 0) {
		fprintf(stderr, "SilliconFS population failed: %d\n", error);
		fclose(image);
		return 1;
	}
	if (runtime &&
	    ((error = add_directory("/libexec", 0755)) ||
	    (error = add_directory("/lib", 0755)) ||
	    (error = add_directory("/usr/lib", 0755)) ||
	    (error = add_directory("/usr/local", 0755)) ||
	    (error = add_directory("/usr/local/lib", 0755)) ||
	    (error = add_directory("/rescue", 0755)) ||
	    (error = add_file("/libexec/ld-fossa64.so.1", runtime[0], 0755)) ||
	    (error = add_file("/lib/libc.so.1", runtime[1], 0644)) ||
	    (error = add_file("/rescue/sh", runtime[2], 0755)))) {
		fprintf(stderr, "runtime installation failed: %d\n", error);
		fclose(image);
		return 1;
	}
	if (svctl_path != NULL &&
	    (error = add_file("/bin/svctl", svctl_path, 0755)) != 0) {
		fprintf(stderr, "svctl installation failed: %d\n", error);
		fclose(image);
		return 1;
	}
	if (scinstall_path != NULL &&
	    (error = add_file("/bin/scinstall", scinstall_path, 0755)) != 0) {
		fprintf(stderr, "scinstall installation failed: %d\n", error);
		fclose(image);
		return 1;
	}
	if (policy_count) {
		error = add_directory("/etc/pcc", 0755);
		for (size_t i = 0; !error && i < policy_count; i++) {
			char destination[sizeof("/etc/pcc/") + VFS_NAME_MAX];
			const char *name = strrchr(policies[i], '/');
			name = name ? name + 1 : policies[i];
			size_t length = strlen(name);
			if (length <= 4 || length > VFS_NAME_MAX || strcmp(name + length - 4, ".psc"))
				error = -EINVAL;
			else {
				snprintf(destination, sizeof(destination), "/etc/pcc/%s", name);
				error = add_file(destination, policies[i], 0644);
			}
		}
		if (error) {
			fprintf(stderr, "PCC policy installation failed: %d\n", error);
			fclose(image);
			return 1;
		}
	}
	if (svctl_path != NULL || service_count != 0) {
		error = add_directory("/etc/service.d", 0755);
		for (size_t i = 0; error == 0 && i < service_count; i++) {
			const char *filename = strrchr(service_paths[i], '/');
			char destination[sizeof("/etc/service.d/") + 36];

			filename = filename == NULL ? service_paths[i] : filename + 1;
			int length = snprintf(destination, sizeof(destination),
			    "/etc/service.d/%s", filename);
			if (length < 0 || (size_t)length >= sizeof(destination))
				error = -EINVAL;
			else
				error = add_file(destination, service_paths[i], 0644);
		}
		if (error != 0) {
			fprintf(stderr, "service configuration installation failed: %d\n", error);
			fclose(image);
			return 1;
		}
	}
	if (module_count != 0 || boot_files[0] != NULL || iwl_image != NULL) {
		if ((error = add_directory("/boot", 0755)) != 0) {
			fprintf(stderr,
			    "boot directory population failed: %d\n", error);
			fclose(image);
			return 1;
		}
	}
	if (iwl_image != NULL &&
	    ((error = add_directory("/boot/firmware", 0755)) != 0 ||
	    (error = add_file("/boot/firmware/iwlwifi-bz-b0-hr-b0-100.ucode",
	    iwl_image, 0644)) != 0 ||
	    (pnvm && (error = add_file("/boot/firmware/iwlwifi-bz-b0-hr-b0.pnvm",
	    pnvm, 0644)) != 0) ||
	    (error = add_file("/boot/firmware/LICENCE.iwlwifi_firmware",
	    iwl_notice, 0644)) != 0)) {
		fprintf(stderr, "Intel firmware population failed: %d\n", error);
		fclose(image);
		return 1;
	}
	if (module_count != 0) {
		if ((error = add_directory("/boot/modules", 0755)) != 0) {
			fprintf(stderr, "module directory population failed: %d\n", error);
			fclose(image);
			return 1;
		}
		for (size_t i = 0; i < module_count; i++) {
			char destination[256];
			const char *name = strrchr(module_paths[i], '/');
			name = name == NULL ? module_paths[i] : name + 1;
			int length = snprintf(destination, sizeof(destination),
			    "/boot/modules/%s", name);
			if (*name == '\0' || strcmp(name, ".") == 0 ||
			    strcmp(name, "..") == 0 || length < 0 ||
			    (size_t)length >= sizeof(destination) ||
			    (error = add_file(destination, module_paths[i], 0644)) != 0) {
				fprintf(stderr, "module population failed: %s\n", module_paths[i]);
				fclose(image);
				return 1;
			}
		}
	}
	if (boot_files[0] != NULL) {
		static const char *destinations[] = {
		    "/boot/BOOTX64.EFI", "/boot/kernel.elf", "/boot/init.cpi"};
		for (unsigned i = 0; i < 3; i++) {
			if ((error = add_file(
				 destinations[i], boot_files[i], 0644)) != 0) {
				fprintf(stderr,
				    "boot payload population failed: %d\n",
				    error);
				fclose(image);
				return 1;
			}
		}
	}
	if ((libc_path && (error = add_file("/bin/libc-test", libc_path, 0755))) ||
	    (test_library && (error = add_file("/usr/local/lib/libfixture.so.1", test_library, 0644)))) {
		fprintf(stderr, "SilliconFS libc fixture population failed: %d\n", error);
		fclose(image);
		return 1;
	}
	if ((error = add_directory("/etc/ssl", 0755)) != 0 ||
	    (error = add_file("/etc/ssl/cert.pem",
	    "src/user/thirdparty/mbedtls/fossa64/ca-certificates.crt", 0644)) != 0 ||
	    (pkg_ca_path != NULL && (error = add_file("/etc/ssl/pkg-ca.pem",
	    pkg_ca_path, 0644)) != 0)) {
		fprintf(stderr, "SilliconFS TLS trust population failed: %d\n", error);
		fclose(image);
		return 1;
	}
	if (stage) {
		stage_prefix = strlen(stage);
		while (stage_prefix && stage[stage_prefix-1] == '/')
			stage_prefix--;
		if (!stage_prefix || nftw(stage, stage_entry, 16, FTW_PHYS)) {
			fprintf(stderr, "failed to install stage %s\n", stage);
			fclose(image);
			return 1;
		}
	}
	if (weston_path != NULL) {
		static const char *files[] = {
			"/usr/bin/weston", "/usr/bin/weston-terminal", "/usr/bin/weston-desktop-shell",
			"/usr/share/weston/terminal.png", "/usr/share/weston/icon_window.png",
			"/usr/share/weston/sign_close.png", "/usr/share/weston/sign_minimize.png",
			"/usr/share/weston/sign_maximize.png", "/usr/share/weston/pattern.png",
			"/usr/share/weston/LiberationMono-Regular.ttf", "/usr/share/weston/LiberationMono-Bold.ttf",
			"/usr/share/weston/LiberationSans-Regular.ttf", "/usr/share/weston/LiberationSans-Bold.ttf",
			"/usr/share/weston/licenses.txt"
		};
		error = add_directory("/usr/share", 0755);
		if (!error)
			error = add_directory("/usr/share/weston", 0755);
		for (size_t i = 0; !error && i < sizeof(files) / sizeof(files[0]); i++) {
			char path[1024];
			int n = snprintf(path, sizeof(path), "%s%s", weston_path, files[i]);
			error = n < 0 || (size_t)n >= sizeof(path) ? -ENAMETOOLONG :
			    add_file(files[i], path, !strncmp(files[i], "/usr/bin/", 9) ? 0755 : 0644);
		}
		if (error) {
			fprintf(stderr, "SilliconFS Weston population failed: %d\n", error);
			fclose(image);
			return 1;
		}
	}
	if (coreutils_start != 0) {
		static const char *const names[] = { ROOT_UTILITY_NAMES };
		int index;
		if (coreutils_count !=
		    (int)(sizeof(names) / sizeof(names[0]))) {
			fprintf(stderr, "expected %zu coreutils ELF files, got %d\n",
			    sizeof(names) / sizeof(names[0]), coreutils_count);
			fclose(image);
			return 1;
		}
		for (index = 0; index < coreutils_count; index++) {
			const char *name = names[index];
			char destination[32];
			bool doas = strcmp(name, "doas") == 0;
			snprintf(destination, sizeof(destination), "%s/%s",
			    doas ? "/usr/bin" : "/bin", name);
			if ((error = add_file(destination,
			    argv[coreutils_start + index], doas ? 04755 : 0755)) != 0) {
				fprintf(stderr, "SilliconFS coreutils population failed: %d\n", error);
				fclose(image);
				return 1;
			}
		}
	}
	{
		static const char passwd[] =
		    "root:*:0:0:Fossa64 root:/:/bin/sh\n"
		    "user:*:1000:1000:Fossa64 user:/home/user:/bin/sh\n";
		static const char group[] = "root:*:0:\nuser:*:1000:\n";
		static const char hosts[] = "127.0.0.1 localhost\n";
		static const char pkg_conf[] = "https://packages.chipset.bond\n";
		static const char doas_conf[] =
		    "permit nopass 1000 as root cmd /bin/scinstall\n"
		    "permit nopass 1000 as root cmd /bin/iw\n"
		    "permit nopass 1000 as root cmd /bin/pkg\n"
		    "permit nopass 1000 as root cmd /bin/reboot args\n"
		    "permit nopass 1000 as root cmd /bin/poweroff args\n"
		    "permit nopass 1000 as root cmd /bin/sysupgrade\n";
		static const char resolv_conf[] = "# musl uses DHCP DNS when no nameserver is configured.\n";
		if (add_data("/etc/passwd", passwd, sizeof(passwd) - 1, 0644) != 0 ||
		    add_data("/etc/group", group, sizeof(group) - 1, 0644) != 0 ||
		    add_data("/etc/hosts", hosts, sizeof(hosts) - 1, 0644) != 0 ||
		    add_data("/etc/pkg.conf", pkg_conf, sizeof(pkg_conf) - 1, 0644) != 0 ||
		    add_data("/etc/doas.conf", doas_conf, sizeof(doas_conf) - 1, 0644) != 0 ||
		    add_data("/etc/resolv.conf", resolv_conf,
		    sizeof(resolv_conf) - 1, 0644) != 0) {
			fclose(image);
			return 1;
		}
	}
	if (fclose(image) != 0) return 1;
	return 0;
}
