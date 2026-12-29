#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "firmware.h"

int
main(int argc, char **argv)
{
	assert(argc == 2);
	FILE *file = fopen(argv[1], "rb");
	assert(file && fseek(file, 0, SEEK_END) == 0);
	long length = ftell(file);
	assert(length > 88);
	rewind(file);
	size_t size = (size_t)length;
	uint8_t *image = malloc(size + 1);
	assert(image && fread(image, 1, size, file) == size);
	fclose(file);
	struct iwl_firmware fw;
	assert(iwl_parse_firmware(image, size, &fw));
	assert(fw.alive_version != 0);
	assert(fw.error_table[IWL_ERR_UMAC] == 0x24d570);
	assert(fw.error_table[IWL_ERR_LMAC] == 0x2f6f00);
	assert(fw.error_table[IWL_ERR_TCM] == 0x301000);
	assert(fw.error_table[IWL_ERR_RCM] == 0x302000);
	assert(fw.error_table[IWL_ERR_RCM2] == 0x30f000);
	assert(fw.radio.phy && fw.radio.calibrated && fw.radio.fragmented_pnvm);
	assert(fw.radio.phy_cmd == 3 && fw.radio.nvm == 4 && fw.radio.scan_cfg == 5);
	assert(fw.radio.scan_req == 17 && fw.radio.mpdu == 5 && fw.radio.complete == 1);
	assert(fw.radio.lar && fw.radio.mcc_cmd == 1 &&
	    fw.radio.mcc_response == 5 && fw.radio.mcc_notice == 1);
	assert(fw.iml_size > 0 && fw.iml + fw.iml_size <= image + size);
	size_t iml = fw.iml - image - 8;
	assert(image[iml] == 52);
	image[iml] = 0;
	assert(!iwl_parse_firmware(image, size, &fw));
	image[iml] = 52;
	assert(iwl_parse_firmware(image, size, &fw));
	printf("version %u.%08x.%u, LMAC %u UMAC %u paging %u\n",
	    fw.major, fw.minor, fw.patch, fw.count[0], fw.count[1], fw.count[2]);
	for (unsigned int r = 0; r < IWL_REGION_COUNT; r++) {
		for (unsigned int i = 0; i < fw.count[r]; i++) {
			struct iwl_section *s = &fw.sections[r][i];
			assert(s->data >= image && s->data + s->size <= image + size);
		}
	}
	size_t cpu_marker = 96;
	while (cpu_marker + 8 <= size &&
	    !(image[cpu_marker - 8] == 19 && image[cpu_marker] == 0xcc &&
	    image[cpu_marker + 1] == 0xcc && image[cpu_marker + 2] == 0xff &&
	    image[cpu_marker + 3] == 0xff)) {
		const uint8_t *p = image + cpu_marker - 4;
		size_t len = p[0] | p[1] << 8 | (size_t)p[2] << 16 | (size_t)p[3] << 24;
		cpu_marker += 8 + ((len + 3) & ~(size_t)3);
	}
	assert(cpu_marker + 8 <= size);
	assert(image[cpu_marker] == 0xcc);
	image[cpu_marker] = 0;
	assert(!iwl_parse_firmware(image, size, &fw));
	image[cpu_marker] = 0xcc;
	assert(!iwl_parse_firmware(image, size - 1, &fw));
	assert(!iwl_parse_firmware(image, size + 1, &fw));
	assert(!iwl_parse_firmware(image, 87, &fw));
	image[95] = 0xff;
	assert(!iwl_parse_firmware(image, size, &fw));
	free(image);
}
