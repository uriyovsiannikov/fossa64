#include <assert.h>
#include <stdio.h>
#include "kernel/boot.h"

int
main(void)
{
	struct boot_pcc_options options;
	assert(!boot_parse_pcc(NULL, NULL));
	assert(boot_parse_pcc(NULL, &options) && !options.required);
	assert(boot_parse_pcc(" nosmp root=pcc=native  pccard\t", &options));
	assert(!options.required && !options.native && !options.seal && !options.ipv4_arp);
	assert(boot_parse_pcc("pcc=required", &options) && options.required &&
	    !options.native && !options.seal && !options.ipv4_arp);
	assert(boot_parse_pcc("pcc_seal", &options) && options.required && options.seal);
	assert(boot_parse_pcc("pcc_ipv4_arp", &options) && options.required && options.ipv4_arp);
	assert(boot_parse_pcc("  pcc_seal\tpcc=native nosmp pcc_ipv4_arp  ", &options));
	assert(options.required && options.native && options.seal && options.ipv4_arp);
	const char *invalid[] = {
		"pcc", "pcc=", "pcc_sea", "pcc=optional", "pcc=nativee", "pcc_seal=0",
		"pcc=native pcc=required", "pcc=required pcc=required",
		"pcc_seal\tpcc_seal", "pcc_ipv4_arp pcc_ipv4_arp", "pcc=native pcc_typo"
	};
	for (size_t i = 0; i < sizeof(invalid)/sizeof(invalid[0]); i++) {
		assert(!boot_parse_pcc(invalid[i], &options));
		assert(options.required && options.native && options.seal && options.ipv4_arp);
	}
	puts("PCC boot: missing, repeated and conflicting options checked");
	return 0;
}
