/* Check the artifact that will be packaged. Link the kernel verifier directly,
 * use ordinary non-executable buffers, and never invoke the supplied code. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "kernel/pcc_native.h"
#include "kernel/pcc_syscall.h"

static const char *const names[256] = {
#define OS_SYSCALL(name, number) [number] = &(#name)[sizeof("SYSCALL_") - 1],
#include "abi/syscall_list.h"
#undef OS_SYSCALL
};

static uint8_t input[4097];

static size_t
read_image(const char *path)
{
	FILE *file = fopen(path, "rb");
	if (!file) {
		perror(path);
		return 0;
	}
	size_t size = fread(input, 1, sizeof(input), file);
	bool ok = size && size < sizeof(input) && feof(file) && !ferror(file);
	if (fclose(file) || !ok) {
		fprintf(stderr, "%s: expected a readable policy of 1..4096 bytes\n", path);
		return 0;
	}
	return size;
}

static int
syscalls(int count, char **paths)
{
	struct pcc_syscalls policy = {0};
	for (int i = 0; i < count; i++) {
		size_t size = read_image(paths[i]);
		if (!size)
			return 1;
		if (!pcc_syscall_restrict(&policy, input, size)) {
			fprintf(stderr, "%s: invalid PSC or guard limit exceeded\n", paths[i]);
			return 1;
		}
	}
	printf("PSC verified files=%d guards=%zu blocked=", count, policy.count);
	bool listed = false;
	for (unsigned int i = 0; i < 256; i++) {
		if (!names[i] || pcc_syscall_allowed(&policy, i))
			continue;
		printf("%s%s", listed ? "," : "", names[i]);
		listed = true;
	}
	puts(listed ? "" : "none");
	for (size_t i = 0; i < policy.count; i++) {
		const struct os_pcc_guard *g = &policy.guards[i];
		const char *name = names[g->number];
		printf("require %s[%u] arg%u & 0x%" PRIx64 " = 0x%" PRIx64 "\n",
		    name ? name : "unknown", g->number, g->argument, g->mask, g->expected);
	}
	return fflush(stdout) == EOF;
}

static int
ethernet(const char *path, bool native, bool contract)
{
	size_t size = read_image(path);
	if (!size)
		return 1;
	struct pcc_program program;
	if (native) {
		struct pcc_text copy;
		enum pcc_check result = pcc_verify_native(input, size, &program, &copy);
		if (result != PCC_VALID) {
			fprintf(stderr, "%s: %s\n", path, result == PCC_INVALID_ELF ?
			    "invalid ELF layout" : result == PCC_INVALID_PROOF ?
			    "invalid native proof" : "native code mismatch");
			return 1;
		}
	} else if (!pcc_verify(&program, input, size)) {
		fprintf(stderr, "%s: invalid Ethernet proof\n", path);
		return 1;
	}
	if (contract && !program.ipv4_arp) {
		fprintf(stderr, "%s: IPv4/ARP proof required\n", path);
		return 1;
	}
	printf("PCC verified engine=%s contract=%s instructions=%zu max_steps=%u\n",
	    native ? "x86_64" : "vm", program.ipv4_arp ? "ipv4-arp" : "basic",
	    program.count, (unsigned int)program.code[0].rank);
	return fflush(stdout) == EOF;
}

int
main(int argc, char **argv)
{
	if (argc >= 3 && !strcmp(argv[1], "--syscalls"))
		return syscalls(argc - 2, argv + 2);
	if ((argc == 3 || (argc == 4 && !strcmp(argv[2], "--ipv4-arp"))) &&
	    (!strcmp(argv[1], "--rx") || !strcmp(argv[1], "--native")))
		return ethernet(argv[argc - 1], !strcmp(argv[1], "--native"), argc == 4);
	fputs("usage: pcc-check (--rx | --native) [--ipv4-arp] file\n"
	    "       pcc-check --syscalls file.psc [file.psc ...]\n", stderr);
	return 2;
}
