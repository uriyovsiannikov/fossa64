#ifndef IWL_FIRMWARE_H
#define IWL_FIRMWARE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define IWL_PNVM_NAME "iwlwifi-bz-b0-hr-b0.pnvm"
#define IWL_FW_NAME "iwlwifi-bz-b0-hr-b0-100.ucode"
#define IWL_SECTION_LIMIT 32U

enum iwl_region { IWL_LMAC, IWL_UMAC, IWL_PAGING, IWL_REGION_COUNT };

struct iwl_section {
	const uint8_t *data;
	uint32_t size;
	uint32_t destination;
};

// section views borrow the caller's image and are valid only on success
struct iwl_radio_config {
	uint32_t phy, flow, event;
	uint8_t nvm, phy_cmd, scan_cfg, scan_req, mpdu, complete;
	uint8_t mcc_cmd, mcc_response, mcc_notice;
	bool calibrated, fragmented_pnvm, lar;
};

enum iwl_core { IWL_ERR_UMAC, IWL_ERR_LMAC, IWL_ERR_TCM, IWL_ERR_RCM, IWL_ERR_RCM2, IWL_CORES };

struct iwl_firmware {
	uint32_t error_table[IWL_CORES];
	struct iwl_radio_config radio;
	uint32_t major, minor, patch;
	uint8_t alive_version;
	const uint8_t *iml;
	uint32_t iml_size;
	unsigned int count[IWL_REGION_COUNT];
	struct iwl_section sections[IWL_REGION_COUNT][IWL_SECTION_LIMIT];
};

struct iwl_pnvm {
	uint32_t sku[3];
	const uint8_t *chunk[2];
	size_t length[2];
};

bool iwl_parse_pnvm(const uint8_t *image, size_t size, uint16_t mac,
    uint16_t rf, struct iwl_pnvm *pnvm);

bool iwl_parse_firmware(const uint8_t *image, size_t size, struct iwl_firmware *fw);

#endif
