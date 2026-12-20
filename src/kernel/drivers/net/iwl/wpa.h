#ifndef IWL_WPA_H
#define IWL_WPA_H
#include "radio.h"

#define WPA_MAX_KEY 512
extern const uint8_t iwl_client_rsn[22];

struct wpa_keys {
	uint8_t ptk[48], gtk[16], anonce[32], snonce[32];
	uint64_t replay, tx_pn, rx_pn[2][17];
	uint8_t gtk_id;
	bool pending, installed, have_gtk;
};

void wpa_clear(struct wpa_keys *keys);
/* EAPOL packets include the four-byte 802.1X header. Reply length or zero. */
size_t wpa_key(struct wpa_keys *, const struct iwl_network *, const uint8_t mac[6],
    const uint8_t pmk[32], const uint8_t nonce[32], const uint8_t *in, size_t len,
    uint8_t reply[WPA_MAX_KEY]);
/* Non-QoS ToDS frames on TX, FromDS (optionally QoS) on RX. */
bool wpa_encrypt(struct wpa_keys *, const uint8_t *header, const uint8_t *plain,
    size_t length, uint8_t *out);
bool wpa_decrypt(struct wpa_keys *, const uint8_t *header, const uint8_t *body,
    size_t length, uint8_t *plain);
#endif
