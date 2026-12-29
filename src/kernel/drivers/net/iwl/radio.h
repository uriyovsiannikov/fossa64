#ifndef IWL_RADIO_H
#define IWL_RADIO_H
#include "firmware.h"
#include "abi/wlan.h"

#define IWL_SCAN_CHANNELS 51U
#define IWL_SCAN_RESULTS 64U
#define IWL_SCAN_UID 1U
#define IWL_SCAN_BYTES 1940U
#define IWL_NVM_BYTES 468U
#define IWL_MCC_BYTES 28U

struct iwl_nvm {
	uint16_t version;
	uint8_t tx, rx, count, channels[IWL_SCAN_CHANNELS];
	uint8_t index[IWL_SCAN_CHANNELS], flags[IWL_SCAN_CHANNELS];
	bool lar, mcc_supported;
	uint8_t country[2];
};

struct iwl_network {
	uint8_t bssid[6], ssid[32], length, channel, energy, security;
	uint16_t interval, capabilities;
	uint8_t dtim, rsn_len, rsn[96];
};

struct iwl_scan {
	unsigned int count;
	struct iwl_network networks[IWL_SCAN_RESULTS];
};

bool iwl_radio_supported(const struct iwl_radio_config *cfg);
bool iwl_decode_nvm(const struct iwl_radio_config *cfg, const uint8_t *p,
    size_t length, struct iwl_nvm *nvm);
bool iwl_mcc_response(struct iwl_nvm *nvm, const uint8_t *p, size_t length);
bool iwl_mcc_notice(const uint8_t *p, size_t length);
enum wlan_channel_reason iwl_channel_policy(const struct iwl_nvm *nvm,
    uint8_t channel, uint8_t *flags);
bool iwl_passive_request(const struct iwl_nvm *nvm, uint8_t *out, size_t size);
void iwl_collect_mpdu(struct iwl_scan *scan, const struct iwl_nvm *nvm,
    const uint8_t *packet, size_t length);
#endif
