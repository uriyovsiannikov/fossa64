#include "wpa.h"
#include <string.h>
#include <mbedtls/aes.h>
#include <mbedtls/ccm.h>
#include <mbedtls/sha1.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/constant_time.h>

const uint8_t iwl_client_rsn[22] = {
	48,20,1,0, 0,15,172,4, 1,0,0,15,172,4, 1,0,0,15,172,2, 0,0
};

void mbedtls_platform_zeroize(void *p, size_t n)
{
	volatile uint8_t *v = p;
	while (n--) *v++ = 0;
}

void wpa_clear(struct wpa_keys *k)
{
	mbedtls_platform_zeroize(k, sizeof(*k));
}

static unsigned int be16(const uint8_t *p)
{
	return ((unsigned int)p[0] << 8) | p[1];
}

/* Keys are always a 32-byte PMK or 16-byte KCK. */
static bool hmac(const uint8_t *key, size_t size, const uint8_t *data,
    size_t length, uint8_t digest[20])
{
	uint8_t pad[64];
	mbedtls_sha1_context ctx;
	mbedtls_sha1_init(&ctx);
	bool ok = true;
	for (unsigned int pass = 0; pass < 2; pass++) {
		for (size_t i = 0; i < sizeof(pad); i++)
			pad[i] = (i < size ? key[i] : 0) ^ (pass ? 0x5c : 0x36);
		if (mbedtls_sha1_starts(&ctx) ||
		    mbedtls_sha1_update(&ctx, pad, sizeof(pad)) ||
		    mbedtls_sha1_update(&ctx, pass ? digest : data, pass ? 20 : length) ||
		    mbedtls_sha1_finish(&ctx, digest)) {
			ok = false;
			break;
		}
	}
	mbedtls_sha1_free(&ctx);
	mbedtls_platform_zeroize(pad, sizeof(pad));
	return ok;
}

static void ordered(uint8_t *out, const uint8_t *a, const uint8_t *b, size_t n)
{
	bool first = memcmp(a,b,n) < 0;
	memcpy(out, first ? a : b, n);
	memcpy(out+n, first ? b : a, n);
}

static bool derive(struct wpa_keys *k, const uint8_t *pmk, const uint8_t *mac,
    const uint8_t *peer)
{
	uint8_t input[100] = "Pairwise key expansion", block[20];
	ordered(input+23, mac, peer, 6);
	ordered(input+35, k->snonce, k->anonce, 32);
	bool ok = true;
	for (unsigned int i = 0; i < 3; i++) {
		input[99] = i;
		if (!hmac(pmk, 32, input, sizeof(input), block)) {
			ok = false;
			break;
		}
		memcpy(k->ptk + 20*i, block, i == 2 ? 8 : 20);
	}
	mbedtls_platform_zeroize(block, sizeof(block));
	return ok;
}

/* RFC 3394 section 2.2.2. The bounded EAPOL buffer keeps t below 256
 * for small messages, use both low octets for the longest ones. */
static bool unwrap(const uint8_t *kek, uint8_t *p, size_t length)
{
	if (length < 24 || length % 8) return false;
	mbedtls_aes_context ctx;
	mbedtls_aes_init(&ctx);
	uint8_t block[16];
	unsigned int n = length / 8 - 1;
	bool ok = !mbedtls_aes_setkey_dec(&ctx, kek, 128);
	for (unsigned int t = n*6; ok && t; t--) {
		uint8_t *r = p + 8*(1 + (t-1)%n);
		memcpy(block, p, 8);
		block[6] ^= t >> 8;
		block[7] ^= t;
		memcpy(block+8, r, 8);
		ok = !mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_DECRYPT, block, block);
		memcpy(p, block, 8);
		memcpy(r, block+8, 8);
	}
	mbedtls_aes_free(&ctx);
	mbedtls_platform_zeroize(block, sizeof(block));
	static const uint8_t iv[8] = {166,166,166,166,166,166,166,166};
	return ok && !mbedtls_ct_memcmp(p, iv, 8);
}

static bool key_data(struct wpa_keys *k, const struct iwl_network *ap,
    uint8_t *p, size_t n, bool group, const uint8_t *rsc)
{
	if (!unwrap(k->ptk+16, p, n)) return false;
	const uint8_t *gtk = NULL;
	bool rsn = false;
	for (size_t i = 8; i < n;) {
		if (p[i] == 221 && (n-i == 1 || !p[i+1])) break;
		if (n-i < 2 || p[i+1] > n-i-2) return false;
		size_t len = p[i+1];
		if (p[i] == 48) {
			if (rsn || len != ap->rsn_len || memcmp(p+i+2,ap->rsn,len)) return false;
			rsn = true;
		}
		if (p[i] == 221 && len == 22 && !memcmp(p+i+2,"\x00\x0f\xac\x01",4)) {
			if (gtk) return false;
			gtk = p+i+6;
		}
		i += 2+len;
	}
	if ((!group && !rsn) || !gtk) return false;
	/* A repeated GTK must never reset the replay window. */
	if (!k->have_gtk || mbedtls_ct_memcmp(gtk+2,k->gtk,16)) {
		memcpy(k->gtk,gtk+2,16);
		k->gtk_id = gtk[0] & 3;
		k->have_gtk = true;
		uint64_t pn = 0;
		for (int i = 5; i >= 0; i--) pn = pn*256+rsc[i];
		for (int i = 0; i < 17; i++) k->rx_pn[1][i] = pn;
	}
	return true;
}

