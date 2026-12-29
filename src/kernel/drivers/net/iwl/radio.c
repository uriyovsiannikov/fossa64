#include "radio.h"

// Intel fw/api/nvm-reg.h, scan.h and rx.h. API 100, little endian
static uint32_t
word(const uint8_t *p)
{
	return p[0] | p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool
iwl_radio_supported(const struct iwl_radio_config *c)
{
	return c && c->calibrated && c->nvm == 4 && c->phy_cmd == 3 &&
	    c->scan_cfg == 5 && c->scan_req == 17 && c->mpdu == 5 &&
	    c->complete == 1 && (c->phy & 0x30000U) && (c->phy & 0x300000U);
}

// the active flag controls probes and initiating radiation. a 20 MHz link
// may also have an explicit exception in the firmware regulatory profile
enum {
	CHANNEL_VALID = 1U << 0, CHANNEL_ALLOW_20 = 1U << 2,
	CHANNEL_ACTIVE = 1U << 3, CHANNEL_RADAR = 1U << 4
};

enum wlan_channel_reason
iwl_channel_policy(const struct iwl_nvm *n, uint8_t channel, uint8_t *flags)
{
	uint8_t f = 0;
	for (unsigned int i = 0; i < n->count; i++) {
		if (n->channels[i] == channel) {
			f = n->flags[i];
			break;
		}
	}
	if (flags)
		*flags = f;
	if (n->lar && !n->country[0])
		return n->mcc_supported ? WLAN_CH_PENDING : WLAN_CH_UNSUPPORTED;
	if (!(f & CHANNEL_VALID))
		return WLAN_CH_DISABLED;
	if (channel == 14)
		return WLAN_CH_UNSUPPORTED;
	if (f & CHANNEL_RADAR)
		return WLAN_CH_RADAR;
	if (f & CHANNEL_ACTIVE)
		return WLAN_CH_OK;
	if (n->lar && (f & CHANNEL_ALLOW_20))
		return WLAN_CH_OK;
	return WLAN_CH_PASSIVE;
}

bool
iwl_decode_nvm(const struct iwl_radio_config *cfg, const uint8_t *p,
    size_t length, struct iwl_nvm *n)
{
	// first 51 entries of the extended channel table. no 6 GHz on HR
	static const uint8_t channels[IWL_SCAN_CHANNELS] = {
		1,2,3,4,5,6,7,8,9,10,11,12,13,14,
		36,40,44,48,52,56,60,64,68,72,76,80,84,88,92,96,
		100,104,108,112,116,120,124,128,132,136,140,144,
		149,153,157,161,165,169,173,177,181
	};
	if (!iwl_radio_supported(cfg) || !p || !n || length != IWL_NVM_BYTES ||
	    (word(p) & 1U) || !word(p + 24) || word(p + 24) > 110)
		return false;
	*n = (struct iwl_nvm){0};
	n->version = p[4] | p[5] << 8;
	n->tx = word(p + 12) & (cfg->phy >> 16) & 3U;
	n->rx = word(p + 16) & (cfg->phy >> 20) & 3U;
	n->lar = word(p + 20) != 0;
	n->mcc_supported = n->lar && cfg->lar && cfg->mcc_cmd == 1 &&
	    cfg->mcc_response == 5 && cfg->mcc_notice == 1;
	for (unsigned int i = 0; i < word(p + 24) && i < IWL_SCAN_CHANNELS; i++) {
		uint32_t band = i < 14 ? 1 : 2;
		uint32_t flags = word(p + 28 + 4*i);
		if ((word(p + 8) & band) && (flags & CHANNEL_VALID)) {
			// the firmware channel table is dense, the scan list is filtered
			n->index[n->count] = i;
			n->flags[n->count] = (uint8_t)flags;
			n->channels[n->count++] = channels[i];
		}
	}
	return n->rx && n->tx && n->count;
}

static bool
country_valid(uint8_t a, uint8_t b)
{
	return (a == '0' && b == '0') ||
	    (a >= 'A' && a <= 'Z' && b >= 'A' && b <= 'Z');
}

bool
iwl_mcc_notice(const uint8_t *p, size_t length)
{
	// only accept firmware location sources, never test or host overrides
	return p && length == 4 && country_valid(p[1], p[0]) &&
	    ((p[2] >= 1 && p[2] <= 5) || p[2] == 7);
}

bool
iwl_mcc_response(struct iwl_nvm *n, const uint8_t *p, size_t length)
{
	// response v5 uses Intel's v4 layout. status 0 and 1 return a full
	// profile, including when the firmware kept the previous country
	if (!n || !n->mcc_supported || !p || length < 20 || word(p) > 1)
		return false;
	uint32_t count = word(p + 16);
	if (!count || count > 110 || length != 20 + count * 4)
		return false;
	uint8_t a = p[5], b = p[4];
	if (!a && !b)
		a = b = '0';
	if (!country_valid(a, b))
		return false;
	for (unsigned int i = 0; i < n->count; i++) {
		unsigned int index = n->index[i];
		// the firmware only defines the entries it returned. never
		// carry permissions for missing channels across region changes
		n->flags[i] = index < count ? p[20 + 4*index] : 0;
	}
	n->country[0] = a;
	n->country[1] = b;
	return true;
}

bool
iwl_passive_request(const struct iwl_nvm *n, uint8_t *out, size_t size)
{
	if (!n || !n->count || n->count > IWL_SCAN_CHANNELS ||
	    !out || size != IWL_SCAN_BYTES)
		return false;
	for (size_t i = 0; i < size; i++)
		out[i] = 0;
	out[0] = IWL_SCAN_UID;
	out[4] = 6; // out of channel priority
	uint8_t *general = out + 8;
	general[0] = 2; // pass all
	general[1] = 8; // force passive, including channels marked active
	general[4] = general[5] = 10;
	general[28] = 6;
	general[32] = general[33] = 110;
	uint8_t *channels = general + 36;
	channels[1] = n->count;
	for (unsigned int i = 0; i < n->count; i++) {
		uint8_t *c = channels + 4 + 8*i;
		c[3] = n->channels[i] <= 14 ? 0x40 : 0; // band in bits 31:30
		c[4] = n->channels[i];
		c[5] = 127; // no PSD information
		c[6] = 1;
	}
	channels[4 + 67*8 + 2] = 1; // one schedule iteration
	return true;
}

// only infrastructure WPA2-Personal with CCMP-128 and optional PMF
static bool supports_psk(const uint8_t *p, size_t n)
{
	if (n < 18 || p[0] != 1 || p[1] || word(p+2) != 0x04ac0f00)
		return false;
	size_t pos = 6;
	for (unsigned int list = 0; list < 2; list++) {
		if (n - pos < 2) return false;
		unsigned int count = p[pos] | p[pos+1] << 8;
		pos += 2;
		if (count > (n-pos)/4) return false;
		bool match = false;
		for (unsigned int i = 0; i < count; i++, pos += 4)
			if (word(p+pos) == (list ? 0x02ac0f00U : 0x04ac0f00U))
				match = true;
		if (!match) return false;
	}
	return pos == n || (n-pos >= 2 && !(p[pos] & 0x40));
}

void
iwl_collect_mpdu(struct iwl_scan *s, const struct iwl_nvm *n,
    const uint8_t *p, size_t len)
{
	// MPDU v5 has a 64 byte descriptor. management frames have a
	// 24 byte header followed by timestamp, interval and capabilities
	if (!s || !n || !p || len < 64 || (word(p + 12) & 3) != 3 ||
	    (p[3] & 0x20) || n->count > IWL_SCAN_CHANNELS)
		return;
	size_t bytes = p[0] | p[1] << 8;
	size_t trailer = (p[2] >> 4) * 2;
	if (bytes > len - 64 || bytes < 36 + trailer)
		return;
	bytes -= trailer;
	const uint8_t *frame = p + 64, *bssid = frame + 16;
	if ((frame[0] != 0x80 && frame[0] != 0x50) || (frame[1] & 0x43) ||
	    (bssid[0] & 1) || !(word(bssid) | bssid[4] | bssid[5]))
		return;
	unsigned int i = 0;
	while (i < n->count && n->channels[i] != p[42])
		i++;
	if (i == n->count)
		return;
	const uint8_t *ssid = NULL;
	uint8_t primary = 0;
	uint8_t size = 0, dtim = 1, rsn_len = 0;
	const uint8_t *rsn = NULL;
	for (size_t pos = 36; pos < bytes;) {
		if (bytes - pos < 2 || frame[pos + 1] > bytes - pos - 2)
			return;
		if (!frame[pos]) {
			if (ssid || frame[pos + 1] > 32)
				return;
			ssid = frame + pos + 2;
			size = frame[pos + 1];
		}
		// adjacent 2.4 GHz channels overlap. RX metadata describes the
		// tuned channel, DS Parameter Set and HT Operation identify the AP
		if (frame[pos] == 3 || frame[pos] == 61) {
			if (frame[pos+1] != (frame[pos] == 3 ? 1 : 22))
				return;
			uint8_t ch = frame[pos+2];
			if (!ch || (primary && primary != ch))
				return;
			primary = ch;
		}
		if (frame[pos] == 48) {
			if (rsn) return;
			rsn = frame + pos + 2;
			rsn_len = frame[pos+1];
		}
		if (frame[pos] == 5 && frame[pos+1] >= 2 && frame[pos+3])
			dtim = frame[pos+3];
		pos += 2 + frame[pos + 1];
	}
	if (!ssid)
		return;
	if (!primary)
		primary = p[42];
	if (primary != p[42]) {
		if (primary > 14 || p[42] > 14 ||
		    primary + 4 < p[42] || p[42] + 4 < primary)
			return;
		for (i = 0; i < n->count && n->channels[i] != primary; i++) {}
		if (i == n->count)
			return;
	}
	for (i = 0; i < s->count; i++) {
		unsigned int j = 0;
		while (j < 6 && s->networks[i].bssid[j] == bssid[j])
			j++;
		if (j == 6)
			break;
	}
	if (i == IWL_SCAN_RESULTS)
		return;
	struct iwl_network *ap = &s->networks[i];
	if (i == s->count) {
		s->count++;
		ap->length = 0;
		for (unsigned int j = 0; j < 6; j++)
			ap->bssid[j] = bssid[j];
	}
	ap->channel = primary;
	ap->interval = frame[32] | frame[33] << 8;
	ap->capabilities = frame[34] | frame[35] << 8;
	ap->dtim = dtim;
	ap->security = (ap->capabilities & 16) || rsn ? WLAN_UNSUPPORTED : WLAN_OPEN;
	ap->rsn_len = 0;
	if (rsn && rsn_len <= sizeof(ap->rsn) && supports_psk(rsn, rsn_len)) {
		ap->security = WLAN_PSK;
		ap->rsn_len = rsn_len;
		for (unsigned int j = 0; j < rsn_len; j++) ap->rsn[j] = rsn[j];
	}
	ap->energy = p[40] && (!p[41] || p[40] < p[41]) ? p[40] : p[41];
	if (size) {
		ap->length = size;
		for (unsigned int j = 0; j < size; j++)
			ap->ssid[j] = ssid[j];
	}
}
