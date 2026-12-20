#include "radio.h"

/* Intel fw/api/nvm-reg.h, scan.h and rx.h. API 100, little endian. */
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

bool
iwl_decode_nvm(const struct iwl_radio_config *cfg, const uint8_t *p,
    size_t length, struct iwl_nvm *n)
{
	/* First 51 entries of the extended channel table. No 6 GHz on HR. */
	static const uint8_t channels[IWL_SCAN_CHANNELS] = {
		1,2,3,4,5,6,7,8,9,10,11,12,13,14,
		36,40,44,48,52,56,60,64,68,72,76,80,84,88,92,96,
		100,104,108,112,116,120,124,128,132,136,140,144,
		149,153,157,161,165,169,173,177,181
	};
	if (!iwl_radio_supported(cfg) || !p || !n || length != IWL_NVM_BYTES ||
	    (word(p) & 1U) || !word(p + 24) || word(p + 24) > 110)
		return false;
	n->version = p[4] | p[5] << 8;
	n->tx = word(p + 12) & (cfg->phy >> 16) & 3U;
	n->rx = word(p + 16) & (cfg->phy >> 20) & 3U;
	n->lar = word(p + 20) != 0;
	n->count = 0;
	for (unsigned int i = 0; i < word(p + 24) && i < IWL_SCAN_CHANNELS; i++) {
		uint32_t band = i < 14 ? 1 : 2;
		if ((word(p + 8) & band) && (word(p + 28 + 4*i) & 1U))
			n->channels[n->count++] = channels[i];
	}
	return n->rx && n->tx && n->count;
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
	out[4] = 6; /* out-of-channel priority */
	uint8_t *general = out + 8;
	general[0] = 2; /* pass all */
	general[1] = 8; /* force passive, including channels marked active */
	general[4] = general[5] = 10;
	general[28] = 6;
	general[32] = general[33] = 110;
	uint8_t *channels = general + 36;
	channels[1] = n->count;
	for (unsigned int i = 0; i < n->count; i++) {
		uint8_t *c = channels + 4 + 8*i;
		c[3] = n->channels[i] <= 14 ? 0x40 : 0; /* band in bits 31:30 */
		c[4] = n->channels[i];
		c[5] = 127; /* no PSD information */
		c[6] = 1;
	}
	channels[4 + 67*8 + 2] = 1; /* one schedule iteration */
	return true;
}

void
iwl_collect_mpdu(struct iwl_scan *s, const struct iwl_nvm *n,
    const uint8_t *p, size_t len)
{
	/* MPDU v5 has a 64-byte descriptor. Management frames have a
	 * 24-byte header followed by timestamp, interval and capabilities. */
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
	uint8_t size = 0;
	for (size_t pos = 36; pos < bytes;) {
		if (bytes - pos < 2 || frame[pos + 1] > bytes - pos - 2)
			return;
		if (!frame[pos]) {
			if (ssid || frame[pos + 1] > 32)
				return;
			ssid = frame + pos + 2;
			size = frame[pos + 1];
		}
		pos += 2 + frame[pos + 1];
	}
	if (!ssid)
		return;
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
	ap->channel = p[42];
	ap->energy = p[40] && (!p[41] || p[40] < p[41]) ? p[40] : p[41];
	if (size) {
		ap->length = size;
		for (unsigned int j = 0; j < size; j++)
			ap->ssid[j] = ssid[j];
	}
}