size_t wpa_key(struct wpa_keys *k, const struct iwl_network *ap,
    const uint8_t mac[6], const uint8_t pmk[32], const uint8_t nonce[32],
    const uint8_t *in, size_t len, uint8_t reply[WPA_MAX_KEY])
{
	if (len < 99 || len > WPA_MAX_KEY || in[0] < 1 || in[0] > 3 ||
	    in[1] != 3 || be16(in+2) != len-4 || in[4] != 2 || be16(in+97) != len-99)
		return 0;
	unsigned int info = be16(in+5);
	uint64_t replay = 0;
	for (int i = 9; i < 17; i++) replay = replay*256+in[i];
	bool first = info == 0x008a, group = info == 0x1382;
	if (!first && !group && info != 0x13ca) return 0;
	if ((k->pending || k->installed) && replay <= k->replay) return 0;
	uint8_t digest[20] = {0};
	size_t result = 0;
	if (first) {
		if (k->installed || !pmk || !nonce || be16(in+7) != 16) return 0;
		memcpy(k->anonce,in+17,32);
		memcpy(k->snonce,nonce,32);
		if (!derive(k,pmk,mac,ap->bssid)) goto done;
	} else {
		if (group ? !k->installed : (!k->pending || k->installed ||
		    memcmp(in+17,k->anonce,32))) return 0;
		memcpy(reply,in,len);
		memset(reply+81,0,16);
		if (!hmac(k->ptk,16,reply,len,digest) ||
		    mbedtls_ct_memcmp(digest,in+81,16) ||
		    !key_data(k,ap,reply+99,len-99,group,in+65)) goto done;
	}
	memset(reply,0,WPA_MAX_KEY);
	reply[0] = 2;
	reply[1] = 3;
	reply[3] = 95 + (first ? sizeof(iwl_client_rsn) : 0);
	reply[4] = 2;
	reply[5] = first ? 1 : 3;
	reply[6] = group ? 2 : 10;
	memcpy(reply+9,in+9,8);
	if (first) {
		memcpy(reply+17,k->snonce,32);
		reply[98] = sizeof(iwl_client_rsn);
		memcpy(reply+99,iwl_client_rsn,sizeof(iwl_client_rsn));
	}
	if (!hmac(k->ptk,16,reply,reply[3]+4,digest)) goto done;
	memcpy(reply+81,digest,16);
	k->replay = replay;
	k->pending = first;
	k->installed = !first;
	result = reply[3]+4;
done:
	mbedtls_platform_zeroize(digest,sizeof(digest));
	if (!result) mbedtls_platform_zeroize(reply,WPA_MAX_KEY);
	return result;
}

/* IEEE 802.11 CCMP-128, three-address frames without A-MSDU. */
static bool ccmp(const uint8_t *key, const uint8_t *h, uint64_t pn,
    const uint8_t *src, size_t len, uint8_t *out, bool encrypt)
{
	bool qos = (h[0] & 0x80) != 0;
	uint8_t aad[24] = {h[0]&0x8f, h[1] & (qos ? 0x47 : 0xc7)};
	uint8_t nonce[13] = {qos ? h[24]&15 : 0};
	memcpy(aad+2,h+4,18);
	aad[20] = h[22]&15;
	aad[22] = nonce[0];
	memcpy(nonce+1,h+10,6);
	for (int i = 0; i < 6; i++) nonce[12-i] = pn >> (8*i);
	mbedtls_ccm_context ctx;
	mbedtls_ccm_init(&ctx);
	int rc = mbedtls_ccm_setkey(&ctx,MBEDTLS_CIPHER_ID_AES,key,128);
	if (!rc) {
		if (encrypt)
			rc = mbedtls_ccm_encrypt_and_tag(&ctx,len,nonce,13,aad,qos?24:22,
			    src,out,out+len,8);
		else
			rc = mbedtls_ccm_auth_decrypt(&ctx,len,nonce,13,aad,qos?24:22,
			    src,out,src+len,8);
	}
	mbedtls_ccm_free(&ctx);
	return !rc;
}

bool wpa_encrypt(struct wpa_keys *k, const uint8_t *h, const uint8_t *plain,
    size_t len, uint8_t *out)
{
	if (!k->installed || k->tx_pn >= 0xffffffffffffULL) return false;
	uint64_t pn = ++k->tx_pn;
	out[0] = pn;
	out[1] = pn >> 8;
	out[2] = 0;
	out[3] = 0x20;
	for (int i = 0; i < 4; i++) out[4+i] = pn >> (16+8*i);
	return ccmp(k->ptk+32,h,pn,plain,len,out+8,true);
}

bool wpa_decrypt(struct wpa_keys *k, const uint8_t *h, const uint8_t *body,
    size_t len, uint8_t *plain)
{
	bool group = h[4]&1;
	if (!k->installed || len < 16 || body[2] || (body[3]&63) != 0x20 ||
	    (body[3]>>6) != (group ? k->gtk_id : 0) || (group && !k->have_gtk))
		return false;
	uint64_t pn = body[0] | body[1]<<8;
	for (int i = 0; i < 4; i++) pn |= (uint64_t)body[4+i] << (16+8*i);
	unsigned int tid = h[0]&128 ? h[24]&15 : 16;
	if (pn <= k->rx_pn[group][tid] ||
	    !ccmp(group ? k->gtk : k->ptk+32,h,pn,body+8,len-16,plain,false))
		return false;
	k->rx_pn[group][tid] = pn;
	return true;
}
