#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/fossa64.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "abi/syscall.h"

static const char *const names[256] = {
#define OS_SYSCALL(name, number) [number] = &(#name)[sizeof("SYSCALL_") - 1],
#include "abi/syscall_list.h"
#undef OS_SYSCALL
};

struct certificate {
	char magic[4];
	struct os_pcc_record code[OS_PCC_LIMIT];
};

_Static_assert(sizeof(struct certificate) == OS_PCC_SYSCALL_MAX, "PSC v1 layout");

/* A length guard, a sequence of comparisons, then the default and match
 * verdicts. Short input always branches to the drop verdict. */
static size_t
compile_list(struct certificate *cert, char *list, bool allow)
{
	struct os_pcc_record *code = cert->code;
	bool selected[256] = {0};
	size_t n = 1;
	memcpy(cert->magic, OS_PCC_SYSCALL_MAGIC, 4);
	for (char *name; (name = strsep(&list, ",")) != NULL;) {
		unsigned int id;
		for (id = 0; id < 256; id++)
			if (names[id] && !strcasecmp(name, names[id]))
				break;
		if (id == 256) {
			fprintf(stderr, "pccrun: unknown syscall '%s'\n", name);
			return 0;
		}
		selected[id] = true;
	}
	if (allow) {
		if (!selected[SYSCALL_EXECVE]) {
			fputs("pccrun: allow list must include execve\n", stderr);
			return 0;
		}
		selected[SYSCALL_EXIT] = selected[SYSCALL_EXIT_GROUP] = true;
		selected[SYSCALL_SIGRETURN] = true;
	}
	for (unsigned int id = 0; id < 256; id++) {
		if (!selected[id])
			continue;
		if (n >= OS_PCC_LIMIT - 2) {
			fputs("pccrun: too many syscall names\n", stderr);
			return 0;
		}
		code[n++] = (struct os_pcc_record){
			.op = OS_PCC_EQUAL, .value = id, .minimum = 1
		};
	}
	code[0] = (struct os_pcc_record){.op = OS_PCC_SHORT, .argument = 1};
	for (size_t i = 0; i < n; i++) {
		code[i].target = n + 1;
		code[i].rank = n + 1 - i;
	}
	if (allow)
		code[0].target = n;
	code[n++] = (struct os_pcc_record){
		.op = allow ? OS_PCC_DROP : OS_PCC_ACCEPT, .rank = 1, .minimum = !allow
	};
	code[n++] = (struct os_pcc_record){
		.op = allow ? OS_PCC_ACCEPT : OS_PCC_DROP, .rank = 1, .minimum = allow
	};
	return 4 + n * sizeof(*code);
}

static size_t
read_policy(struct certificate *cert, const char *path)
{
	FILE *file = fopen(path, "rb");
	if (!file) {
		perror(path);
		return 0;
	}
	size_t size = fread(cert, 1, sizeof(*cert), file);
	if (!size || fgetc(file) != EOF || ferror(file)) {
		fprintf(stderr, "pccrun: cannot read a bounded policy from %s\n", path);
		size = 0;
	}
	fclose(file);
	return size;
}

static int
status(bool contract)
{
	struct os_pcc_status info;
	size_t length = sizeof(info);
	const char *node = contract ? "kern.pcc_exec" : "kern.pcc";
	if (sysctlbyname(node, &info, &length, NULL, 0) < 0) {
		perror(contract ? "pccrun: kern.pcc_exec" : "pccrun: kern.pcc");
		return 1;
	}
	if (length != sizeof(info) || info.version != OS_PCC_STATUS_VERSION ||
	    info.guard_count > OS_PCC_GUARD_LIMIT) {
		fprintf(stderr, "pccrun: unsupported %s format\n", node);
		return 1;
	}
	if (contract)
		printf("pcc exec=%s rejected_images=%" PRIu64 " blocked=",
		    info.active ? "required" : "off", info.denied_calls);
	else
		printf("pcc syscalls=%s denied_calls=%" PRIu64 " blocked=",
		    info.active ? "restricted" : "off", info.denied_calls);
	int listed = 0;
	for (unsigned int i = 0; i < 256; i++) {
		if (!names[i] || (info.allowed[i / 64] & (1ULL << (i % 64))))
			continue;
		printf("%s%s", listed ? "," : "", names[i]);
		listed = 1;
	}
	puts(listed ? "" : "none");
	for (size_t i = 0; i < info.guard_count; i++) {
		const struct os_pcc_guard *g = &info.guards[i];
		const char *name = g->number < 256 ? names[g->number] : NULL;
		printf("require %s[%u] arg%u & 0x%" PRIx64 " = 0x%" PRIx64 "\n",
		    name ? name : "unknown", g->number, g->argument, g->mask, g->expected);
	}
	return fflush(stdout) == EOF;
}

static int
usage(void)
{
	fputs("usage: pccrun -l | -s | -S\n"
	    "       pccrun -e required.psc -S\n"
	    "       pccrun [-e required.psc] (-d names | -a names | -f file.psc) target\n"
	    "       pccrun -e required.psc target\n"
	    "target is command [args...] or -c /path/to/executable to check without running.\n"
	    "-e requires matching executable notes on this and every subsequent exec.\n"
	    "names are comma-separated. -a requires execve and includes exit, exit_group and sigreturn.\n",
	    stderr);
	return 2;
}

int
main(int argc, char **argv)
{
	struct certificate contract, filter;
	size_t required = 0, size = 0;
	int arg = 1;
	if (argc == 2 && (!strcmp(argv[1], "-s") || !strcmp(argv[1], "-S")))
		return status(!strcmp(argv[1], "-S"));
	if (argc == 2 && !strcmp(argv[1], "-l")) {
		for (unsigned int i = 0; i < 256; i++)
			if (names[i])
				printf("%u %s\n", i, names[i]);
		return fflush(stdout) == EOF;
	}
	if (argc < 4)
		return usage();
	if (!strcmp(argv[arg], "-e")) {
		required = read_policy(&contract, argv[arg + 1]);
		if (!required)
			return 2;
		arg += 2;
	}
	const char *option = argv[arg];
	if (!strcmp(option, "-d") || !strcmp(option, "-a") || !strcmp(option, "-f")) {
		if (argc - arg < 3)
			return usage();
		size = !strcmp(option, "-f") ? read_policy(&filter, argv[arg + 1]) :
		    compile_list(&filter, argv[arg + 1], !strcmp(option, "-a"));
		if (!size)
			return 2;
		arg += 2;
	} else if (!required)
		return usage();
	if (required && os_pcc_require_exec(&contract, required)) {
		perror("pccrun: contract rejected");
		return 1;
	}
	if (!size && argc - arg == 1 && !strcmp(argv[arg], "-S"))
		return status(true);
	if (!strcmp(argv[arg], "-c")) {
		if (argc - arg != 2) {
			fputs("pccrun: -c requires exactly one executable path\n", stderr);
			return 2;
		}
		const char *path = argv[arg + 1];
		int rc = size ? os_pcc_check_launch(path, &filter, size) : os_pcc_check_exec(path);
		if (rc < 0) {
			perror(path);
			return 1;
		}
		printf("%s: %s accepted\n", path, size ? "launch policy" : "executable proof");
		return fflush(stdout) == EOF;
	}
	if (size && os_pcc_restrict(&filter, size)) {
		perror("pccrun: policy rejected");
		return 1;
	}
	execvp(argv[arg], argv + arg);
	int code = errno == ENOENT ? 127 : 126;
	perror(argv[arg]);
	return code;
}
