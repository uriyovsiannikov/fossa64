#include "test_auth.h"

static uint8_t pmk[32], ptk[60];
static unsigned int key_step, sta_pn, ap_pn;

static uint8_t *key_frame(struct iwl_queue_memory *q, unsigned int size)
{
	uint8_t *p = reply(q, 0xc1, 0x8000, 96 + size);
	p[0] = 32 + size;
	p[12] = 3;
	p[42] = station_channel;
	uint8_t *h = p + 64;
	h[0] = 8; h[1] = 2;
	memcpy(h + 4, wlan->mac_address, 6);
	h[10] = h[16] = 2;
	memcpy(h + 24, (uint8_t[]){170,170,3,0,0,0,0x88,0x8e}, 8);
	return h + 32;
}

static void start_keys(struct iwl_queue_memory *q)
{
	uint8_t *m1 = key_frame(q, 99);
	memcpy(m1, (uint8_t[]){2,3,0,95,2,0,0x8a,0,16}, 9);
	m1[16] = 1;
	memset(m1 + 17, 'A', 32);
	key_step = 1;
}

static void check_key(struct iwl_queue_memory *q, const uint8_t *h, size_t size)
{
	assert(size >= 131 && h[30] == 0x88 && h[31] == 0x8e);
	uint8_t msg[121];
	assert(size-32 <= sizeof(msg));
	memcpy(msg, h+32, size-32);
	if (key_step == 1) {
		assert(size == 153 && msg[5] == 1 && msg[6] == 10);
		uint8_t seed[100] = "Pairwise key expansion";
		seed[23] = 2; // AP sorts before the station
		memcpy(seed + 29, wlan->mac_address, 6);
		memset(seed + 35, 'A', 32);
		memcpy(seed + 67, msg + 17, 32);
		for (int i = 0; i < 3; i++) {
			seed[99] = i;
			assert(HMAC(EVP_sha1(),pmk,32,seed,sizeof(seed),ptk+20*i,NULL));
		}
		mic(msg,121,ptk,true);
		build_m3(key_frame(q,155),ptk);
		key_step = 3;
	} else {
		assert(key_step == 3 && size == 131 && msg[5] == 3 && msg[6] == 10);
		mic(msg,99,ptk,true);
		key_step = 4;
	}
}

// independent, non QoS CCMP peer. AP broadcasts use GTK index 1
static void peer_ccmp(uint8_t *dst, const uint8_t *src, size_t len, bool send)
{
	uint8_t nonce[13] = {0}, aad[22] = {8}, gtk[16];
	unsigned int pn = send ? ++ap_pn : ++sta_pn;
	assert(pn < 256 && key_step == 4);
	memset(gtk,'G',16);
	memcpy(dst,src,24);
	dst[1] |= 0x40;
	memcpy(nonce+1,src+10,6);
	nonce[12] = pn;
	aad[1] = send ? 0x42 : 0x41;
	assert(dst[1] == aad[1]);
	memcpy(aad+2,src+4,18);
	uint8_t *iv = dst + 24;
	if (send)
		memcpy(iv,(uint8_t[]){pn,0,0,0x60,0,0,0,0},8);
	else
		assert(src[24] == pn && src[27] == 0x20 && src[1] == 0x41);
	EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
	int n;
	assert(ctx && EVP_CipherInit_ex(ctx,EVP_aes_128_ccm(),NULL,NULL,NULL,send));
	assert(EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_CCM_SET_IVLEN,13,NULL));
	assert(EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_CCM_SET_TAG,8,
	    send ? NULL : (void *)(src+32+len)));
	assert(EVP_CipherInit_ex(ctx,NULL,NULL,send ? gtk : ptk+32,nonce,send));
	assert(EVP_CipherUpdate(ctx,NULL,&n,NULL,len));
	assert(EVP_CipherUpdate(ctx,NULL,&n,aad,sizeof(aad)));
	assert(EVP_CipherUpdate(ctx,dst+(send?32:24),&n,src+(send?24:32),len));
	if (send) assert(EVP_CIPHER_CTX_ctrl(ctx,EVP_CTRL_CCM_GET_TAG,8,dst+32+len));
	EVP_CIPHER_CTX_free(ctx);
}
