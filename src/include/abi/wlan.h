#ifndef ABI_WLAN_H
#define ABI_WLAN_H
#include <stdint.h>

#define WLAN_MAX_AP 64
enum wlan_action { WLAN_STATUS, WLAN_SCAN, WLAN_CONNECT, WLAN_DISCONNECT };
enum wlan_security { WLAN_OPEN, WLAN_PSK, WLAN_UNSUPPORTED };
enum wlan_state { WLAN_IDLE, WLAN_JOINED, WLAN_FAULT };
enum wlan_result {
	WLAN_OK, WLAN_BUSY, WLAN_RADIO_ERROR, WLAN_NOT_FOUND, WLAN_SCAN_ERROR,
	WLAN_CONFIG_ERROR, WLAN_AUTH_ERROR, WLAN_ASSOC_ERROR, WLAN_KEY_ERROR,
	WLAN_TX_ERROR, WLAN_NO_ENTROPY, WLAN_RESTRICTED
};

struct wlan_request {
	uint8_t action, security, length, ssid[32], pmk[32];
};

struct wlan_ap {
	uint8_t bssid[6], ssid[32], length, channel, energy, security;
};

struct wlan_status {
	uint32_t result, state, count, last_command;
	uint64_t tx, rx;
	uint8_t mac[6];
	struct wlan_ap current, aps[WLAN_MAX_AP];
};
#endif
