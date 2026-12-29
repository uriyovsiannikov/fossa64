#include "firmware.h"

// Intel iwlwifi fw/file.h and fw/img.h, unified runtime TLV format
#define IWL_MAGIC 0x0a4c5749U
#define IWL_HEADER_SIZE 88U
#define TLV_SEC_RT 19U
#define TLV_DEF_CALIB 22U
#define TLV_PHY_SKU 23U
#define TLV_CAPABILITIES 30U
#define TLV_FW_VERSION 36U
#define TLV_CMD_VERSIONS 48U
#define TLV_IML 52U
#define CPU_SEPARATOR 0xffffccccU
#define PAGING_SEPARATOR 0xaaaabbbbU

static uint32_t
le32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	    (uint32_t)p[3] << 24;
}

// API 100 special device memory regions. only permit known error
// table locations, never arbitrary peripheral addresses from the file
static void
error_region(struct iwl_firmware *fw, const uint8_t *p, size_t length)
{
	static const uint8_t subtype[IWL_CORES] = {5, 7, 14, 18, 20};
	static const uint32_t address[IWL_CORES] = {
		0x24d570, 0x2f6f00, 0x301000, 0x302000, 0x30f000
	};
	if (length != 64 || le32(p) != 3 || p[12] != 17 || le32(p + 56) < 40)
		return;
	uint64_t start = (uint64_t)le32(p + 52) + le32(p + 60);
	for (unsigned int i = 0; i < IWL_CORES; i++)
		if (p[13] == subtype[i] && start == address[i])
			fw->error_table[i] = address[i];
}

bool
iwl_parse_firmware(const uint8_t *image, size_t size, struct iwl_firmware *fw)
{
	if (!image || !fw || size < IWL_HEADER_SIZE || le32(image) != 0 ||
	    le32(image + 4) != IWL_MAGIC)
		return false;
	for (unsigned int i = 0; i < IWL_REGION_COUNT; i++)
		fw->count[i] = 0;
	enum iwl_region region = IWL_LMAC;
	bool version = false;
	struct iwl_radio_config *radio = &fw->radio;
	*radio = (struct iwl_radio_config){0};
	for (unsigned int i = 0; i < IWL_CORES; i++)
		fw->error_table[i] = 0;
	fw->iml = NULL;
	fw->alive_version = 0;
	fw->iml_size = 0;
	size_t pos = IWL_HEADER_SIZE;
	while (pos < size) {
		if (size - pos < 8)
			return false;
		uint32_t type = le32(image + pos);
		uint32_t len = le32(image + pos + 4);
		pos += 8;
		size_t padding = (4U - len) & 3U;
		if (len > size - pos || padding > size - pos - len)
			return false;
		const uint8_t *p = image + pos;
		pos += (size_t)len + padding;
		if (type == 0x1000008U)
			error_region(fw, p, len);
		if (type == TLV_FW_VERSION) {
			if (version || len != 12 || le32(p) != 100)
				return false;
			fw->major = le32(p);
			fw->minor = le32(p + 4);
			fw->patch = le32(p + 8);
			version = true;
		}
		if (type == TLV_PHY_SKU) {
			if (len != 4 || radio->phy)
				return false;
			radio->phy = le32(p);
		}
		if (type == TLV_DEF_CALIB) {
			if (len != 12)
				return false;
			if (le32(p) == 0) {
				if (radio->calibrated)
					return false;
				radio->flow = le32(p + 4);
				radio->event = le32(p + 8);
				radio->calibrated = true;
			}
		}
		if (type == TLV_CAPABILITIES && len == 8 && le32(p) == 0)
			radio->lar = (le32(p + 4) & (1U << 1)) != 0;
		if (type == TLV_CAPABILITIES && len == 8 && le32(p) == 1)
			radio->fragmented_pnvm = (le32(p + 4) & 1U) != 0;
		if (type == TLV_CMD_VERSIONS) {
			if (len % 4)
				return false;
			// each entry is opcode, group, command version, notification version
			for (size_t j = 0; j < len; j += 4) {
				unsigned int id = p[j] | p[j + 1] << 8;
				switch (id) {
				case 0xc02: radio->nvm = p[j + 3]; break;
				case 0x16a: radio->phy_cmd = p[j + 2]; break;
				case 0x10c: radio->scan_cfg = p[j + 2]; break;
				case 0x10d: radio->scan_req = p[j + 2]; break;
				case 0x1c8:
					radio->mcc_cmd = p[j + 2];
					radio->mcc_response = p[j + 3];
					break;
				case 0x0c9: radio->mcc_notice = p[j + 3]; break;
				case 0x0c1: radio->mpdu = p[j + 3]; break;
				case 0x00f: radio->complete = p[j + 3]; break;
				}
				if (id == 1) {
					if (fw->alive_version || !p[j + 3])
						return false;
					fw->alive_version = p[j + 3];
				}
			}
		}
		if (type == TLV_IML) {
			if (fw->iml || !len || len > 65536U)
				return false;
			fw->iml = p;
			fw->iml_size = len;
		}
		if (type != TLV_SEC_RT)
			continue;
		if (len <= 4)
			return false;
		uint32_t addr = le32(p);
		if (addr == CPU_SEPARATOR || addr == PAGING_SEPARATOR) {
			if (len != 8 || !fw->count[region] ||
			    region != (addr == CPU_SEPARATOR ? IWL_LMAC : IWL_UMAC))
				return false;
			region++;
			continue;
		}
		if (fw->count[region] >= IWL_SECTION_LIMIT ||
		    len - 4 > 32768U || addr > UINT32_MAX - (len - 5))
			return false;
		struct iwl_section *section =
		    &fw->sections[region][fw->count[region]++];
		section->destination = addr;
		section->data = p + 4;
		section->size = len - 4;
	}
	return version && fw->iml && region == IWL_PAGING && fw->count[IWL_PAGING] != 0;
}

// the BZ-HR file contains a single SKU, hardware aliases and two
// SEC_RT payloads. refuse ambiguous files instead of mixing SKUs
bool
iwl_parse_pnvm(const uint8_t *image, size_t size, uint16_t mac,
    uint16_t rf, struct iwl_pnvm *out)
{
	if (!image || !out)
		return false;
	bool match = false, sku = false;
	unsigned int chunks = 0;
	for (size_t pos = 0; pos < size;) {
		if (size - pos < 8)
			return false;
		uint32_t type = le32(image + pos);
		size_t length = le32(image + pos + 4);
		pos += 8;
		size_t span = (length + 3) & ~(size_t)3;
		if (span > size - pos)
			return false;
		const uint8_t *v = image + pos;
		pos += span;
		if (type == 64) {
			if (sku || length != 12)
				return false;
			for (unsigned int i = 0; i < 3; i++)
				out->sku[i] = le32(v + 4*i);
			sku = true;
		} else if (type == 58) {
			if (!sku || length < 4)
				return false;
			match |= le32(v) == (mac | (uint32_t)rf << 16);
		} else if (type == TLV_SEC_RT) {
			if (!sku || chunks >= 2 || length <= 4 || length > 4100)
				return false;
			out->chunk[chunks] = v + 4;
			out->length[chunks++] = length - 4;
		} else if (type != 62 || length != 4) {
			return false;
		}
	}
	return match && chunks == 2;
}
