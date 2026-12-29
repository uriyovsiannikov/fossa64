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

enum wlan_mgmt_failure {
	WLAN_MGMT_OK, WLAN_MGMT_TX_TIMEOUT, WLAN_MGMT_TX_FAILED,
	WLAN_MGMT_RADIO_FAULT, WLAN_MGMT_REJECTED, WLAN_MGMT_LOST,
	WLAN_MGMT_NO_RESPONSE, WLAN_MGMT_SESSION_TIMEOUT, WLAN_MGMT_SESSION_DENIED
};

struct wlan_tx_trace {
	uint16_t queue, next, events, length, reported_queue, reported_next;
};

struct wlan_status {
	uint32_t result, state, count, last_command;
	uint64_t tx, rx;
	uint8_t mac[6];
	struct wlan_ap current, aps[WLAN_MAX_AP];
	uint16_t mgmt_failure, mgmt_status;
	struct wlan_tx_trace trace;
};
#endif
